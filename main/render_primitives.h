#ifndef _RENDER_PRIMITIVES_H_
#define _RENDER_PRIMITIVES_H_

#include <stdint.h>
#include <stdbool.h>

/* Screen dimensions (from display driver) */
extern uint16_t g_lcd_width;
extern uint16_t g_lcd_height;
#define SCR_W  ((int)g_lcd_width)
#define SCR_H  ((int)g_lcd_height)

/* Focal length in pixels */
#define FOV          128.0f
#define NEAR_CLIP    0.05f

/* Framebuffer pointer (PSRAM) - thread-local so both cores can
 * independently call display_fb_get() without a data race on the shared
 * global. Both cores see the same s_fb_back value during rendering. */
extern __thread uint16_t *g_fb;

/* Swap bytes for RGB565 */
uint16_t SWAP16(uint16_t c);

/* Thread-local y-range for clipping (two-core rendering) */
extern __thread int g_y_min;
extern __thread int g_y_max;
extern __thread bool g_y_range_init;

/* Initialize thread-local y-range */
void init_y_range(void);

/* Set y-range for current thread */
void set_y_range(int y_min, int y_max);

/* Get y-range for current thread */
void get_y_range(int *y_min, int *y_max);

/* Check if y coordinate is in current thread's range */
bool in_y_range(int y);

/* Write a single pixel to framebuffer with y-range clipping */
void fb_put_pixel(int x, int y, uint16_t color);

/* View frustum culling */
bool frustum_cull(const float viewV[4][3]);

/* Near-plane clipping */
int clip_near(const float in[][3], int n, float out[][3]);

/* Draw triangle into framebuffer (full screen).
 * z0, z1, z2 are view-space Z depths of the three vertices (used for z-buffer). */
void fill_triangle_fb(int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color,
                      float z0, float z1, float z2);

/* Draw triangle into framebuffer (y-range clipped for two-core).
 * z0, z1, z2 are view-space Z depths of the three vertices (used for z-buffer). */
void fill_triangle_fb_range(int x0, int y0, int x1, int y1, int x2, int y2,
                            uint16_t color, int y_min, int y_max,
                            float z0, float z1, float z2);

/* Draw line outline (full screen) */
void draw_outline(int x0, int y0, int x1, int y1);

/* Draw line outline (y-range clipped for two-core) */
void draw_outline_range(int x0, int y0, int x1, int y1,
                        int y_min, int y_max);

#endif /* _RENDER_PRIMITIVES_H_ */