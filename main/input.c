#include "input.h"
#include "camera.h"

#include "driver/usb_serial_jtag.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "input";

/* USB-CDC (Serial/JTAG Debugging Unit) for serial commands */
#define GPIO_BREAK   GPIO_NUM_0
#define GPIO_PLACE   GPIO_NUM_2
#define GPIO_FORWARD GPIO_NUM_4

/* Input state */
static bool s_break_triggered = false;
static bool s_place_triggered = false;
static bool s_jump_triggered = false;
static bool s_fly_toggled = false;
static bool s_mode_toggled = false;
static bool s_zbuffer_toggled = false;
static float s_yaw_delta = 0.0f;
static float s_pitch_delta = 0.0f;
static float s_vel_x = 0.0f;
static float s_vel_y = 0.0f;
static float s_vel_z = 0.0f;

/* Escape-sequence state machine for arrow keys (ESC [ A/B/C/D) */
typedef enum {
    ESC_NONE,
    ESC_ESC,   /* received 0x1b */
    ESC_CSI,   /* received 0x1b '[' */
} esc_state_t;

static esc_state_t s_esc_state = ESC_NONE;

/* -------------------------------------------------------------------------- */
/* USB-CDC serial output                                                      */
/* -------------------------------------------------------------------------- */

void input_print(const char *str)
{
    if (str == NULL) {
        return;
    }
    usb_serial_jtag_write_bytes(str, strlen(str), 0);
}

void input_println(const char *str)
{
    input_print(str);
    usb_serial_jtag_write_bytes("\r\n", 2, 0);
}

/* -------------------------------------------------------------------------- */
/* Key byte processing                                                        */
/* -------------------------------------------------------------------------- */

static void process_key(char c)
{
    switch (c) {
        case 'w': case 'W': s_vel_x =  0.2f; break;
        case 's': case 'S': s_vel_x = -0.2f; break;
        case 'a': case 'A': s_vel_z = -0.2f; break;
        case 'd': case 'D': s_vel_z =  0.2f; break;
        case 'q': case 'Q': s_vel_y =  0.2f; break;  /* Up in space */
        case 'e': case 'E': s_vel_y = -0.2f; break;  /* Down in space */
        case 'b': case 'B': s_break_triggered = true; break;
        case 'p': case 'P': s_place_triggered = true; break;
        case ' ':           s_jump_triggered = true; break;
        case 'f': case 'F': s_fly_toggled = true; break;
        case 'm': case 'M': s_mode_toggled = true; break;
        case 'z': case 'Z': s_zbuffer_toggled = true; break;
        default:
            ESP_LOGD(TAG, "Unknown command: %c", c);
            break;
    }
}

static void process_byte(char c)
{
    switch (s_esc_state) {
        case ESC_NONE:
            if (c == 0x1b) {          /* ESC - start of escape sequence */
                s_esc_state = ESC_ESC;
                return;
            }
            process_key(c);
            break;

        case ESC_ESC:
            if (c == '[') {           /* CSI introducer */
                s_esc_state = ESC_CSI;
                return;
            }
            s_esc_state = ESC_NONE;   /* malformed sequence, reset */
            break;

        case ESC_CSI:
            /* Arrow keys (cursor keys): */
            switch (c) {
                case 'A': s_pitch_delta =  5.0f; break;   /* Up arrow    -> look up    */
                case 'B': s_pitch_delta = -5.0f; break;   /* Down arrow  -> look down  */
                case 'C': s_yaw_delta = -10.0f; break;    /* Right arrow -> yaw right  */
                case 'D': s_yaw_delta =  10.0f; break;    /* Left arrow  -> yaw left   */
            }
            s_esc_state = ESC_NONE;
            break;
    }
}

/* -------------------------------------------------------------------------- */
/* Public API                                                                 */
/* -------------------------------------------------------------------------- */

void input_init(void)
{
    /* Install the USB Serial/JTAG (USB-CDC) driver. This exposes the
     * ESP32-S3's USB-Serial-JTAG Debugging Unit as a virtual COM port. */
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));

    /* GPIO stubs for device-specific buttons (inputs with pull-up) */
    gpio_config_t btn_cfg = {
        .pin_bit_mask = BIT64(GPIO_BREAK) | BIT64(GPIO_PLACE) | BIT64(GPIO_FORWARD),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    ESP_LOGI(TAG, "Input init: USB-CDC (Serial/JTAG) + GPIO stubs ready");
}

void input_poll(void)
{
    /* Reset action triggers and velocity each frame.
     * Serial has no key-up events, so we zero velocity and only re-apply it
     * when a key byte actually arrives (terminal auto-repeat keeps it going
     * while a key is held). Without this reset, a single key press would keep
     * you moving forever. */
    s_break_triggered = false;
    s_place_triggered = false;
    s_jump_triggered = false;
    s_fly_toggled = false;
    s_mode_toggled = false;
    s_zbuffer_toggled = false;
    s_vel_x = 0.0f;
    s_vel_y = 0.0f;
    s_vel_z = 0.0f;

    /* --- Serial input (non-blocking, USB-CDC) --- */
    uint8_t c;
    while (usb_serial_jtag_read_bytes(&c, 1, 0) > 0) {
        process_byte((char)c);
    }

    /* --- GPIO stub (device-specific buttons) --- */
    if (gpio_get_level(GPIO_BREAK) == 0) {
        s_break_triggered = true;
    }
    if (gpio_get_level(GPIO_PLACE) == 0) {
        s_place_triggered = true;
    }
    (void)gpio_get_level(GPIO_FORWARD);
}

void input_apply_velocity(float *vx, float *vy, float *vz)
{
    *vx = s_vel_x;
    *vy = s_vel_y;
    *vz = s_vel_z;
}

bool input_break_triggered(void)
{
    return s_break_triggered;
}

bool input_place_triggered(void)
{
    return s_place_triggered;
}

bool input_jump_triggered(void)
{
    return s_jump_triggered;
}

bool input_fly_toggled(void)
{
    return s_fly_toggled;
}

void input_look(float *yaw, float *pitch)
{
    *yaw += s_yaw_delta;
    *pitch += s_pitch_delta;
    s_yaw_delta = 0.0f;
    s_pitch_delta = 0.0f;
}

bool input_mode_toggled(void)
{
    return s_mode_toggled;
}

/* z pressed this frame (toggle z-buffer depth testing). */
bool input_zbuffer_toggled(void)
{
    return s_zbuffer_toggled;
}
