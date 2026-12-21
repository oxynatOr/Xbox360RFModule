#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  ORIENT_H = 0,   /* console lying flat */
  ORIENT_V = 1,   /* console standing */
} orient_t;

typedef struct {
  uint16_t hold_ms;      /* hold this long: turn controllers off (1000..8000) */
  uint16_t maint_ms;     /* hold this long: start maintenance mode (5000..20000) */
  uint8_t  timeout_min;  /* maintenance mode goes to sleep after this many idle minutes */
  uint8_t  orient;       /* orient_t */
  uint8_t  led_r, led_g, led_b;
  uint8_t  bright;       /* 0..100 % */
  char     ssid[33];
  char     pass[65];
} settings_t;

/* Factory defaults. The default WLAN password is documented in the README. */
#define SETTINGS_DEFAULT_SSID "XboxRF-Setup"
#define SETTINGS_DEFAULT_PASS "xbox360rf"

/* Minimum gap between the two hold durations so they can be told apart */
#define SETTINGS_HOLD_GAP_MS 2000

void settings_defaults(settings_t *s);
/* Loads from NVS; falls back to defaults if nothing (valid) is stored. Needs nvs_flash_init(). */
void settings_load(settings_t *s);
esp_err_t settings_save(const settings_t *s);
esp_err_t settings_erase(void);
/* Returns NULL if valid, otherwise a short German error message */
const char *settings_validate(const settings_t *s);

#ifdef __cplusplus
}
#endif
