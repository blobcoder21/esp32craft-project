#ifndef _INPUT_H_
#define _INPUT_H_

#include <stdint.h>
#include <stdbool.h>

/*
 * Input handling: serial commands (USB-CDC / Serial-JTAG Debugging Unit)
 * and GPIO stub.
 *
 * Commands:
 *   w/a/s/d   - move forward/left/back/right
 *   space     - jump
 *   f         - toggle free-fly
 *   q/e       - move up / down (free-fly only)
 *   b/p       - break / place block
 *   m         - toggle render mode (legacy / greedy)
 *   z         - toggle z-buffer depth testing
 *   arrow keys - camera: left/right yaw, up/down pitch
 *
 * Ported from espcraft.ino handleSerialInput() + handleGPIOInputStub().
 */

/* Initialize USB-CDC input and GPIO stubs. */
void input_init(void);

/* Poll for input (non-blocking). Call once per frame. */
void input_poll(void);

/* Set camera movement velocity from input state. */
void input_apply_velocity(float *vx, float *vy, float *vz);

/* Check if break action was triggered. */
bool input_break_triggered(void);

/* Check if place action was triggered. */
bool input_place_triggered(void);

/* Space pressed this frame. */
bool input_jump_triggered(void);

/* f pressed this frame (toggle free-fly). */
bool input_fly_toggled(void);

/* m pressed this frame (toggle render mode). */
bool input_mode_toggled(void);

/* z pressed this frame (toggle z-buffer depth testing). */
bool input_zbuffer_toggled(void);

/* Adjust camera yaw/pitch from input. */
void input_look(float *yaw, float *pitch);

/* Write a string to the USB-CDC serial port (no newline). */
void input_print(const char *str);

/* Write a string to the USB-CDC serial port followed by CRLF. */
void input_println(const char *str);

#endif /* _INPUT_H_ */
