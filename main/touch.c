#include "config.h"
#include "touch.h"
#include "display.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "touch";

/* -------------------------------------------------------------------------- */
/* Kconfig-backed configuration                                               */
/* -------------------------------------------------------------------------- */
#define TOUCH_CS_GPIO     CONFIG_PIN_NUM_TOUCH_CS
#define TOUCH_CLK_GPIO    CONFIG_PIN_NUM_TOUCH_CLK
#define TOUCH_DIN_GPIO    CONFIG_PIN_NUM_TOUCH_DIN   /* controller MOSI */
#define TOUCH_DO_GPIO     CONFIG_PIN_NUM_TOUCH_DO    /* controller MISO */
#define TOUCH_IRQ_GPIO    CONFIG_PIN_NUM_TOUCH_IRQ

#define TOUCH_SPI_HZ      CONFIG_SPI_TOUCH_HZ
#define TOUCH_SPI_HOST    SPI3_HOST

#define TOUCH_SAMPLES   CONFIG_TOUCH_SAMPLES
#define TOUCH_EMA_ALPHA CONFIG_TOUCH_EMA_ALPHA
#define TOUCH_DEADZONE  CONFIG_TOUCH_DEADZONE
#define TOUCH_DEBUG     CONFIG_TOUCH_DEBUG

#define CAL_X_MIN         CONFIG_CAL_X_MIN
#define CAL_X_MAX         CONFIG_CAL_X_MAX
#define CAL_Y_MIN         CONFIG_CAL_Y_MIN
#define CAL_Y_MAX         CONFIG_CAL_Y_MAX
#define CAL_SWAP_AXES     CONFIG_CAL_SWAP_AXES
#define CAL_INVERT_X      CONFIG_CAL_INVERT_X
#define CAL_INVERT_Y      CONFIG_CAL_INVERT_Y

/* -------------------------------------------------------------------------- */
/* XPT2046 commands (control byte: S A2 A1 A0 MODE SER/DFR PD1 PD0)           */
/* -------------------------------------------------------------------------- */
#define XPT2046_READ_X    0xD0   /* measure X position, 12-bit, differential (SER/DFR=0) */
#define XPT2046_READ_Y    0x90   /* measure Y position, 12-bit, differential (SER/DFR=0) */

/* -------------------------------------------------------------------------- */
/* Runtime state                                                              */
/* -------------------------------------------------------------------------- */
spi_device_handle_t g_touch_dev = NULL;

/* EMA smoothing state (per-mille alpha: weight on new sample). */
static int16_t s_ema_x = -1;
static int16_t s_ema_y = -1;

/* Last reported position (for deadzone comparison). */
static int16_t s_last_x = -1;
static int16_t s_last_y = -1;

/* -------------------------------------------------------------------------- */
/* Low-level SPI                                                              */
/* -------------------------------------------------------------------------- */

/*
 * Send one command byte and clock back a 12-bit ADC result.
 *
 * The XPT2046 shifts out the result on the 2nd through 13th clocks after the
 * command byte, so we transmit [cmd, 0x00, 0x00] (24 clocks) full-duplex and
 * take rx[1:2] as the high/low bytes, then >>3 to align the 12-bit value.
 */
static int16_t xpt2046_read_channel(uint8_t cmd)
{
    uint8_t tx[3] = { cmd, 0x00, 0x00 };
    uint8_t rx[3] = { 0x00, 0x00, 0x00 };

    spi_transaction_t t = {
        .length = 24,          /* 3 bytes */
        .rxlength = 24,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(g_touch_dev, &t));

    int16_t val = ((int16_t)rx[1] << 8) | rx[2];
    val >>= 3;                 /* align 12-bit result to LSB */
    if (val < 0) val = 0;
    if (val > 4095) val = 4095;
    return val;
}

/* -------------------------------------------------------------------------- */
/* Calibration                                                                */
/* -------------------------------------------------------------------------- */

/*
 * Map a raw 12-bit ADC reading into display-space pixels, clamped to the
 * output range. `invert` mirrors the axis.
 */
static int16_t calibrate_axis(int16_t raw,
                              int32_t raw_min, int32_t raw_max,
                              int32_t out_min, int32_t out_max,
                              bool invert)
{
    if (raw < raw_min) raw = raw_min;
    if (raw > raw_max) raw = raw_max;

    int32_t span = raw_max - raw_min;
    if (span <= 0) span = 1;
    int32_t val = ((int32_t)raw - raw_min) * (out_max - out_min) / span;

    if (invert) {
        val = out_max - val;
    }
    if (val < out_min) val = out_min;
    if (val > out_max) val = out_max;
    return (int16_t)val;
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                 */
/* -------------------------------------------------------------------------- */

void touch_init(void)
{
    /* -------- SPI3 bus (independent controller from the display's SPI2) -------- */
    spi_bus_config_t bus_cfg = {
        .mosi_io_num = TOUCH_DIN_GPIO,
        .miso_io_num = TOUCH_DO_GPIO,
        .sclk_io_num = TOUCH_CLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 8,        /* touch transfers are tiny (3 bytes) */
        .flags = 0,
        .intr_flags = 0,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(TOUCH_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO));

    /* -------- XPT2046 device on SPI3 -------- */
    spi_device_interface_config_t dev_cfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,                   /* CPOL=0, CPHA=0 */
        .clock_speed_hz = TOUCH_SPI_HZ,
        .spics_io_num = TOUCH_CS_GPIO,
        .queue_size = 2,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(TOUCH_SPI_HOST, &dev_cfg, &g_touch_dev));

    /* -------- T_IRQ input (active low), pulled up -------- */
    gpio_config_t irq_cfg = {
        .pin_bit_mask = BIT64(TOUCH_IRQ_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&irq_cfg));

    /* Touch power-on: issue a dummy X read to bring the ADC out of power-down
     * and enable the PENIRQ output, following the XPT2046 recommended sequence. */
    (void)xpt2046_read_channel(XPT2046_READ_X);

    ESP_LOGI(TAG, "XPT2046 initialized on SPI3 @ %d Hz, IRQ GPIO %d (active low)",
             TOUCH_SPI_HZ, TOUCH_IRQ_GPIO);
}

void touch_reset(void)
{
    s_ema_x = -1;
    s_ema_y = -1;
    s_last_x = -1;
    s_last_y = -1;
}

bool touch_get_position(int16_t *x, int16_t *y)
{
    /* T_IRQ is active low: low means the screen is being touched. */
    if (gpio_get_level(TOUCH_IRQ_GPIO) != 0) {
        return false;
    }

    /* The first sample after a channel switch / touch begin is noisy; discard it. */
    (void)xpt2046_read_channel(XPT2046_READ_X);
    (void)xpt2046_read_channel(XPT2046_READ_Y);

    /* Take a few samples and average to reduce jitter. */
    const uint8_t n = 4;
    int32_t sum_x = 0, sum_y = 0;
    for (uint8_t i = 0; i < n; i++) {
        sum_x += xpt2046_read_channel(XPT2046_READ_X);
        sum_y += xpt2046_read_channel(XPT2046_READ_Y);
    }
    int16_t raw_x = (int16_t)(sum_x / n);
    int16_t raw_y = (int16_t)(sum_y / n);

    /* Map raw readings to display coordinates. */
    int16_t disp_x, disp_y;
    if (CAL_SWAP_AXES) {
        /* Panel mounted rotated 90 deg: Y channel drives display X,
         * X channel drives display Y. Each axis uses its own cal range. */
        disp_x = calibrate_axis(raw_y, CAL_X_MIN, CAL_X_MAX,
                                0, g_lcd_width - 1, CAL_INVERT_X);
        disp_y = calibrate_axis(raw_x, CAL_Y_MIN, CAL_Y_MAX,
                                0, g_lcd_height - 1, CAL_INVERT_Y);
    } else {
        disp_x = calibrate_axis(raw_x, CAL_X_MIN, CAL_X_MAX,
                                0, g_lcd_width - 1, CAL_INVERT_X);
        disp_y = calibrate_axis(raw_y, CAL_Y_MIN, CAL_Y_MAX,
                                0, g_lcd_height - 1, CAL_INVERT_Y);
    }

#if TOUCH_DEBUG
    ESP_LOGI(TAG, "raw X=%d Y=%d -> disp X=%d Y=%d (swap=%d invX=%d invY=%d)",
             raw_x, raw_y, disp_x, disp_y,
             CAL_SWAP_AXES, CAL_INVERT_X, CAL_INVERT_Y);
#endif

    /* ---- EMA smoothing -------------------------------------------------- */
    if (s_ema_x < 0) {
        s_ema_x = disp_x;
        s_ema_y = disp_y;
    } else {
        /* filtered = alpha * new + (1000 - alpha) * old, all in per-mille */
        s_ema_x = (int16_t)(((int32_t)TOUCH_EMA_ALPHA * disp_x +
                            (int32_t)(1000 - TOUCH_EMA_ALPHA) * s_ema_x) / 1000);
        s_ema_y = (int16_t)(((int32_t)TOUCH_EMA_ALPHA * disp_y +
                            (int32_t)(1000 - TOUCH_EMA_ALPHA) * s_ema_y) / 1000);
    }

    /* ---- Deadzone: ignore jitter below threshold ------------------------ */
    if (TOUCH_DEADZONE > 0 && s_last_x >= 0 && s_last_y >= 0) {
        int16_t dx = s_ema_x - s_last_x;
        int16_t dy = s_ema_y - s_last_y;
        if ((dx < 0 ? -dx : dx) < TOUCH_DEADZONE &&
            (dy < 0 ? -dy : dy) < TOUCH_DEADZONE) {
            /* Movement too small — keep last reported position */
            *x = s_last_x;
            *y = s_last_y;
            return true;
        }
    }

    s_last_x = s_ema_x;
    s_last_y = s_ema_y;
    *x = s_ema_x;
    *y = s_ema_y;
    return true;
}
