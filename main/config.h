#ifndef _CONFIG_H_
#define _CONFIG_H_

/*
 * Compile-time configuration for the ILI9341 + XPT2046 test.
 *
 * sdkconfig.h is included first so that values set in menuconfig (via
 * Kconfig.projbuild) take precedence. Any symbol not defined there falls back
 * to the hardware-spec GPIO / SPI / calibration defaults below.
 *
 * Hardware spec (task):
 *   ILI9341 on SPI2: CS10 RST8 DC9 MOSI11 SCK12 MISO13
 *   XPT2046 on SPI3: T_CS17 T_CLK18 T_DIN16 T_DO15 T_IRQ14
 *   Both buses initially at 40 MHz; 320x240 landscape display.
 */
#include "sdkconfig.h"

/* ---- Display (ILI9341, SPI2) ---- */
#ifndef CONFIG_PIN_NUM_LCD_CS
#define CONFIG_PIN_NUM_LCD_CS 10
#endif
#ifndef CONFIG_PIN_NUM_LCD_RST
#define CONFIG_PIN_NUM_LCD_RST 8
#endif
#ifndef CONFIG_PIN_NUM_LCD_DC
#define CONFIG_PIN_NUM_LCD_DC 9
#endif
#ifndef CONFIG_PIN_NUM_LCD_BL
#define CONFIG_PIN_NUM_LCD_BL -1
#endif
#ifndef CONFIG_PIN_NUM_LCD_MOSI
#define CONFIG_PIN_NUM_LCD_MOSI 11
#endif
#ifndef CONFIG_PIN_NUM_LCD_SCK
#define CONFIG_PIN_NUM_LCD_SCK 12
#endif
#ifndef CONFIG_PIN_NUM_LCD_MISO
#define CONFIG_PIN_NUM_LCD_MISO 13
#endif
#ifndef CONFIG_SPI_LCD_HZ
#define CONFIG_SPI_LCD_HZ 40000000
#endif
#ifndef CONFIG_LCD_WIDTH
#define CONFIG_LCD_WIDTH 320
#endif
#ifndef CONFIG_LCD_HEIGHT
#define CONFIG_LCD_HEIGHT 240
#endif

/* ---- Touch (XPT2046, SPI3) ---- */
#ifndef CONFIG_PIN_NUM_TOUCH_CS
#define CONFIG_PIN_NUM_TOUCH_CS 17
#endif
#ifndef CONFIG_PIN_NUM_TOUCH_CLK
#define CONFIG_PIN_NUM_TOUCH_CLK 18
#endif
#ifndef CONFIG_PIN_NUM_TOUCH_DIN
#define CONFIG_PIN_NUM_TOUCH_DIN 16
#endif
#ifndef CONFIG_PIN_NUM_TOUCH_DO
#define CONFIG_PIN_NUM_TOUCH_DO 15
#endif
#ifndef CONFIG_PIN_NUM_TOUCH_IRQ
#define CONFIG_PIN_NUM_TOUCH_IRQ 14
#endif
#ifndef CONFIG_SPI_TOUCH_HZ
#define CONFIG_SPI_TOUCH_HZ 2000000
#endif
#ifndef CONFIG_TOUCH_DEBUG
#define CONFIG_TOUCH_DEBUG 0
#endif

/* ---- Touch sampling & smoothing ---- */
#ifndef CONFIG_TOUCH_SAMPLES
#define CONFIG_TOUCH_SAMPLES 4       /* raw ADC samples averaged per read */
#endif
#ifndef CONFIG_TOUCH_EMA_ALPHA
#define CONFIG_TOUCH_EMA_ALPHA 700   /* EMA weight on new sample, per-mille (700 = 70%) */
#endif
#ifndef CONFIG_TOUCH_DEADZONE
#define CONFIG_TOUCH_DEADZONE 2      /* min pixel movement to report (0 = disabled) */
#endif

/* ---- Touch calibration (per-panel; adjust with TOUCH_DEBUG) ---- */
#ifndef CONFIG_CAL_X_MIN
#define CONFIG_CAL_X_MIN 200
#endif
#ifndef CONFIG_CAL_X_MAX
#define CONFIG_CAL_X_MAX 3800
#endif
#ifndef CONFIG_CAL_Y_MIN
#define CONFIG_CAL_Y_MIN 200
#endif
#ifndef CONFIG_CAL_Y_MAX
#define CONFIG_CAL_Y_MAX 3800
#endif
#ifndef CONFIG_CAL_SWAP_AXES
#define CONFIG_CAL_SWAP_AXES 1
#endif
#ifndef CONFIG_CAL_INVERT_X
#define CONFIG_CAL_INVERT_X 0
#endif
#ifndef CONFIG_CAL_INVERT_Y
#define CONFIG_CAL_INVERT_Y 1
#endif

/* ---- Screen background (task requires black) ---- */
#ifndef CONFIG_BG_COLOR
#define CONFIG_BG_COLOR 0  /* 0x0000 = black */
#endif

/* ---- Crosshair ---- */
#ifndef CONFIG_CROSSHAIR_COLOR
#define CONFIG_CROSSHAIR_COLOR 65535  /* 0xFFFF = white */
#endif

/* ---- Rasteriser ---- */
/* When set to 1, use the scalar floating-point reference rasteriser instead of
 * the incremental integer edge-function rasteriser. Used to validate the
 * optimised path; leave at 0 for production. */
#ifndef CONFIG_RENDER_RASTER_REFERENCE
#define CONFIG_RENDER_RASTER_REFERENCE 0
#endif

#endif /* _CONFIG_H_ */
