#include <stdio.h>
#include <inttypes.h>
#include "esp_system.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "nvs_flash.h"

#include "esp_log.h"
#include "esp_err.h"

#include "rfmodule.h"
#include "button.h"
#include "settings.h"
#include "logbuf.h"
#include "maint.h"

#include "esp_ws28xx.h"

#define TAG "MAIN"

/* How often the maintenance loop looks at the buttons and updates the LEDs */
#define LOOP_MS 40
/* After a wake-up: poll interval, and how long the pin must stay high to count as released */
#define POLL_MS 10
#define RELEASE_MS 100

static QueueHandle_t button_events;
static bool woke_by_gpio;
static CRGB *ws2812_buffer;
static settings_t cfg;

/* ---------- LEDs ---------- */

static void set_leds(uint8_t r, uint8_t g, uint8_t b)
{
  for (int i = 0; i < extLED_COUNT; i++) {
    ws2812_buffer[i] = (CRGB){ .r = r, .g = g, .b = b };
  }
  ws28xx_update();
}

static uint8_t scale(uint8_t v, unsigned pct)
{
  return (uint8_t)((v * pct + 50) / 100);
}

/* Standby colour from the settings; the WS2812 keep it while the ESP sleeps */
static void leds_standby(void)
{
  set_leds(scale(cfg.led_r, cfg.bright), scale(cfg.led_g, cfg.bright), scale(cfg.led_b, cfg.bright));
}

/* While a button is held: show what releasing it will do */
static void leds_hold_feedback(uint32_t held_ms, int64_t now_us)
{
  if (held_ms >= cfg.maint_ms) {
    bool on = (now_us / 250000) % 2;            /* blue, blinking: maintenance mode */
    set_leds(0, 0, on ? 120 : 0);
  } else if (held_ms >= cfg.hold_ms) {
    set_leds(120, 50, 0);                       /* orange: controllers off */
  } else {
    set_leds(0, 0, 0);                          /* off: sync */
  }
}

/* The LED data line would float during deep sleep, and noise on it could latch a stray colour:
 * take it from the SPI driver, drive it low (WS2812 idle/reset level) and hold it there.
 * On the C3 a digital pad keeps its level in deep sleep only with gpio_deep_sleep_hold_en(). */
static void led_line_hold_low(void)
{
  const gpio_config_t out = { .pin_bit_mask = PIN_BIT(extLED), .mode = GPIO_MODE_OUTPUT };
  gpio_config(&out);
  gpio_set_level(extLED, 0);
  gpio_hold_en(extLED);
  gpio_deep_sleep_hold_en();
}

/* After waking up: keep the line low while releasing the hold, then the LED driver takes over */
static void led_line_release(void)
{
  const gpio_config_t out = { .pin_bit_mask = PIN_BIT(extLED), .mode = GPIO_MODE_OUTPUT };
  gpio_config(&out);
  gpio_set_level(extLED, 0);
  gpio_hold_dis(extLED);
}

static void go_sleep(void)
{
  leds_standby();
  led_line_hold_low();
  enterDeepSleep();
}

/* ---------- buttons ---------- */

typedef enum { PRESS_NONE, PRESS_SHORT, PRESS_HOLD, PRESS_MAINT } press_t;

typedef struct {
  bool down;
  uint8_t pin;
  int64_t t_down_us;
} press_state_t;

/* Feeds one button event; returns what a completed press means */
static press_t press_feed(press_state_t *st, const button_event_t *ev, uint32_t *held_ms)
{
  if (ev->pin != btn_sw1_pin && ev->pin != extbtn_sw2) return PRESS_NONE;
  int64_t now = esp_timer_get_time();
  if (ev->event == BUTTON_DOWN) {
    st->down = true;
    st->pin = ev->pin;
    st->t_down_us = now;
  } else if (ev->event == BUTTON_UP && st->down) {
    st->down = false;
    uint32_t ms = (uint32_t)((now - st->t_down_us) / 1000);
    if (held_ms) *held_ms = ms;
    if (ms >= cfg.maint_ms) return PRESS_MAINT;
    if (ms >= cfg.hold_ms) return PRESS_HOLD;
    return PRESS_SHORT;
  }
  return PRESS_NONE;
}

static const char *pin_name(uint8_t pin)
{
  return pin == btn_sw1_pin ? "SW1" : "SW2";
}

/* ---------- maintenance mode ---------- */

static void run_maintenance(const char *wake)
{
  if (maint_start(&cfg, wake) != ESP_OK) {
    /* A fresh update that cannot start the web server is rolled back by the bootloader */
    ESP_LOGE(TAG, "Maintenance mode failed to start");
    esp_restart();
  }
  esp_ota_mark_app_valid_cancel_rollback();

  press_state_t st = { 0 };
  button_event_t ev;
  while (!maint_should_sleep()) {
    int64_t now = esp_timer_get_time();
    if (!button_events) {
      vTaskDelay(pdMS_TO_TICKS(LOOP_MS));   /* no button task: the web page still works */
    } else if (xQueueReceive(button_events, &ev, pdMS_TO_TICKS(LOOP_MS))) {
      press_t p = press_feed(&st, &ev, NULL);
      if (p != PRESS_NONE) maint_touch();
      if (p == PRESS_SHORT) { if (!maint_confirm_press()) sendData(RF_SYNC); }
      else if (p == PRESS_HOLD) sendData(RF_PAD_OFF);
      else if (p == PRESS_MAINT) { ESP_LOGI(TAG, "Leaving maintenance mode (button)"); break; }
      continue;
    }
    if (st.down) {
      leds_hold_feedback((uint32_t)((now - st.t_down_us) / 1000), now);
    } else if (maint_confirm_pending()) {
      /* White, blinking fast: the web page asks for a press to confirm */
      bool on = (now / 150000) % 2;
      set_leds(on ? 90 : 0, on ? 90 : 0, on ? 90 : 0);
    } else {
      /* Slow blue breathing: maintenance mode is on */
      unsigned phase = (unsigned)((now / 1000) % 2000);
      unsigned level = phase < 1000 ? phase : 2000 - phase;   /* 0..1000 */
      set_leds(0, 0, (uint8_t)(8 + level * 72 / 1000));
    }
  }
  ESP_LOGI(TAG, "Maintenance mode over, going to sleep");
  vTaskDelay(pdMS_TO_TICKS(300));   /* let the last HTTP response go out */
  go_sleep();
}

/* ---------- setup ---------- */

static void setup_(void)
{
  logbuf_init();
  esp_log_level_set("*", ESP_LOG_INFO);

  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
  settings_load(&cfg);

  ESP_LOGI("INIT", "Set GPIOs");
  ESP_ERROR_CHECK(gpio_pullup_en(btn_sw1_pin));
  ESP_ERROR_CHECK(gpio_pulldown_dis(btn_sw1_pin));
  ESP_ERROR_CHECK(gpio_pullup_en(extbtn_sw2));
  ESP_ERROR_CHECK(gpio_pulldown_dis(extbtn_sw2));
  ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(
      PIN_BIT(btn_sw1_pin) | PIN_BIT(extbtn_sw2), ESP_GPIO_WAKEUP_GPIO_LOW));
  ESP_ERROR_CHECK(gpio_set_direction(intLED, GPIO_MODE_OUTPUT));

  initPin(clock_pin_SEL);
  initPin(data_pin_SEL);

  button_events = button_init(PIN_BIT(btn_sw1_pin) | PIN_BIT(extbtn_sw2));
  if (!button_events) {
    ESP_LOGE(TAG, "Buttons not available");
  }
  woke_by_gpio = (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_GPIO)) != 0;

  led_line_release();
  ESP_ERROR_CHECK(ws28xx_init(extLED, WS2812B, extLED_COUNT, &ws2812_buffer));
}

/* Which button woke the chip; falls back to the one that is still pressed */
static gpio_num_t wakeup_pin(void)
{
  uint64_t mask = esp_sleep_get_gpio_wakeup_status();
  for (uint32_t bit = 0; bit < 64; bit++) {
    if (!(mask & (1ULL << bit))) continue;
    gpio_num_t g = esp_sleep_wakeup_io_bit2num(bit);
    if (g == btn_sw1_pin || g == extbtn_sw2) return g;
  }
  return gpio_get_level(extbtn_sw2) == 0 ? extbtn_sw2 : btn_sw1_pin;
}

/* After a GPIO wake-up: one button press decides what happens.
 * The press began before this code runs (booting from deep sleep takes a few hundred ms), so a
 * quick tap may already be over and the debounced DOWN event would never come. The woken pin is
 * therefore polled directly, and the hold time counts from the wake-up. */
static void handle_wakeup(void)
{
  ESP_LOGI("WAKE-UP", "GPIO WakeUp");
  esp_ota_mark_app_valid_cancel_rollback();

  const gpio_num_t pin = wakeup_pin();
  int64_t released_us = -1, high_since = -1;
  while (released_us < 0) {
    int64_t now = esp_timer_get_time();     /* counts from start-up, i.e. roughly from the press */
    if (gpio_get_level(pin)) {
      if (high_since < 0) high_since = now;
      if (now - high_since >= (int64_t)RELEASE_MS * 1000) released_us = high_since;
    } else {
      high_since = -1;
      leds_hold_feedback((uint32_t)(now / 1000), now);
    }
    if (released_us < 0) vTaskDelay(pdMS_TO_TICKS(POLL_MS));
  }
  /* The button task saw (part of) the same press; drop its events so they are not counted again */
  if (button_events) xQueueReset(button_events);

  uint32_t held = (uint32_t)(released_us / 1000);
  if (held >= cfg.maint_ms) {
    char wake[48];
    snprintf(wake, sizeof(wake), "Button %s \xc2\xb7 held %u s", pin_name(pin), (unsigned)(held / 1000));
    run_maintenance(wake);
  } else if (held >= cfg.hold_ms) {
    ESP_LOGI("-Event-", "turn off Pads (%" PRIu32 " ms)", held);
    sendData(RF_PAD_OFF);
  } else {
    ESP_LOGI("-Event-", "send Sync (%" PRIu32 " ms)", held);
    sendData(RF_SYNC);
  }
  go_sleep();
}

void app_main(void)
{
  setup_();

  switch (maint_boot_reason()) {
    case MAINT_BOOT_REBOOT:   run_maintenance("Restart from the web page"); break;
    case MAINT_BOOT_UPDATE:   run_maintenance("Restart after firmware update"); break;
    case MAINT_BOOT_ROLLBACK: run_maintenance("Switched to the previous firmware"); break;
    default: break;
  }

  if (woke_by_gpio) {
    handle_wakeup();
  }

  /* Cold boot / reset: initialize the RF module and play the boot animation */
  esp_ota_mark_app_valid_cancel_rollback();
  ESP_LOGI("BOOT", "init RF Module");
  sendData(RF_INIT);
  vTaskDelay(pdMS_TO_TICKS(1000));
  ESP_LOGI("BOOT", "send Init Animation");
  sendData(RF_BOOT);
  if (cfg.orient == ORIENT_V) {
    /* Horizontal is the module's default; only a standing console needs the command (code unverified) */
    sendData(RF_POS_V);
  }

  go_sleep();
}
