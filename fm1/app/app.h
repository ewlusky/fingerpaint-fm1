/* FINGERPAINT for the FM-1 – the app's half of the contract with the fm1-base platform.
 * SPDX-License-Identifier: MIT – Copyright (c) 2026 Evan (ewlusky). */
#pragma once
#include <stdint.h>
#include "plat.h"

#define APP_NAME "FINGERPAINT"
#define APP_SPLASH_RGB RGB(255, 110, 150)
#define APP_BLOCK 256u                   /* frames per audio block: 5.8 ms at 44.1 kHz */
#define APP_TOUCH                        /* velocity and pressure from the keys */
#define APP_BTDEV                        /* the pad over Bluetooth MIDI */
#define APP_USB_HOST_NAME                /* the pad's name when it is on the USB port */
#define APP_CANVAS_PX (240u * 32u)       /* the screen is drawn in strips of at most this many pixels */
#define APP_BLE_AT_BOOT (!fa_ble_off())  /* Bluetooth at power-on: as SETUP left it */
int fa_ble_off(void);
#define APP_OVERLOAD                     /* a block that took too long: one voice fewer */
void app_overload(void);

/* the store: the settings, the panel calibration (the platform's), Bluetooth's address and pairings */
enum { OBJ_SETTINGS, OBJ_PANEL, OBJ_BLE, OBJ_NOBJ };
#define APP_STORE_MAP {0xFC000u, 0xDC000u, 0xDE000u}

/* the contract: the platform calls these */
void app_init(void);
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);
void app_panic(void);
void app_ui_init(void);
void app_frame(void);
void app_input_only(void);
void app_say(const char *a, const char *b);
#define APP_TICK                         /* the keys and the loop buttons, read every millisecond (app.c) */
void app_tick(void);

/* the host simulator: the app's own checks (the "expect" of the scripts in tests/), and what its "reboot" forgets */
#define APP_HOST_EXPECT
int app_expect(const char *what, int *got);
#define APP_HOST_REBOOT
void app_host_reboot(void);
#define APP_HOST_CMD
int app_host_cmd(const char *cmd, const char *a, const char *b, const char *c, const char *d);
