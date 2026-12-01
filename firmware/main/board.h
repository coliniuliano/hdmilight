/* Board support: the HDMI Light v3 oneboard (revision A) carries the splitter (GSV2001) and the grabber (MS2130), and
 * the ESP32-S31 runs both: oneboard.c (pins, MS2130 supply, HTTP endpoints), hdmi.c (GSV2001 over I2C), msflash.c
 * (MS2130 boot flash). */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* The LED strip's data pin: IO6 through the level shifter U9. Every other pin goes somewhere else, to the flash lines
 * or the splitter's reset for instance, so it is not a setting. */
#define HL_BOARD_LED_GPIO 6

void      hl_board_init(void);                 /* first thing in app_main: every board pin to its safe state */
void      hl_board_start(void);                /* start the splitter task; call once logging and NVS are up */
esp_err_t hl_board_register_http(void *httpd); /* /api/board, /api/edid, /api/cec, /api/ms2130, /api/ms2130/flash */
bool      hl_board_leds_blank(void);           /* the TV is known to be in standby and the LEDs are set to follow it */
bool      hl_board_capture_powered(void);      /* false = we switched the capture chip off, so its absence is not a fault */
void      hl_board_set_idle(bool idle);        /* nothing left to do: capture chip and status LED off (the splitter stays up) */
bool      hl_board_console(int argc, char **argv);   /* serial console commands of this board; false = not one of them */
void      hl_board_console_help(void);
