#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>
#include "esp_sleep.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"

#include "rfmodule.h"

#define TAG "RF"

/**   Credits goes to: https://wiki.tkkrlab.nl/tkkrlab.nl/wiki/XBOX_360_RF_Module.html
 *    Bits are sent MSB first. Entries marked "unverified" could not be checked
 *    against the source; the earlier hex column disagreed with them.
 */
static const RF_Command _rfcmds[RF_CMD_COUNT] = {
  [RF_INIT]          = {"INIT"         ,{0,0,1,0,0,0,0,1,0,0}},  // 0x084 Initializes the LEDs (needed before any other commands) and turns on the power LED
  [RF_UNINIT]        = {"UNINIT"       ,{0,0,1,0,0,0,0,0,0,0}},  // 0x080 Turns off the LED controller
  [RF_BOOT]          = {"BOOT"         ,{0,0,1,0,0,0,0,1,0,1}},  // 0x085 Same as INIT + Displays the XBOX 360 boot LED sequence (appears to only work once)
  [RF_SYNC]          = {"SYNC"         ,{0,0,0,0,0,0,0,1,0,0}},  // 0x004 Displays the XBOX 360 controller sync LED sequence
  [RF_PAD_OFF]       = {"PAD_OFF"      ,{0,0,0,0,0,0,1,0,0,1}},  // 0x009 Turns off all controllers
  [RF_ALL_GREEN_ON]  = {"ALL_GREEN_ON" ,{0,0,1,0,1,0,1,1,1,1}},  // 0x0AF Sets the four green LEDs on (unverified)
  [RF_ALL_GREEN_OFF] = {"ALL_GREEN_OFF",{0,0,1,0,1,0,0,0,0,0}},  // 0x0A0 Sets the four green LEDs off
  [RF_ALL_RED_ON]    = {"ALL_RED_ON"   ,{0,0,1,0,1,1,1,1,1,1}},  // 0x0BF Sets the four red LEDs on (unverified)
  [RF_ALL_RED_OFF]   = {"ALL_RED_OFF"  ,{0,0,1,0,1,1,0,0,0,0}},  // 0x0B0 Sets the four red LEDs off
  [RF_ALL_AMBER_ON]  = {"ALL_AMBER_ON" ,{0,0,1,1,1,0,0,0,0,1}},  // 0x0E1 Sets all leds to amber colour
  [RF_CLEAR_ALL_LED] = {"CLEAR_ALL_LED",{0,0,1,1,0,0,0,0,0,0}},  // 0x0C0 Clears any error display (blinking red leds or orange solid)
  [RF_ALL_SLOW_RED]  = {"ALL_SLOW_RED" ,{0,0,1,1,0,0,0,0,0,1}},  // 0x0C1 Blinks all four red LEDs slow
  [RF_D1_SLOW_RED]   = {"D1_SLOW_RED"  ,{0,0,1,1,0,0,0,0,1,0}},  // 0x0C2 Blinks top left red LED slow
  [RF_D2_SLOW_RED]   = {"D2_SLOW_RED"  ,{0,0,1,1,0,0,0,0,1,1}},  // 0x0C3 Blinks top right red LED slow
  [RF_D3_SLOW_RED]   = {"D3_SLOW_RED"  ,{0,0,1,1,0,0,0,1,0,0}},  // 0x0C4 Blinks bottom right red LED slow
  [RF_D4_SLOW_RED]   = {"D4_SLOW_RED"  ,{0,0,1,1,0,0,0,1,0,1}},  // 0x0C5 Blinks bottom left red LED slow
  [RF_ALL_FAST_RED]  = {"ALL_FAST_RED" ,{0,0,1,1,0,1,0,0,0,1}},  // 0x0D1 Blinks all four red LEDs fast (was a copy of D2_FAST_RED, fixed by analogy to ALL_SLOW_RED)
  [RF_D1_FAST_RED]   = {"D1_FAST_RED"  ,{0,0,1,1,0,1,0,0,1,0}},  // 0x0D2 Blinks top left red LED fast
  [RF_D2_FAST_RED]   = {"D2_FAST_RED"  ,{0,0,1,1,0,1,0,0,1,1}},  // 0x0D3 Blinks top right red LED fast
  [RF_D3_FAST_RED]   = {"D3_FAST_RED"  ,{0,0,1,1,0,1,0,1,0,0}},  // 0x0D4 Blinks bottom right red LED fast
  [RF_D4_FAST_RED]   = {"D4_FAST_RED"  ,{0,0,1,1,0,1,0,1,0,1}},  // 0x0D5 Blinks bottom left red LED fast
  [RF_POS_H]         = {"RF_POS_H"     ,{0,0,0,0,0,0,0,1,1,1}},  // 0x007 Configures the module horizontal (unverified)
  [RF_POS_V]         = {"RF_POS_V"     ,{0,0,0,0,0,0,0,1,1,0}},  // 0x006 Configures the module vertical (unverified)
};


static SemaphoreHandle_t lock;
static StaticSemaphore_t lock_buf;

void initPin(unsigned long long pin_select) {
    if (!lock) lock = xSemaphoreCreateMutexStatic(&lock_buf);   /* called from app_main before any other task sends */
    gpio_config_t io_conf = {
      .intr_type = GPIO_INTR_DISABLE,
      .mode = GPIO_MODE_INPUT,
      .pull_up_en = GPIO_PULLUP_ENABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .pin_bit_mask = pin_select,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
  }

  void enterDeepSleep(void) {
    ESP_LOGI(TAG, "Entering deep sleep");
    esp_deep_sleep_start();
  }

  /* Waits until the clock line differs from 'prev'. Returns the new level, or -1 on timeout.
   * Busy-polls every few microseconds so it does not depend on CONFIG_FREERTOS_HZ
   * (polling once per tick at 100 Hz misses clock edges of the RF module). */
  static int waitClockChange(int prev) {
    const int64_t deadline = esp_timer_get_time() + RF_CLK_TIMEOUT_US;
    while (esp_timer_get_time() < deadline) {
      int level = gpio_get_level(clock_pin);
      if (level != prev) {
        return level;
      }
      esp_rom_delay_us(RF_CLK_POLL_US);
    }
    return -1;
  }

  const char *rf_cmd_name(rf_cmd_t cmd) {
    return ((unsigned)cmd < RF_CMD_COUNT) ? _rfcmds[cmd].name : NULL;
  }

  rf_cmd_t rf_cmd_from_name(const char *name) {
    for (int i = 0; i < RF_CMD_COUNT; i++) {
      if (_rfcmds[i].name && strcmp(_rfcmds[i].name, name) == 0) return (rf_cmd_t)i;
    }
    return RF_CMD_COUNT;
  }

  esp_err_t sendData(rf_cmd_t cmd) {
    if ((unsigned)cmd >= RF_CMD_COUNT) {
      ESP_LOGE(TAG, "Invalid command index %d", (int)cmd);
      return ESP_ERR_INVALID_ARG;
    }

    /* The web server and the button loop may both send: one command at a time */
    xSemaphoreTake(lock, portMAX_DELAY);

    ESP_LOGI(TAG, "Sending %s", _rfcmds[cmd].name);

    /* Run at the highest priority while bit-banging so no task (e.g. Wi-Fi) delays a bit
     * past the clock edge. Interrupts stay enabled; they are only microseconds long. */
    UBaseType_t prio = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);

    gpio_set_direction(data_pin, GPIO_MODE_OUTPUT);
    gpio_set_level(data_pin, 0);
    int prev = 1;
    for (int i = 0; i < RF_CMD_BITS; i++) {
      /* Wait for clock to go low, then put the bit on the data line */
      prev = waitClockChange(prev);
      if (prev < 0) break;
      gpio_set_level(data_pin, _rfcmds[cmd].bin[i]);
      /* Wait for clock to go high (module reads the bit) */
      prev = waitClockChange(prev);
      if (prev < 0) break;
    }

    gpio_set_level(data_pin, 1);
    gpio_set_direction(data_pin, GPIO_MODE_INPUT);
    vTaskPrioritySet(NULL, prio);
    xSemaphoreGive(lock);

    if (prev < 0) {
      ESP_LOGE(TAG, "Timeout waiting for RF clock while sending %s", _rfcmds[cmd].name);
      ESP_LOGW(TAG, "Module not clocking - console in standby?");
      return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
  }
