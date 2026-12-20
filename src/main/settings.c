#include <string.h>
#include "nvs.h"
#include "esp_log.h"

#include "settings.h"

#define TAG "CFG"
#define NVS_NS "rfcfg"
#define NVS_KEY "settings"
#define SETTINGS_VERSION 1

typedef struct {
  uint8_t version;
  settings_t s;
} stored_t;

void settings_defaults(settings_t *s)
{
  memset(s, 0, sizeof(*s));
  s->hold_ms = 5000;
  s->maint_ms = 10000;
  s->timeout_min = 5;
  s->orient = ORIENT_H;
  s->led_r = 0xff; s->led_g = 0x20; s->led_b = 0x20;
  s->bright = 20;
  strcpy(s->ssid, SETTINGS_DEFAULT_SSID);
  strcpy(s->pass, SETTINGS_DEFAULT_PASS);
}

const char *settings_validate(const settings_t *s)
{
  if (s->hold_ms < 1000 || s->hold_ms > 8000) return "Haltezeit fuer Controller aus muss 1-8 s sein";
  if (s->maint_ms < 5000 || s->maint_ms > 20000) return "Haltezeit fuer Wartungsmodus muss 5-20 s sein";
  if (s->maint_ms < s->hold_ms + SETTINGS_HOLD_GAP_MS) return "Wartungsmodus muss mindestens 2 s laenger gehalten werden";
  if (s->timeout_min < 1 || s->timeout_min > 60) return "Zeit bis zum Schlafen muss 1-60 min sein";
  if (s->orient > ORIENT_V) return "Unbekannte Einbaulage";
  if (s->bright > 100) return "Helligkeit muss 0-100 % sein";
  size_t sl = strnlen(s->ssid, sizeof(s->ssid));
  if (sl == 0 || sl > 32) return "WLAN-Name muss 1-32 Zeichen haben";
  size_t pl = strnlen(s->pass, sizeof(s->pass));
  if (pl < 8 || pl > 63) return "WLAN-Passwort muss 8-63 Zeichen haben";
  return NULL;
}

void settings_load(settings_t *s)
{
  settings_defaults(s);
  nvs_handle_t h;
  if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
    return;   /* nothing stored yet */
  }
  stored_t st;
  size_t len = sizeof(st);
  esp_err_t err = nvs_get_blob(h, NVS_KEY, &st, &len);
  nvs_close(h);
  if (err != ESP_OK || len != sizeof(st) || st.version != SETTINGS_VERSION) {
    ESP_LOGW(TAG, "No valid settings stored, using defaults");
    return;
  }
  st.s.ssid[sizeof(st.s.ssid) - 1] = 0;
  st.s.pass[sizeof(st.s.pass) - 1] = 0;
  if (settings_validate(&st.s)) {
    ESP_LOGW(TAG, "Stored settings invalid, using defaults");
    return;
  }
  *s = st.s;
}

esp_err_t settings_save(const settings_t *s)
{
  if (settings_validate(s)) return ESP_ERR_INVALID_ARG;
  stored_t st = { .version = SETTINGS_VERSION, .s = *s };
  nvs_handle_t h;
  esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
  if (err != ESP_OK) return err;
  err = nvs_set_blob(h, NVS_KEY, &st, sizeof(st));
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  if (err == ESP_OK) ESP_LOGI(TAG, "Settings saved to NVS");
  else ESP_LOGE(TAG, "Saving settings failed: %s", esp_err_to_name(err));
  return err;
}

esp_err_t settings_erase(void)
{
  nvs_handle_t h;
  esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
  if (err != ESP_OK) return err;
  err = nvs_erase_all(h);
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  if (err == ESP_OK) ESP_LOGI(TAG, "Factory defaults restored");
  return err;
}
