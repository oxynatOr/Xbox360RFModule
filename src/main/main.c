#include <stdio.h>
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

/* Go back to deep sleep if no button event arrives for this long after a GPIO wake-up */
#define WAKE_IDLE_TIMEOUT_MS 10000
/* How often the loops look at the buttons and update the LEDs */
#define LOOP_MS 40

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

static void go_sleep(void)
{
  leds_standby();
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
    if (xQueueReceive(button_events, &ev, pdMS_TO_TICKS(LOOP_MS))) {
      press_t p = press_feed(&st, &ev, NULL);
      if (p != PRESS_NONE) maint_touch();
      if (p == PRESS_SHORT) sendData(RF_SYNC);
      else if (p == PRESS_HOLD) sendData(RF_PAD_OFF);
      else if (p == PRESS_MAINT) { ESP_LOGI(TAG, "Leaving maintenance mode (button)"); break; }
      continue;
    }
    if (st.down) {
      leds_hold_feedback((uint32_t)((now - st.t_down_us) / 1000), now);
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

  ESP_ERROR_CHECK(ws28xx_init(extLED, WS2812B, extLED_COUNT, &ws2812_buffer));
}

/* After a GPIO wake-up: one button press decides what happens */
static void handle_wakeup(void)
{
  ESP_LOGI("WAKE-UP", "GPIO WakeUp");
  esp_ota_mark_app_valid_cancel_rollback();
  if (!button_events) go_sleep();

  press_state_t st = { 0 };
  button_event_t ev;
  int64_t idle_since = esp_timer_get_time();

  while (true) {
    int64_t now = esp_timer_get_time();
    if (!xQueueReceive(button_events, &ev, pdMS_TO_TICKS(LOOP_MS))) {
      if (st.down) {
        leds_hold_feedback((uint32_t)((now - st.t_down_us) / 1000), now);
      } else if (now - idle_since > (int64_t)WAKE_IDLE_TIMEOUT_MS * 1000) {
        /* Button was released before the button task saw it, or nothing happened */
        ESP_LOGI("WAKE-UP", "No button event, back to sleep");
        go_sleep();
      }
      continue;
    }

    uint32_t held = 0;
    switch (press_feed(&st, &ev, &held)) {
      case PRESS_SHORT:
        ESP_LOGI("-Event-", "send Sync");
        sendData(RF_SYNC);
        go_sleep();
        break;
      case PRESS_HOLD:
        ESP_LOGI("-Event-", "turn off Pads");
        sendData(RF_PAD_OFF);
        go_sleep();
        break;
      case PRESS_MAINT: {
        char wake[48];
        snprintf(wake, sizeof(wake), "Taster %s \xc2\xb7 %u s gehalten", pin_name(st.pin), (unsigned)(held / 1000));
        run_maintenance(wake);
        break;
      }
      default:
        break;
    }
  }
}

void app_main(void)
{
  setup_();

  switch (maint_boot_reason()) {
    case MAINT_BOOT_REBOOT:   run_maintenance("Neustart \xc3\xbc" "ber die Webseite"); break;
    case MAINT_BOOT_UPDATE:   run_maintenance("Neustart nach Firmware-Update"); break;
    case MAINT_BOOT_ROLLBACK: run_maintenance("Wechsel auf die vorherige Firmware"); break;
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
