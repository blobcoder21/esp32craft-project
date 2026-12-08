#include "config.h"
#include "display.h"

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <string.h>

static const char *TAG = "display";

/* -------------------------------------------------------------------------- */
/* Kconfig-backed configuration                                               */
/* -------------------------------------------------------------------------- */
#define LCD_CS_GPIO      CONFIG_PIN_NUM_LCD_CS
#define LCD_RST_GPIO     CONFIG_PIN_NUM_LCD_RST
#define LCD_DC_GPIO      CONFIG_PIN_NUM_LCD_DC
#define LCD_BL_GPIO      CONFIG_PIN_NUM_LCD_BL
#define LCD_MOSI_GPIO    CONFIG_PIN_NUM_LCD_MOSI
#define LCD_SCK_GPIO     CONFIG_PIN_NUM_LCD_SCK
#define LCD_MISO_GPIO    CONFIG_PIN_NUM_LCD_MISO

#define LCD_SPI_HZ       CONFIG_SPI_LCD_HZ
#define LCD_SPI_HOST     SPI2_HOST

#define LCD_WIDTH        CONFIG_LCD_WIDTH
#define LCD_HEIGHT       CONFIG_LCD_HEIGHT

/* -------------------------------------------------------------------------- */
/* ILI9341 commands                                                           */
/* -------------------------------------------------------------------------- */
#define ILI9341_NOP            0x00
#define ILI9341_SWRESET        0x01
#define ILI9341_SLPOUT         0x11
#define ILI9341_DISPON         0x29
#define ILI9341_CASET          0x2A   /* column address set */
#define ILI9341_RASET          0x2B   /* row address set */
#define ILI9341_RAMWR          0x2C   /* memory write */
#define ILI9341_MADCTL         0x36   /* memory access control */
#define ILI9341_PIXFMT         0x3A   /* pixel format */
#define ILI9341_PWCTRL1        0xC0
#define ILI9341_PWCTRL2        0xC1
#define ILI9341_VMCTRL1        0xC5
#define ILI9341_VMCTRL2        0xC7
#define ILI9341_FRCTRL1        0xB1
#define ILI9341_DFCTRL         0xB6
#define ILI9341_GAMMASET       0x26
#define ILI9341_GAMMAPOS       0xE0
#define ILI9341_GAMMANEG       0xE1

/* MADCTL bits: 7 MY 6 MX 5 MV 4 ML 3 RGB 2 MH 1 0
 * BGR=1 matches the ILI9341's default color order on most modules.
 *
 * Panel is native 240x320 (portrait). With MV=1 we address it as 320x240
 * (landscape). Rotate the display output by picking one of these:
 *
 *   0x08 = portrait (240x320), normal
 *   0x28 = landscape (320x240), MV only        <- current
 *   0x68 = landscape, MX | MV | BGR            <- 90 deg CW from 0x28
 *   0xE8 = landscape, MY | MX | MV | BGR       <- 180 deg from 0x28
 *   0xA8 = landscape, MY | MV | BGR            <- 270 deg CW / 90 deg CCW
 *
 * If the image is mirrored, toggle MX (bit 6) and/or MY (bit 7).
 * After changing rotation, re-run touch calibration (swap/invert axes).
 */
#define LCD_MADCTL_LANDSCAPE   0xA8

/* ESP32-S3 is little-endian; ILI9341 expects RGB565 MSB-first (big-endian).
 * Swap every 16-bit value before pushing it over SPI. */
static inline uint16_t SWAP16(uint16_t c)
{
    return (uint16_t)(((c) << 8) | ((c) >> 8));
}

/* -------------------------------------------------------------------------- */
/* Runtime state                                                              */
/* -------------------------------------------------------------------------- */
spi_device_handle_t g_lcd_dev = NULL;
uint16_t g_lcd_width = LCD_WIDTH;
uint16_t g_lcd_height = LCD_HEIGHT;

/* Reusable row buffer for line/fill operations. One row of RGB565 pixels.
 * Placed in BSS; no heap allocation, no full framebuffer. */
static uint16_t s_row_buf[LCD_WIDTH];

/* -------------------------------------------------------------------------- */
/* Framebuffer state (PSRAM-backed, double-buffered)                          */
/* -------------------------------------------------------------------------- */

static uint16_t *s_fb_front = NULL;   /* Front/current display buffer (not written during flush) */
static uint16_t *s_fb_back = NULL;    /* Back buffer (drawn into) */
static uint16_t *s_zbuf = NULL;       /* uint16_t z-buffer in PSRAM */

volatile bool s_flush_in_flight = false;  /* Is a flush of front buffer active? */

/* -------------------------------------------------------------------------- */
/* Low-level SPI helpers                                                      */
/* -------------------------------------------------------------------------- */

/* Send a single command byte (DC = low). */
static inline void lcd_cmd(uint8_t cmd)
{
    gpio_set_level(LCD_DC_GPIO, 0);
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &cmd,
    };
    esp_err_t ret = spi_device_polling_transmit(g_lcd_dev, &t);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "lcd_cmd(0x%02X) failed: %d", cmd, ret);
    }
}

/* Send a data buffer (DC = high). */
static inline void lcd_data(const void *data, size_t len_bytes)
{
    gpio_set_level(LCD_DC_GPIO, 1);
    spi_transaction_t t = {
        .length = len_bytes * 8,
        .tx_buffer = data,
    };
    esp_err_t ret = spi_device_polling_transmit(g_lcd_dev, &t);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "lcd_data(%u bytes) failed: %d", (unsigned)len_bytes, ret);
    }
}

/* We need this one. */
void display_draw_rows(uint16_t y, uint16_t rows, const uint16_t *pix)
{
    display_set_addr_window(0, y, g_lcd_width - 1, y + rows - 1);
    lcd_cmd(ILI9341_RAMWR);
    lcd_data(pix, (size_t)g_lcd_width * rows * 2);
}

/* Send command then data. */
static void lcd_cmd_data(uint8_t cmd, const void *data, size_t len_bytes)
{
    lcd_cmd(cmd);
    if (data != NULL && len_bytes > 0) {
        lcd_data(data, len_bytes);
    }
}

/* -------------------------------------------------------------------------- */
/* Async SPI helpers for double-buffered flush (Step 1)                      */
/* -------------------------------------------------------------------------- */

/* Async flush: a dedicated task streams the finished framebuffer to the panel
 * while the main task renders the next frame into the other buffer.
 *
 * PSRAM -> SPI: ESP-IDF's spi_master only DMAs from internal DMA-capable RAM
 * (it silently allocates + copies a bounce buffer for anything else, per
 * transaction). So we do the copy ourselves into two small internal bounce
 * buffers and ping-pong them: while one is on the wire the other is refilled.
 *
 * Rules that the old code broke:
 *  - spi_transaction_t objects passed to spi_device_queue_trans() must stay
 *    valid until spi_device_get_trans_result() returns them (so: static array,
 *    not stack locals).
 *  - SPI_TRANS_USE_TXDATA is only for <= 32-bit payloads. Don't set it with tx_buffer.
 *  - DC must be high for the pixel data after RAMWR.
 *  - Don't block on completion inside display_fb_flush(), or nothing overlaps. */

#define FLUSH_ROWS_PER_CHUNK  16          /* 320*2*16 = 10 KB per bounce buffer */
#define FLUSH_NUM_BOUNCE      2           /* must be <= queue_size */

static uint16_t        *s_bounce[FLUSH_NUM_BOUNCE];
static spi_transaction_t s_flush_tx[FLUSH_NUM_BOUNCE];
static SemaphoreHandle_t s_flush_req  = NULL;   /* main -> flush task: go */
static SemaphoreHandle_t s_flush_done = NULL;   /* flush task -> main: finished */
static TaskHandle_t      s_flush_task = NULL;

/* Stream the whole s_fb_front to the panel. Runs on the flush task only. */
static void flush_front_to_panel(void)
{
    const uint16_t w = g_lcd_width, h = g_lcd_height;
    const uint16_t *src = s_fb_front;

    display_set_addr_window(0, 0, w - 1, h - 1);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);          /* everything from here is pixel data */

    int in_flight = 0;
    int chunk = 0;
    for (uint16_t row = 0; row < h; row += FLUSH_ROWS_PER_CHUNK, chunk++) {
        uint16_t rows = FLUSH_ROWS_PER_CHUNK;
        if (row + rows > h) rows = h - row;
        size_t bytes = (size_t)w * rows * sizeof(uint16_t);
        int slot = chunk % FLUSH_NUM_BOUNCE;

        /* Slot still owned by the SPI driver? Reclaim the oldest transaction (FIFO). */
        if (in_flight == FLUSH_NUM_BOUNCE) {
            spi_transaction_t *done;
            ESP_ERROR_CHECK(spi_device_get_trans_result(g_lcd_dev, &done, portMAX_DELAY));
            in_flight--;
        }

        memcpy(s_bounce[slot], &src[(size_t)row * w], bytes);
        memset(&s_flush_tx[slot], 0, sizeof(s_flush_tx[slot]));
        s_flush_tx[slot].length = bytes * 8;
        s_flush_tx[slot].tx_buffer = s_bounce[slot];
        ESP_ERROR_CHECK(spi_device_queue_trans(g_lcd_dev, &s_flush_tx[slot], portMAX_DELAY));
        in_flight++;
    }
    while (in_flight > 0) {
        spi_transaction_t *done;
        ESP_ERROR_CHECK(spi_device_get_trans_result(g_lcd_dev, &done, portMAX_DELAY));
        in_flight--;
    }
}

static void flush_task(void *arg)
{
    (void)arg;
    while (1) {
        xSemaphoreTake(s_flush_req, portMAX_DELAY);
        flush_front_to_panel();
        s_flush_in_flight = false;
        xSemaphoreGive(s_flush_done);
    }
}

/* -------------------------------------------------------------------------- */
/* Panel initialization                                                       */
/* -------------------------------------------------------------------------- */

static void lcd_reset(void)
{
    if (LCD_RST_GPIO < 0) {
        ESP_LOGW(TAG, "No reset GPIO configured; assuming reset tied high");
        return;
    }
    /* Hardware reset: pull RST low, wait, release high, wait for panel ready. */
    gpio_set_level(LCD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(150));  /* ILI9341 needs >120 ms after reset */
}

static void lcd_init_sequence(void)
{
    /* Software reset. The ILI9341 needs ~5 ms minimum after this; we wait 150 ms
     * to be safe so all registers return to default before we program them. */
    lcd_cmd(ILI9341_SWRESET);
    vTaskDelay(pdMS_TO_TICKS(150));

    /* Power control B */
    lcd_cmd_data(0xCF, (uint8_t[]){0x00, 0xC1, 0x30}, 3);
    /* Power control A */
    lcd_cmd_data(0xCB, (uint8_t[]){0x39, 0x2C, 0x00, 0x34, 0x02}, 5);
    /* Driver timing control A */
    lcd_cmd_data(0xE8, (uint8_t[]){0x85, 0x00, 0x78}, 3);
    /* Driver timing control B */
    lcd_cmd_data(0xEA, (uint8_t[]){0x00, 0x00}, 2);
    /* Power-on sequence control */
    lcd_cmd_data(0xED, (uint8_t[]){0x64, 0x03, 0x12, 0x81}, 4);
    /* Pump ratio control */
    lcd_cmd_data(0xF7, (uint8_t[]){0x20}, 1);
    /* Power control 1 */
    lcd_cmd_data(ILI9341_PWCTRL1, (uint8_t[]){0x23}, 1);
    /* Power control 2 */
    lcd_cmd_data(ILI9341_PWCTRL2, (uint8_t[]){0x10}, 1);
    /* VCOM control 1 */
    lcd_cmd_data(ILI9341_VMCTRL1, (uint8_t[]){0x3E, 0x28}, 2);
    /* VCOM control 2 */
    lcd_cmd_data(ILI9341_VMCTRL2, (uint8_t[]){0x86}, 1);
    /* Memory access control: landscape, RGB */
    lcd_cmd_data(ILI9341_MADCTL, (uint8_t[]){LCD_MADCTL_LANDSCAPE}, 1);
    /* Pixel format: 16-bit RGB565 */
    lcd_cmd_data(ILI9341_PIXFMT, (uint8_t[]){0x55}, 1);
    /* Frame rate control */
    lcd_cmd_data(ILI9341_FRCTRL1, (uint8_t[]){0x00, 0x13}, 2);
    /* Display function control */
    lcd_cmd_data(ILI9341_DFCTRL, (uint8_t[]){0x08, 0x82, 0x27}, 3);
    /* Gamma set */
    lcd_cmd_data(ILI9341_GAMMASET, (uint8_t[]){0x01}, 1);
    /* Positive gamma correction */
    lcd_cmd_data(ILI9341_GAMMAPOS,
        (uint8_t[]){0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1,
                    0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00}, 15);
    /* Negative gamma correction */
    lcd_cmd_data(ILI9341_GAMMANEG,
        (uint8_t[]){0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1,
                    0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F}, 15);
    /* Exit sleep mode — requires >= 120 ms before DISPON */
    lcd_cmd(ILI9341_SLPOUT);
    vTaskDelay(pdMS_TO_TICKS(150));
    /* Display on */
    lcd_cmd(ILI9341_DISPON);
    vTaskDelay(pdMS_TO_TICKS(100));
}

void display_init(void)
{
    /* -------- SPI2 bus -------- */
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = LCD_MOSI_GPIO,
        .miso_io_num = LCD_MISO_GPIO,
        .sclk_io_num = LCD_SCK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = (int)g_lcd_width * 16 * 2,   /* one flush chunk (16 rows RGB565) */
        .flags = 0,
        .intr_flags = 0,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO));

    /* -------- ILI9341 device on SPI2 -------- */
    spi_device_interface_config_t dev_cfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,                          /* CPOL=0, CPHA=0 */
        .clock_speed_hz = LCD_SPI_HZ,
        .spics_io_num = LCD_CS_GPIO,
        .queue_size = 4,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_SPI_HOST, &dev_cfg, &g_lcd_dev));

    /* -------- GPIO: DC (and optional RST) -------- */
    gpio_config_t dc_cfg = {
        .pin_bit_mask = BIT64(LCD_DC_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&dc_cfg));
    if (LCD_RST_GPIO >= 0) {
        gpio_config_t rst_cfg = {
            .pin_bit_mask = BIT64(LCD_RST_GPIO),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&rst_cfg));
    }

    /* -------- GPIO: Backlight (optional) -------- */
#if LCD_BL_GPIO >= 0
    {
        gpio_config_t bl_cfg = {
            .pin_bit_mask = BIT64(LCD_BL_GPIO),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&bl_cfg));
        gpio_set_level(LCD_BL_GPIO, 1);  /* backlight on */
        ESP_LOGI(TAG, "Backlight on GPIO %d", LCD_BL_GPIO);
    }
#endif

    /* -------- Panel -------- */
    lcd_reset();
    lcd_init_sequence();

    /* -------- Test pattern: solid background fill to verify display works -------- */
    display_clear(CONFIG_BG_COLOR);

    ESP_LOGI(TAG, "ILI9341 initialized on SPI2 @ %d Hz, %ux%u landscape",
             LCD_SPI_HZ, LCD_WIDTH, LCD_HEIGHT);
}

/* -------------------------------------------------------------------------- */
/* Drawing primitives                                                         */
/* -------------------------------------------------------------------------- */

void display_clear(uint16_t color)
{
    display_set_addr_window(0, 0, g_lcd_width - 1, g_lcd_height - 1);

    /* Fill the row buffer once with the byte-swapped color. */
    uint16_t swapped = SWAP16(color);
    for (uint16_t i = 0; i < g_lcd_width; i++) {
        s_row_buf[i] = swapped;
    }

    /* Stream the row buffer for every row. No full framebuffer allocated. */
    gpio_set_level(LCD_DC_GPIO, 0);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);
    for (uint16_t row = 0; row < g_lcd_height; row++) {
        spi_transaction_t t = {
            .length = g_lcd_width * 2 * 8,
            .tx_buffer = s_row_buf,
        };
        ESP_ERROR_CHECK(spi_device_polling_transmit(g_lcd_dev, &t));
    }
}

void display_set_addr_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t col[4] = { x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF };
    uint8_t row[4] = { y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF };
    lcd_cmd_data(ILI9341_CASET, col, 4);
    lcd_cmd_data(ILI9341_RASET, row, 4);
}

void display_draw_pixel(uint16_t x, uint16_t y, uint16_t color)
{
    if (x >= g_lcd_width || y >= g_lcd_height) {
        return;
    }
    display_set_addr_window(x, y, x, y);
    gpio_set_level(LCD_DC_GPIO, 0);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);
    uint16_t c = SWAP16(color);
    spi_transaction_t t = {
        .length = 16,
        .tx_buffer = &c,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(g_lcd_dev, &t));
}

void display_draw_hline(uint16_t x0, uint16_t x1, uint16_t y, uint16_t color)
{
    if (y >= g_lcd_height) return;
    if (x0 > x1) { uint16_t tmp = x0; x0 = x1; x1 = tmp; }
    if (x1 >= g_lcd_width) x1 = g_lcd_width - 1;

    uint16_t count = x1 - x0 + 1;
    uint16_t swapped = SWAP16(color);
    for (uint16_t i = 0; i < count; i++) s_row_buf[i] = swapped;

    display_set_addr_window(x0, y, x1, y);
    gpio_set_level(LCD_DC_GPIO, 0);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);
    spi_transaction_t t = {
        .length = count * 2 * 8,
        .tx_buffer = s_row_buf,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(g_lcd_dev, &t));
}

void display_draw_vline(uint16_t x, uint16_t y0, uint16_t y1, uint16_t color)
{
    if (x >= g_lcd_width) return;
    if (y0 > y1) { uint16_t tmp = y0; y0 = y1; y1 = tmp; }
    if (y1 >= g_lcd_height) y1 = g_lcd_height - 1;

    uint16_t count = y1 - y0 + 1;
    uint16_t swapped = SWAP16(color);
    for (uint16_t i = 0; i < count; i++) s_row_buf[i] = swapped;

    display_set_addr_window(x, y0, x, y1);
    gpio_set_level(LCD_DC_GPIO, 0);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);
    spi_transaction_t t = {
        .length = count * 2 * 8,
        .tx_buffer = s_row_buf,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(g_lcd_dev, &t));
}

void display_draw_crosshair(int16_t x, int16_t y, uint16_t color, uint16_t half_len)
{
    if (x < 0 || x >= (int16_t)g_lcd_width || y < 0 || y >= (int16_t)g_lcd_height) {
        return;
    }
    uint16_t ux = (uint16_t)x;
    uint16_t uy = (uint16_t)y;

    /* Horizontal arm: clamp to screen. */
    int16_t hx0 = x - (int16_t)half_len;
    int16_t hx1 = x + (int16_t)half_len;
    if (hx0 < 0) hx0 = 0;
    if (hx1 >= (int16_t)g_lcd_width) hx1 = g_lcd_width - 1;
    display_draw_hline((uint16_t)hx0, (uint16_t)hx1, uy, color);

    /* Vertical arm. */
    int16_t hy0 = y - (int16_t)half_len;
    int16_t hy1 = y + (int16_t)half_len;
    if (hy0 < 0) hy0 = 0;
    if (hy1 >= (int16_t)g_lcd_height) hy1 = g_lcd_height - 1;
    display_draw_vline(ux, (uint16_t)hy0, (uint16_t)hy1, color);

    /* Center dot for visibility. */
    display_draw_pixel(ux, uy, color);
}

/* -------------------------------------------------------------------------- */
/* Framebuffer mode (PSRAM-backed)                                            */
/* -------------------------------------------------------------------------- */

bool display_fb_alloc(void)
{
    size_t fb_bytes = (size_t)g_lcd_width * (size_t)g_lcd_height * sizeof(uint16_t);

    if (s_fb_front != NULL) {
        ESP_LOGW(TAG, "Framebuffers already allocated");
        return true;
    }

    s_fb_front = (uint16_t *)heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    s_fb_back  = (uint16_t *)heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    s_zbuf     = (uint16_t *)heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    size_t bounce_bytes = (size_t)g_lcd_width * FLUSH_ROWS_PER_CHUNK * sizeof(uint16_t);
    for (int i = 0; i < FLUSH_NUM_BOUNCE; i++) {
        s_bounce[i] = (uint16_t *)heap_caps_malloc(bounce_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }

    bool ok = s_fb_front && s_fb_back && s_zbuf;
    for (int i = 0; i < FLUSH_NUM_BOUNCE; i++) ok = ok && s_bounce[i];
    if (!ok) {
        ESP_LOGE(TAG, "Framebuffer / bounce allocation failed");
        display_fb_free();
        return false;
    }

    memset(s_fb_front, 0, fb_bytes);
    memset(s_fb_back, 0, fb_bytes);

    s_flush_req  = xSemaphoreCreateBinary();
    s_flush_done = xSemaphoreCreateBinary();
    if (!s_flush_req || !s_flush_done) {
        ESP_LOGE(TAG, "Failed to create flush semaphores");
        display_fb_free();
        return false;
    }
    xSemaphoreGive(s_flush_done);            /* nothing in flight yet */

    /* Pinned to core 0: the SPI interrupt is allocated on the core that called
     * display_init() (app_main), so keep the flush task next to it. */
    if (xTaskCreatePinnedToCore(flush_task, "lcd_flush", 4096, NULL, 5,
                                &s_flush_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create flush task");
        display_fb_free();
        return false;
    }

    ESP_LOGI(TAG, "Double-buffered framebuffers (%u bytes each) + z-buffer in PSRAM (%ux%u), %u-byte DMA bounce x%d",
             (unsigned)fb_bytes, g_lcd_width, g_lcd_height, (unsigned)bounce_bytes, FLUSH_NUM_BOUNCE);
    return true;
}

void display_fb_free(void)
{
    if (s_flush_task) {
        vTaskDelete(s_flush_task);
        s_flush_task = NULL;
    }
    if (s_flush_req)  { vSemaphoreDelete(s_flush_req);  s_flush_req = NULL; }
    if (s_flush_done) { vSemaphoreDelete(s_flush_done); s_flush_done = NULL; }
    for (int i = 0; i < FLUSH_NUM_BOUNCE; i++) {
        if (s_bounce[i]) { heap_caps_free(s_bounce[i]); s_bounce[i] = NULL; }
    }
    if (s_fb_front) { heap_caps_free(s_fb_front); s_fb_front = NULL; }
    if (s_fb_back)  { heap_caps_free(s_fb_back);  s_fb_back = NULL; }
    if (s_zbuf)     { heap_caps_free(s_zbuf);     s_zbuf = NULL; }
    s_flush_in_flight = false;
}

bool display_fb_is_flushing(void)
{
    return s_flush_in_flight;
}

/* The buffer to draw into. It is never the one being sent: display_fb_flush()
 * waits for the previous transfer before it swaps. */
uint16_t *display_fb_get(void)
{
    return s_fb_back;
}

uint16_t *display_zbuf_get(void)
{
    return s_zbuf;
}

void display_fb_clear(uint16_t color)
{
    if (s_fb_back == NULL) {
        return;
    }
    uint16_t swapped = SWAP16(color);
    size_t px = (size_t)g_lcd_width * (size_t)g_lcd_height;
    for (size_t i = 0; i < px; i++) {
        s_fb_back[i] = swapped;
    }
}

void display_zbuf_clear(void)
{
    if (s_zbuf == NULL) {
        return;
    }
    size_t px = (size_t)g_lcd_width * (size_t)g_lcd_height;
    for (size_t i = 0; i < px; i++) {
        s_zbuf[i] = 0xFFFF;
    }
}

/* Hand the finished back buffer to the flush task and return immediately.
 * Blocks only if the PREVIOUS flush is still running (i.e. rendering was
 * faster than the SPI link), which also guarantees the next draw buffer is idle. */
void display_fb_flush(void)
{
    if (s_fb_back == NULL) {
        return;
    }
    xSemaphoreTake(s_flush_done, portMAX_DELAY);

    uint16_t *tmp = s_fb_front;      /* swap: finished frame -> front (sent), old front -> back (drawn into) */
    s_fb_front = s_fb_back;
    s_fb_back = tmp;

    s_flush_in_flight = true;
    xSemaphoreGive(s_flush_req);
}

/* Wait for the current async flush to complete. Blocks until DMA transfer finishes.
 * Use after calling display_fb_flush() to measure actual DMA time or ensure
 * the framebuffer is no longer being read by the SPI controller. */
void display_fb_wait_flush(void)
{
    xSemaphoreTake(s_flush_done, portMAX_DELAY);
}

/* Synchronous partial flush of the last completed frame (not double-buffered). */
void display_fb_flush_rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    if (s_fb_front == NULL || x0 >= g_lcd_width || y0 >= g_lcd_height) {
        return;
    }
    if (x1 >= g_lcd_width) x1 = g_lcd_width - 1;
    if (y1 >= g_lcd_height) y1 = g_lcd_height - 1;

    xSemaphoreTake(s_flush_done, portMAX_DELAY);   /* flush task must be idle */

    uint16_t w = x1 - x0 + 1;
    uint16_t h = y1 - y0 + 1;
    size_t row_bytes = (size_t)w * sizeof(uint16_t);

    display_set_addr_window(x0, y0, x1, y1);
    lcd_cmd(ILI9341_RAMWR);
    gpio_set_level(LCD_DC_GPIO, 1);
    for (uint16_t row = 0; row < h; row++) {
        /* polling transmit from PSRAM goes through the driver's bounce path; fine for rare partial updates */
        spi_transaction_t t = {
            .length = row_bytes * 8,
            .tx_buffer = &s_fb_front[(size_t)(y0 + row) * (size_t)g_lcd_width + x0],
        };
        ESP_ERROR_CHECK(spi_device_polling_transmit(g_lcd_dev, &t));
    }

    xSemaphoreGive(s_flush_done);
}
