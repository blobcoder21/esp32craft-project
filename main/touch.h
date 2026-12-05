#ifndef _TOUCH_H_
#define _TOUCH_H_

#include <stdint.h>
#include <stdbool.h>

#include "driver/spi_master.h"

/*
 * XPT2046 touchscreen driver on SPI3_HOST (independent of the display's SPI2).
 *
 * Reads the 12-bit X/Y ADC channels via SPI command bytes 0xD0 / 0x90.
 * T_IRQ (active low) is polled to detect a touch. Raw readings are mapped to
 * display coordinates using per-panel calibration constants exposed through
 * Kconfig (CAL_*). Axis swap / inversion are supported.
 *
 * No framebuffer and no GUI framework involved.
 */

/* SPI device handle for the XPT2046 (CS line managed by the driver). */
extern spi_device_handle_t g_touch_dev;

/* Initialize SPI3 bus + XPT2046 device, configure T_IRQ GPIO input. */
void touch_init(void);

/*
 * Return true if the screen is currently being touched and fill *x and *y
 * the calibrated display-space coordinates. Return false when not touched.
 */
bool touch_get_position(int16_t *x, int16_t *y);

/* Reset EMA smoothing state (call when touch is released so the next contact
 * starts fresh from the actual contact point). */
void touch_reset(void);

#endif /* _TOUCH_H_ */
