/* Maintenance mode: Wi-Fi access point, web page and a small HTTP API.
 *
 *   GET  /                  the web page (web/index.html, embedded gzip-compressed)
 *   GET  /api/status        firmware, partitions, uptime, memory, idle time left
 *   POST /api/cmd           cmd=<name>      send one RF command
 *   GET  /api/settings      current settings
 *   POST /api/settings      form-encoded settings, validated and stored in NVS
 *   POST /api/factory       reset settings to defaults
 *   GET  /api/log?since=N   log lines newer than N
 *   POST /api/log/clear
 *   POST /api/ota           raw .bin in the body
 *   POST /api/rollback      boot the firmware in the other OTA partition
 *   POST /api/reboot | /api/sleep | /api/extend
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_idf_version.h"
#include "esp_random.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "maint.h"
#include "rfmodule.h"
#include "logbuf.h"

#define TAG "WEB"

#define AP_IP "192.168.4.1"
#define AP_CHANNEL 6
#define AP_MAX_CLIENTS 2
#define EXTEND_US (5LL * 60 * 1000000)
#define RESTART_DELAY_MS 800
#define BODY_MAX 512
#define OTA_BUF 4096
#define LOG_LINE_JSON_MAX 300   /* one escaped log line plus quotes and comma */

#define ESP_RETURN_ON_ERROR_LOCAL(x) do { esp_err_t e_ = (x); if (e_ != ESP_OK) return e_; } while (0)

#define BOOT_MAGIC 0x52464D54u   /* "RFMT" */
RTC_NOINIT_ATTR static uint32_t s_boot_magic;
RTC_NOINIT_ATTR static uint32_t s_boot_reason;

extern const char index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const char index_html_gz_end[] asm("_binary_index_html_gz_end");

static settings_t *s_cfg;
static char s_wake[64];
static int64_t s_deadline_us;   /* guarded by s_deadline_mux: 64-bit access is not atomic on the C3 */
static portMUX_TYPE s_deadline_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_sleep_req;
static volatile bool s_restarting;

/* ---------- idle timer ---------- */

void maint_touch(void)
{
  int64_t d = esp_timer_get_time() + (int64_t)s_cfg->timeout_min * 60 * 1000000;
  portENTER_CRITICAL(&s_deadline_mux);
  if (d > s_deadline_us) s_deadline_us = d;   /* never shortens an "extend" */
  portEXIT_CRITICAL(&s_deadline_mux);
}

static int64_t deadline_get(void)
{
  portENTER_CRITICAL(&s_deadline_mux);
  int64_t d = s_deadline_us;
  portEXIT_CRITICAL(&s_deadline_mux);
  return d;
}

bool maint_should_sleep(void)
{
  return !s_restarting && (s_sleep_req || esp_timer_get_time() >= deadline_get());
}

static int remaining_s(void)
{
  int64_t r = (deadline_get() - esp_timer_get_time()) / 1000000;
  return r > 0 ? (int)r : 0;
}

/* ---------- restart into maintenance mode ---------- */

maint_boot_t maint_boot_reason(void)
{
  maint_boot_t r = MAINT_BOOT_NONE;
  if (esp_reset_reason() == ESP_RST_SW && s_boot_magic == BOOT_MAGIC &&
      s_boot_reason >= MAINT_BOOT_REBOOT && s_boot_reason <= MAINT_BOOT_ROLLBACK) {
    r = (maint_boot_t)s_boot_reason;
  }
  s_boot_magic = 0;
  return r;
}

static void restart_cb(void *arg)
{
  esp_restart();
}

/* Restart shortly, so the HTTP response still gets out */
static void restart_later(maint_boot_t reason)
{
  s_boot_magic = BOOT_MAGIC;
  s_boot_reason = reason;
  s_restarting = true;
  static esp_timer_handle_t t;
  if (!t) {
    const esp_timer_create_args_t a = { .callback = restart_cb, .name = "restart" };
    if (esp_timer_create(&a, &t) != ESP_OK) esp_restart();
  }
  esp_timer_start_once(t, RESTART_DELAY_MS * 1000);
}

/* ---------- small helpers ---------- */

/* Appends src as a JSON string (with quotes) to dst */
static void json_str(char *dst, size_t cap, const char *src)
{
  size_t n = strlen(dst);
  if (n + 1 >= cap) return;
  dst[n++] = '"';
  for (const unsigned char *p = (const unsigned char *)src; *p && n + 7 < cap; p++) {
    if (*p == '"' || *p == '\\') { dst[n++] = '\\'; dst[n++] = *p; }
    else if (*p < 0x20) n += snprintf(dst + n, cap - n, "\\u%04x", *p);
    else dst[n++] = *p;
  }
  if (n + 1 < cap) dst[n++] = '"';
  dst[n] = 0;
}

static void url_decode(char *s)
{
  char *w = s;
  for (char *r = s; *r; r++) {
    if (*r == '+') *w++ = ' ';
    else if (*r == '%' && r[1] && r[2]) {
      char hex[3] = { r[1], r[2], 0 };
      *w++ = (char)strtol(hex, NULL, 16);
      r += 2;
    } else *w++ = *r;
  }
  *w = 0;
}

/* Each receive waits up to the socket timeout (5 s); give up after this many in a row */
#define RECV_TIMEOUTS_MAX 3

static bool form_get(const char *body, const char *key, char *out, size_t cap)
{
  if (httpd_query_key_value(body, key, out, cap) != ESP_OK) return false;
  url_decode(out);
  return true;
}

/* Reads a small form body into buf. Returns false on error (response already sent). */
static bool read_body(httpd_req_t *req, char *buf, size_t cap)
{
  if (req->content_len >= cap) {
    httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE, "Body too large");
    return false;
  }
  size_t got = 0;
  int timeouts = 0;
  while (got < req->content_len) {
    int r = httpd_req_recv(req, buf + got, req->content_len - got);
    if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < RECV_TIMEOUTS_MAX) continue;
    if (r <= 0) return false;
    timeouts = 0;
    got += r;
  }
  buf[got] = 0;
  return true;
}

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json)
{
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_sendstr(req, json);
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *msg)
{
  char json[160] = "{\"ok\":false,\"err\":";
  json_str(json, sizeof(json), msg);
  strlcat(json, "}", sizeof(json));
  return send_json(req, status, json);
}

/* ---------- confirmation at the module ----------
 * Updates, switching back, factory reset and Wi-Fi changes need a short press on the module's
 * button, so being in the Wi-Fi is not enough to take over the module. The page asks for it
 * (POST /api/confirm), the main loop reports the press (maint_confirm_press), and only the device
 * that asked gets a one-time token for that one action (GET /api/confirm, then header X-Confirm). */

#define CONFIRM_WAIT_US  (30LL * 1000000)   /* time to press the button */
#define CONFIRM_TOKEN_US (60LL * 1000000)   /* time to use the token */

typedef enum { CF_OTA, CF_ROLLBACK, CF_FACTORY, CF_WIFI, CF_ACTION_COUNT } cf_action_t;
static const char *const CF_ACTION_NAMES[CF_ACTION_COUNT] = { "ota", "rollback", "factory", "wifi" };
typedef enum { CF_NONE, CF_PENDING, CF_CONFIRMED } cf_state_t;

static struct {
  cf_state_t state;
  cf_action_t action;
  uint32_t ip;          /* device that asked */
  int64_t until;
  char token[33];
} s_cf;
static portMUX_TYPE s_cf_mux = portMUX_INITIALIZER_UNLOCKED;

/* Call with s_cf_mux held */
static void cf_expire_locked(int64_t now)
{
  if (s_cf.state != CF_NONE && now >= s_cf.until) s_cf.state = CF_NONE;
}

static uint32_t client_ip(httpd_req_t *req)
{
  struct sockaddr_storage a;
  socklen_t len = sizeof(a);
  if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &len) != 0 || a.ss_family != AF_INET) return 0;
  return ((struct sockaddr_in *)&a)->sin_addr.s_addr;
}

bool maint_confirm_pending(void)
{
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&s_cf_mux);
  cf_expire_locked(now);
  bool p = s_cf.state == CF_PENDING;
  portEXIT_CRITICAL(&s_cf_mux);
  return p;
}

bool maint_confirm_press(void)
{
  uint8_t rnd[16];
  esp_fill_random(rnd, sizeof(rnd));
  char token[33];
  for (int i = 0; i < 16; i++) snprintf(token + 2 * i, 3, "%02x", rnd[i]);

  int64_t now = esp_timer_get_time();
  bool ok = false;
  cf_action_t action = CF_OTA;
  portENTER_CRITICAL(&s_cf_mux);
  cf_expire_locked(now);
  if (s_cf.state == CF_PENDING) {
    memcpy(s_cf.token, token, sizeof(token));
    s_cf.state = CF_CONFIRMED;
    s_cf.until = now + CONFIRM_TOKEN_US;
    action = s_cf.action;
    ok = true;
  }
  portEXIT_CRITICAL(&s_cf_mux);
  if (ok) {
    ESP_LOGI(TAG, "Confirmed at the module: %s", CF_ACTION_NAMES[action]);
    maint_touch();
  }
  return ok;
}

/* Checks and uses up the token for 'action'. On failure the 403 response is already sent. */
static bool cf_take(httpd_req_t *req, cf_action_t action)
{
  char tok[40] = "";
  httpd_req_get_hdr_value_str(req, "X-Confirm", tok, sizeof(tok));
  uint32_t ip = client_ip(req);
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&s_cf_mux);
  cf_expire_locked(now);
  bool ok = s_cf.state == CF_CONFIRMED && s_cf.action == action && s_cf.ip == ip && strcmp(s_cf.token, tok) == 0;
  if (ok) s_cf.state = CF_NONE;
  portEXIT_CRITICAL(&s_cf_mux);
  if (!ok) {
    ESP_LOGW(TAG, "%s refused: not confirmed at the module", CF_ACTION_NAMES[action]);
    send_error(req, "403 Forbidden", "Confirm with the button on the module first");
  }
  return ok;
}

/* action=ota|rollback|factory|wifi starts waiting for the button; action=cancel stops it */
static esp_err_t h_confirm_post(httpd_req_t *req)
{
  char body[BODY_MAX], v[16];
  if (!read_body(req, body, sizeof(body))) return ESP_FAIL;
  if (!form_get(body, "action", v, sizeof(v))) return send_error(req, "400 Bad Request", "action missing");
  uint32_t ip = client_ip(req);
  int64_t now = esp_timer_get_time();

  if (strcmp(v, "cancel") == 0) {
    portENTER_CRITICAL(&s_cf_mux);
    if (s_cf.ip == ip) s_cf.state = CF_NONE;
    portEXIT_CRITICAL(&s_cf_mux);
    return send_json(req, "200 OK", "{\"ok\":true}");
  }
  int action = -1;
  for (int i = 0; i < CF_ACTION_COUNT; i++) if (strcmp(v, CF_ACTION_NAMES[i]) == 0) action = i;
  if (action < 0) return send_error(req, "400 Bad Request", "Unknown action");

  bool busy;
  portENTER_CRITICAL(&s_cf_mux);
  cf_expire_locked(now);
  busy = s_cf.state != CF_NONE && s_cf.ip != ip;
  if (!busy) {
    s_cf.state = CF_PENDING;
    s_cf.action = (cf_action_t)action;
    s_cf.ip = ip;
    s_cf.until = now + CONFIRM_WAIT_US;
    s_cf.token[0] = 0;
  }
  portEXIT_CRITICAL(&s_cf_mux);
  if (busy) return send_error(req, "409 Conflict", "Another device is waiting for a confirmation");
  ESP_LOGI(TAG, "Waiting for the button: %s", v);
  maint_touch();
  char j[48];
  snprintf(j, sizeof(j), "{\"ok\":true,\"wait\":%d}", (int)(CONFIRM_WAIT_US / 1000000));
  return send_json(req, "200 OK", j);
}

/* state: none | pending | confirmed (with token, only for the device that asked) | busy (another device) */
static esp_err_t h_confirm_get(httpd_req_t *req)
{
  uint32_t ip = client_ip(req);
  int64_t now = esp_timer_get_time();
  char token[33] = "";
  const char *state = "none", *action = "";
  int left = 0;
  portENTER_CRITICAL(&s_cf_mux);
  cf_expire_locked(now);
  if (s_cf.state != CF_NONE) {
    if (s_cf.ip != ip) state = "busy";
    else {
      state = s_cf.state == CF_PENDING ? "pending" : "confirmed";
      action = CF_ACTION_NAMES[s_cf.action];
      left = (int)((s_cf.until - now) / 1000000);
      if (s_cf.state == CF_CONFIRMED) memcpy(token, s_cf.token, sizeof(token));
    }
  }
  portEXIT_CRITICAL(&s_cf_mux);
  char j[128];
  snprintf(j, sizeof(j), "{\"ok\":true,\"state\":\"%s\",\"action\":\"%s\",\"left\":%d,\"token\":\"%s\"}", state, action, left, token);
  return send_json(req, "200 OK", j);
}

/* ---------- handlers ---------- */

static esp_err_t h_index(httpd_req_t *req)
{
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
  return httpd_resp_send(req, index_html_gz_start, index_html_gz_end - index_html_gz_start);
}

static esp_err_t h_status(httpd_req_t *req)
{
  const esp_app_desc_t *app = esp_app_get_description();
  const esp_partition_t *run = esp_ota_get_running_partition();
  const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
  esp_app_desc_t prev;
  bool has_prev = next && esp_ota_get_partition_description(next, &prev) == ESP_OK;

  esp_chip_info_t chip;
  esp_chip_info(&chip);
  wifi_sta_list_t sta = { 0 };
  esp_wifi_ap_get_sta_list(&sta);

  char *j = malloc(1024);
  if (!j) return httpd_resp_send_500(req);
  j[0] = 0;
  strlcat(j, "{\"fw\":", 1024);        json_str(j, 1024, app->version);
  strlcat(j, ",\"project\":", 1024);   json_str(j, 1024, app->project_name);
  strlcat(j, ",\"date\":", 1024);      json_str(j, 1024, app->date);
  strlcat(j, ",\"time\":", 1024);      json_str(j, 1024, app->time);
  strlcat(j, ",\"idf\":", 1024);       json_str(j, 1024, esp_get_idf_version());
  strlcat(j, ",\"part\":", 1024);      json_str(j, 1024, run ? run->label : "?");
  strlcat(j, ",\"next\":", 1024);      json_str(j, 1024, next ? next->label : "");
  strlcat(j, ",\"prev\":", 1024);
  if (has_prev) json_str(j, 1024, prev.version); else strlcat(j, "null", 1024);
  strlcat(j, ",\"wake\":", 1024);      json_str(j, 1024, s_wake);
  strlcat(j, ",\"ssid\":", 1024);      json_str(j, 1024, s_cfg->ssid);
  size_t n = strlen(j);
  snprintf(j + n, 1024 - n,
           ",\"nextSize\":%" PRIu32 ",\"chip\":\"ESP32-C3 rev %d.%d\",\"ip\":\"" AP_IP "\",\"clients\":%d"
           ",\"uptime\":%" PRId64 ",\"heapFree\":%u,\"heapTotal\":%u,\"remaining\":%d,\"timeout\":%u,\"defpass\":%s}",
           next ? next->size : 0, chip.revision / 100, chip.revision % 100, sta.num,
           esp_timer_get_time() / 1000000,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_total_size(MALLOC_CAP_8BIT),
           remaining_s(), s_cfg->timeout_min, strcmp(s_cfg->pass, SETTINGS_DEFAULT_PASS) == 0 ? "true" : "false");
  esp_err_t r = send_json(req, "200 OK", j);
  free(j);
  return r;
}

static esp_err_t h_cmd(httpd_req_t *req)
{
  char body[BODY_MAX], name[24];
  if (!read_body(req, body, sizeof(body))) return ESP_FAIL;
  if (!form_get(body, "cmd", name, sizeof(name))) return send_error(req, "400 Bad Request", "cmd missing");
  rf_cmd_t cmd = rf_cmd_from_name(name);
  if (cmd == RF_CMD_COUNT) return send_error(req, "400 Bad Request", "Unknown command");
  maint_touch();
  esp_err_t err = sendData(cmd);
  if (err == ESP_ERR_TIMEOUT) return send_json(req, "200 OK", "{\"ok\":false,\"err\":\"timeout\"}");
  if (err != ESP_OK) return send_error(req, "500 Internal Server Error", esp_err_to_name(err));
  return send_json(req, "200 OK", "{\"ok\":true}");
}

/* Values are sent as strings exactly as the form fields hold them, so the page can compare them */
static esp_err_t send_settings(httpd_req_t *req)
{
  const settings_t *c = s_cfg;
  char hold[8], j[384];
  if (c->hold_ms % 1000) snprintf(hold, sizeof(hold), "%u.%u", c->hold_ms / 1000, (c->hold_ms % 1000) / 100);
  else snprintf(hold, sizeof(hold), "%u", c->hold_ms / 1000);
  snprintf(j, sizeof(j),
           "{\"ok\":true,\"hold\":\"%s\",\"maint\":\"%u\",\"timeout\":\"%u\",\"orient\":\"%s\","
           "\"color\":\"#%02x%02x%02x\",\"bright\":\"%u\",\"ssid\":",
           hold, c->maint_ms / 1000, c->timeout_min, c->orient == ORIENT_V ? "V" : "H",
           c->led_r, c->led_g, c->led_b, c->bright);
  json_str(j, sizeof(j), c->ssid);
  strlcat(j, ",\"pass\":", sizeof(j));
  json_str(j, sizeof(j), c->pass);
  strlcat(j, "}", sizeof(j));
  return send_json(req, "200 OK", j);
}

static esp_err_t h_settings_get(httpd_req_t *req)
{
  return send_settings(req);
}

/* Seconds as text ("5" or "5.5") to ms; anything outside 0..60 s becomes 60001 ms, which validation rejects */
static uint16_t parse_ms(const char *v)
{
  char *end;
  float f = strtof(v, &end);
  if (end == v || !(f >= 0.0f && f <= 60.0f)) return 60001;
  return (uint16_t)(f * 1000.0f + 0.5f);
}

/* Non-negative integer; anything above max (or not a number) becomes max */
static long parse_clamped(const char *v, long max)
{
  char *end;
  long n = strtol(v, &end, 10);
  if (end == v || n < 0 || n > max) return max;
  return n;
}

static esp_err_t h_settings_post(httpd_req_t *req)
{
  char body[BODY_MAX], v[200];   /* values arrive URL-encoded: up to 3 bytes per character */
  if (!read_body(req, body, sizeof(body))) return ESP_FAIL;
  settings_t n = *s_cfg;
  if (form_get(body, "hold", v, sizeof(v))) n.hold_ms = parse_ms(v);
  if (form_get(body, "maint", v, sizeof(v))) n.maint_ms = parse_ms(v);
  if (form_get(body, "timeout", v, sizeof(v))) n.timeout_min = (uint8_t)parse_clamped(v, UINT8_MAX);
  if (form_get(body, "orient", v, sizeof(v))) n.orient = (v[0] == 'V') ? ORIENT_V : ORIENT_H;
  if (form_get(body, "bright", v, sizeof(v))) n.bright = (uint8_t)parse_clamped(v, UINT8_MAX);
  if (form_get(body, "color", v, sizeof(v))) {
    if (v[0] != '#' || strlen(v) != 7 || strspn(v + 1, "0123456789abcdefABCDEF") != 6)
      return send_error(req, "400 Bad Request", "Colour must be #rrggbb");
    unsigned long rgb = strtoul(v + 1, NULL, 16);
    n.led_r = rgb >> 16; n.led_g = (rgb >> 8) & 0xff; n.led_b = rgb & 0xff;
  }
  if (form_get(body, "ssid", v, sizeof(v))) {
    if (strlen(v) >= sizeof(n.ssid)) return send_error(req, "400 Bad Request", "Wi-Fi name must be 1-32 characters");
    strlcpy(n.ssid, v, sizeof(n.ssid));
  }
  if (form_get(body, "pass", v, sizeof(v))) {
    if (strlen(v) >= sizeof(n.pass)) return send_error(req, "400 Bad Request", "Wi-Fi password must be 8-63 characters");
    strlcpy(n.pass, v, sizeof(n.pass));
  }

  const char *bad = settings_validate(&n);
  if (bad) return send_error(req, "400 Bad Request", bad);
  bool wifi_changed = strcmp(n.ssid, s_cfg->ssid) != 0 || strcmp(n.pass, s_cfg->pass) != 0;
  if (wifi_changed && !cf_take(req, CF_WIFI)) return ESP_OK;
  esp_err_t err = settings_save(&n);
  if (err != ESP_OK) return send_error(req, "500 Internal Server Error", esp_err_to_name(err));
  *s_cfg = n;
  maint_touch();
  return send_settings(req);
}

static esp_err_t h_factory(httpd_req_t *req)
{
  if (!cf_take(req, CF_FACTORY)) return ESP_OK;
  esp_err_t err = settings_erase();
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return send_error(req, "500 Internal Server Error", esp_err_to_name(err));
  settings_defaults(s_cfg);
  maint_touch();
  return send_settings(req);
}

typedef struct {
  httpd_req_t *req;
  bool first;
  char buf[LOG_LINE_JSON_MAX];
} log_ctx_t;

static void log_line(uint32_t seq, const char *line, void *arg)
{
  log_ctx_t *c = arg;
  strcpy(c->buf, c->first ? "" : ",");
  c->first = false;
  json_str(c->buf, sizeof(c->buf), line);
  httpd_resp_send_chunk(c->req, c->buf, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_log(httpd_req_t *req)
{
  uint32_t since = 0;
  char q[32], v[12];
  if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
      httpd_query_key_value(q, "since", v, sizeof(v)) == ESP_OK) {
    since = strtoul(v, NULL, 10);
  }
  log_ctx_t *c = malloc(sizeof(*c));
  if (!c) return httpd_resp_send_500(req);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_send_chunk(req, "{\"lines\":[", HTTPD_RESP_USE_STRLEN);
  c->req = req;
  c->first = true;
  uint32_t seq = logbuf_read(since, log_line, c);
  snprintf(c->buf, sizeof(c->buf), "],\"seq\":%" PRIu32 "}", seq);
  httpd_resp_send_chunk(req, c->buf, HTTPD_RESP_USE_STRLEN);
  free(c);
  return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_log_clear(httpd_req_t *req)
{
  logbuf_clear();
  return send_json(req, "200 OK", "{\"ok\":true}");
}

/* Receives exactly 'len' bytes unless the client stops sending */
static int recv_full(httpd_req_t *req, char *buf, size_t len)
{
  size_t got = 0;
  int timeouts = 0;
  while (got < len) {
    int r = httpd_req_recv(req, buf + got, len - got);
    if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < RECV_TIMEOUTS_MAX) continue;
    if (r <= 0) return -1;
    timeouts = 0;
    got += r;
  }
  return (int)got;
}

static esp_err_t h_ota(httpd_req_t *req)
{
  const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
  if (!part) return send_error(req, "500 Internal Server Error", "No OTA partition");
  if (!cf_take(req, CF_OTA)) return ESP_OK;
  size_t total = req->content_len;
  if (total < sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)) {
    return send_error(req, "400 Bad Request", "File too small");
  }
  if (total > part->size) return send_error(req, "413 Content Too Large", "File does not fit the partition");

  char *buf = malloc(OTA_BUF);
  if (!buf) return send_error(req, "500 Internal Server Error", "Out of memory");

  /* Look at the image header first: must be an image of this project */
  const size_t head = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
  if (recv_full(req, buf, head) < 0) { free(buf); return ESP_FAIL; }
  const esp_app_desc_t *desc = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
  const esp_app_desc_t *own = esp_app_get_description();
  if ((uint8_t)buf[0] != ESP_IMAGE_HEADER_MAGIC || desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
    free(buf);
    return send_error(req, "400 Bad Request", "Not an ESP-IDF firmware");
  }
  if (strncmp(desc->project_name, own->project_name, sizeof(desc->project_name)) != 0) {
    free(buf);
    return send_error(req, "400 Bad Request", "Firmware for a different project");
  }
  char ver[sizeof(desc->version) + 1];
  strlcpy(ver, desc->version, sizeof(ver));

  ESP_LOGI(TAG, "OTA: writing %u bytes (version %s) to %s", (unsigned)total, ver, part->label);
  esp_ota_handle_t ota;
  esp_err_t err = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
  if (err != ESP_OK) { free(buf); return send_error(req, "500 Internal Server Error", esp_err_to_name(err)); }

  size_t done = 0;
  int last_pct = 0, timeouts = 0;
  err = esp_ota_write(ota, buf, head);
  done = head;
  while (err == ESP_OK && done < total) {
    size_t want = total - done < OTA_BUF ? total - done : OTA_BUF;
    int r = httpd_req_recv(req, buf, want);
    if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < RECV_TIMEOUTS_MAX) continue;
    if (r <= 0) { err = ESP_FAIL; break; }
    timeouts = 0;
    err = esp_ota_write(ota, buf, r);
    done += r;
    maint_touch();
    int pct = (int)(done * 100 / total);
    if (pct >= last_pct + 25) { last_pct = pct - pct % 25; ESP_LOGI(TAG, "OTA: %d %%", last_pct); }
  }
  free(buf);

  if (err != ESP_OK) {
    esp_ota_abort(ota);
    ESP_LOGW(TAG, "OTA aborted after %u bytes", (unsigned)done);
    return send_error(req, "400 Bad Request", "Upload aborted");
  }
  err = esp_ota_end(ota);   /* verifies the image (checksum, chip) */
  if (err == ESP_OK) err = esp_ota_set_boot_partition(part);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
    return send_error(req, "400 Bad Request", err == ESP_ERR_OTA_VALIDATE_FAILED ? "Firmware is damaged" : esp_err_to_name(err));
  }
  ESP_LOGI(TAG, "OTA: image valid, rebooting into %s", part->label);
  char j[80] = "{\"ok\":true,\"ver\":";
  json_str(j, sizeof(j), ver);
  strlcat(j, "}", sizeof(j));
  send_json(req, "200 OK", j);
  restart_later(MAINT_BOOT_UPDATE);
  return ESP_OK;
}

static esp_err_t h_rollback(httpd_req_t *req)
{
  const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
  esp_app_desc_t d;
  if (!other || esp_ota_get_partition_description(other, &d) != ESP_OK) {
    return send_error(req, "409 Conflict", "No previous version");
  }
  if (!cf_take(req, CF_ROLLBACK)) return ESP_OK;
  esp_err_t err = esp_ota_set_boot_partition(other);
  if (err != ESP_OK) return send_error(req, "500 Internal Server Error", esp_err_to_name(err));
  ESP_LOGI(TAG, "Rollback to %s in %s", d.version, other->label);
  send_json(req, "200 OK", "{\"ok\":true}");
  restart_later(MAINT_BOOT_ROLLBACK);
  return ESP_OK;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
  ESP_LOGI(TAG, "Restart requested");
  send_json(req, "200 OK", "{\"ok\":true}");
  restart_later(MAINT_BOOT_REBOOT);
  return ESP_OK;
}

static esp_err_t h_sleep(httpd_req_t *req)
{
  ESP_LOGI(TAG, "Sleep requested");
  s_sleep_req = true;
  return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t h_extend(httpd_req_t *req)
{
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&s_deadline_mux);
  s_deadline_us = (s_deadline_us > now ? s_deadline_us : now) + EXTEND_US;
  portEXIT_CRITICAL(&s_deadline_mux);
  char j[48];
  snprintf(j, sizeof(j), "{\"ok\":true,\"remaining\":%d}", remaining_s());
  return send_json(req, "200 OK", j);
}

/* ---------- Wi-Fi ---------- */

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  if (id == WIFI_EVENT_AP_STACONNECTED) {
    ESP_LOGI("WIFI", "Client connected");
    maint_touch();
  } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
    ESP_LOGI("WIFI", "Client disconnected");
  }
}

static esp_err_t wifi_start_ap(const settings_t *c)
{
  ESP_RETURN_ON_ERROR_LOCAL(esp_netif_init());
  ESP_RETURN_ON_ERROR_LOCAL(esp_event_loop_create_default());
  if (!esp_netif_create_default_wifi_ap()) return ESP_FAIL;
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_RETURN_ON_ERROR_LOCAL(esp_wifi_init(&init));
  ESP_RETURN_ON_ERROR_LOCAL(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_RETURN_ON_ERROR_LOCAL(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));

  wifi_config_t ap = { 0 };
  strlcpy((char *)ap.ap.ssid, c->ssid, sizeof(ap.ap.ssid));
  ap.ap.ssid_len = strlen(c->ssid);
  strlcpy((char *)ap.ap.password, c->pass, sizeof(ap.ap.password));
  ap.ap.channel = AP_CHANNEL;
  ap.ap.max_connection = AP_MAX_CLIENTS;
  ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
  ap.ap.pmf_cfg.required = false;

  ESP_RETURN_ON_ERROR_LOCAL(esp_wifi_set_mode(WIFI_MODE_AP));
  ESP_RETURN_ON_ERROR_LOCAL(esp_wifi_set_config(WIFI_IF_AP, &ap));
  ESP_RETURN_ON_ERROR_LOCAL(esp_wifi_start());
  ESP_LOGI("WIFI", "AP \"%s\" started, " AP_IP, c->ssid);
  return ESP_OK;
}

/* ---------- start ---------- */

esp_err_t maint_start(settings_t *cfg, const char *wake)
{
  s_cfg = cfg;
  strlcpy(s_wake, wake ? wake : "", sizeof(s_wake));
  portENTER_CRITICAL(&s_deadline_mux);
  s_deadline_us = 0;
  portEXIT_CRITICAL(&s_deadline_mux);
  maint_touch();

  const esp_app_desc_t *app = esp_app_get_description();
  const esp_partition_t *run = esp_ota_get_running_partition();
  ESP_LOGI("BOOT", "Maintenance mode: %s", s_wake);
  ESP_LOGI("BOOT", "Firmware %s, partition %s", app->version, run ? run->label : "?");

  esp_err_t err = wifi_start_ap(cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(err));
    return err;
  }

  httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
  hc.max_uri_handlers = 18;
  hc.stack_size = 8192;
  hc.lru_purge_enable = true;
  httpd_handle_t srv;
  err = httpd_start(&srv, &hc);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
    return err;
  }

  static const httpd_uri_t uris[] = {
    { .uri = "/",              .method = HTTP_GET,  .handler = h_index },
    { .uri = "/index.html",    .method = HTTP_GET,  .handler = h_index },
    { .uri = "/api/status",    .method = HTTP_GET,  .handler = h_status },
    { .uri = "/api/cmd",       .method = HTTP_POST, .handler = h_cmd },
    { .uri = "/api/settings",  .method = HTTP_GET,  .handler = h_settings_get },
    { .uri = "/api/settings",  .method = HTTP_POST, .handler = h_settings_post },
    { .uri = "/api/factory",   .method = HTTP_POST, .handler = h_factory },
    { .uri = "/api/log",       .method = HTTP_GET,  .handler = h_log },
    { .uri = "/api/log/clear", .method = HTTP_POST, .handler = h_log_clear },
    { .uri = "/api/ota",       .method = HTTP_POST, .handler = h_ota },
    { .uri = "/api/rollback",  .method = HTTP_POST, .handler = h_rollback },
    { .uri = "/api/reboot",    .method = HTTP_POST, .handler = h_reboot },
    { .uri = "/api/sleep",     .method = HTTP_POST, .handler = h_sleep },
    { .uri = "/api/extend",    .method = HTTP_POST, .handler = h_extend },
    { .uri = "/api/confirm",   .method = HTTP_GET,  .handler = h_confirm_get },
    { .uri = "/api/confirm",   .method = HTTP_POST, .handler = h_confirm_post },
  };
  for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
    httpd_register_uri_handler(srv, &uris[i]);
  }
  ESP_LOGI("HTTP", "Server listening on :%d", hc.server_port);
  return ESP_OK;
}
