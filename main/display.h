#ifndef _DISPLAY_H_
#define _DISPLAY_H_

#include <stdint.h>
#include <stdbool.h>

#include "driver/spi_master.h"

/*
 * ILI9341 display driver on SPI2_HOST.
 *
 * Uses the ESP-IDF native SPI master driver (driver/spi_master.h) with DMA
 * enabled on the bus. The DC line is toggled explicitly via GPIO so no
 * panel-IO abstraction layer is required — this keeps the driver small and the
 * SPI controller configuration explicit.
 *
 * Two rendering modes are supported:
 *   1. Immediate-mode primitives (clear, pixel, hline, vline, crosshair) —
 *      stream row buffers over SPI with no framebuffer. Used by the touch test.
 *   2. Framebuffer mode — a full RGB565 framebuffer (+ uint16_t z-buffer) is
 *      allocated in PSRAM and flushed to the panel with esp_lcd-style bitmap
 *      transfers. Used by the voxel engine.
 */

 /* Public handle to the ILI9341 SPI device. Initialized by display_init(). */
extern spi_device_handle_t g_lcd_dev;

/* Active screen dimensions (set by Kconfig, landscape orientation). */
extern uint16_t g_lcd_width;
extern uint16_t g_lcd_height;

/* Initialize SPI2 bus + ILI9341 panel, then clear the screen to black. */
void display_init(void);

/* Clear the entire screen to a single RGB565 color (immediate mode). */
void display_clear(uint16_t color);

/* Set the active column/row address window (inclusive). */
void display_set_addr_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

/* Draw a single pixel (immediate mode). */
void display_draw_pixel(uint16_t x, uint16_t y, uint16_t color);

/* Draw a horizontal line from x0 to x1 inclusive at row y. */
void display_draw_hline(uint16_t x0, uint16_t x1, uint16_t y, uint16_t color);

/* Draw a vertical line from y0 to y1 inclusive at column x. */
void display_draw_vline(uint16_t x, uint16_t y0, uint16_t y1, uint16_t color);

/* Draw a crosshair centred at (x, y). Half-length given in pixels. */
void display_draw_crosshair(int16_t x, int16_t y, uint16_t color, uint16_t half_len);

/* -------------------------------------------------------------------------- */
/* Framebuffer mode (PSRAM-backed)                                            */
/* -------------------------------------------------------------------------- */

/* Allocate the PSRAM framebuffer and z-buffer. Call after display_init(). */
bool display_fb_alloc(void);

/* Free the PSRAM framebuffer and z-buffer. */
void display_fb_free(void);

/* Check if a flush is in flight (reads volatile, no update needed) */
bool display_fb_is_flushing(void);

/* Get a pointer to the RGB565 framebuffer (PSRAM). Returns NULL if not allocated. */
uint16_t *display_fb_get(void);

/* Get a pointer to the uint16_t z-buffer (PSRAM). Returns NULL if not allocated. */
uint16_t *display_zbuf_get(void);

/* Clear the framebuffer to a single RGB565 color. */
void display_fb_clear(uint16_t color);

/* Clear the z-buffer to max depth. */
void display_zbuf_clear(void);

/* Flush the entire framebuffer to the display via SPI. */
void display_fb_flush(void);

/* Flush a dirty rectangle of the framebuffer to the display. */
void display_fb_flush_rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

/* Blit `rows` full-width rows starting at row y. pix must be DMA-capable internal RAM. */
void display_draw_rows(uint16_t y, uint16_t rows, const uint16_t *pix);

/* Wait for the current async flush to complete. Blocks until DMA transfer finishes.
 * Use after calling display_fb_flush() to measure actual DMA time or ensure
 * the framebuffer is no longer being read by the SPI controller. */
void display_fb_wait_flush(void);

#endif /* _DISPLAY_H_ */
