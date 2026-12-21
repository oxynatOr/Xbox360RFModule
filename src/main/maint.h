#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Why the module restarted straight into maintenance mode (kept in RTC memory across esp_restart) */
typedef enum {
  MAINT_BOOT_NONE = 0,
  MAINT_BOOT_REBOOT,     /* "Restart" on the web page */
  MAINT_BOOT_UPDATE,     /* after a firmware update */
  MAINT_BOOT_ROLLBACK,   /* after switching to the previous firmware */
} maint_boot_t;

/* Call once early in app_main. Returns the reason if the last software restart asked to come
 * back into maintenance mode, and clears the request. */
maint_boot_t maint_boot_reason(void);

/* Starts the Wi-Fi access point and the web server. 'cfg' must stay valid; the web page edits it.
 * 'wake' is shown on the page ("Woken: ..."). Needs nvs_flash_init(). */
esp_err_t maint_start(settings_t *cfg, const char *wake);

/* Restarts the idle timer (any action on the page or at the buttons) */
void maint_touch(void);

/* True once the idle time is over or "Go to sleep now" was pressed */
bool maint_should_sleep(void);

/* True while the web page waits for a confirmation at the module (show it on the LEDs) */
bool maint_confirm_pending(void);

/* A short button press: confirms a waiting request. Returns false if none was waiting,
 * so the press keeps its normal meaning (sync). */
bool maint_confirm_press(void);

#ifdef __cplusplus
}
#endif
