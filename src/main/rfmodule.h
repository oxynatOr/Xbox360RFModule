#ifndef RFMODULE_H
#define RFMODULE_H


#ifdef __cplusplus
extern "C" {
#endif


#include "esp_system.h"
#include "driver/gpio.h"
#include "esp_err.h"

/* Max wait per clock edge before giving up and going to deep sleep */
#define RF_CLK_TIMEOUT_US 500000
/* Pause between two reads of the clock line */
#define RF_CLK_POLL_US 5

#define extLED GPIO_NUM_3
#define extLED_COUNT 2
#define btn_sw1_pin GPIO_NUM_4
#define extbtn_sw2 GPIO_NUM_5
#define intLED GPIO_NUM_8

#define data_pin GPIO_NUM_6
#define data_pin_SEL  (1ULL<<data_pin)
#define clock_pin GPIO_NUM_7
#define clock_pin_SEL  (1ULL<<clock_pin)

#define RF_CMD_BITS 10

/* Index into the command table in rfmodule.c, order must match */
typedef enum {
  RF_INIT = 0,
  RF_UNINIT,
  RF_BOOT,
  RF_SYNC,
  RF_PAD_OFF,
  RF_ALL_GREEN_ON,
  RF_ALL_GREEN_OFF,
  RF_ALL_RED_ON,
  RF_ALL_RED_OFF,
  RF_ALL_AMBER_ON,
  RF_CLEAR_ALL_LED,
  RF_ALL_SLOW_RED,
  RF_D1_SLOW_RED,
  RF_D2_SLOW_RED,
  RF_D3_SLOW_RED,
  RF_D4_SLOW_RED,
  RF_ALL_FAST_RED,
  RF_D1_FAST_RED,
  RF_D2_FAST_RED,
  RF_D3_FAST_RED,
  RF_D4_FAST_RED,
  RF_POS_H,
  RF_POS_V,
  RF_CMD_COUNT
} rf_cmd_t;

typedef struct RF_Command {
    const char *name;
    uint8_t bin[RF_CMD_BITS];
  } RF_Command;


  void initPin(unsigned long long pin_select);

  /* Sends one command. Returns ESP_ERR_TIMEOUT if the module does not clock
   * (console in standby or not connected). Thread-safe. */
  esp_err_t sendData(rf_cmd_t cmd);
  const char *rf_cmd_name(rf_cmd_t cmd);
  /* Returns RF_CMD_COUNT if the name is unknown */
  rf_cmd_t rf_cmd_from_name(const char *name);
  void enterDeepSleep(void);

#ifdef __cplusplus
}
#endif

#endif
