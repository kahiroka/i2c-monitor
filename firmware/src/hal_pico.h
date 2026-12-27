// RP2350 / RP2040 HAL: PIO driver, pin modes, timestamps. Fast-path accessors are
// inline for the core 0 loop.
#pragma once

#include "board_config.h"
#include "hal.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"

#define MON_PIO pio0
#define TGT_PIO pio1

extern uint hal_mon_sm;
extern uint hal_tgt_sm;

void hal_init(void);  // call on core 0 (configures core 0's SysTick)

// Error bits from PIO FIFO debug flags (ERR_PIO_OVERFLOW), cleared on read.
uint16_t hal_take_pio_errors(bool stretch);

// Keep the cycle-counter timestamp extended (call at least every ~100 ms).
void hal_ts_tick(void);

static inline bool hal_mon_pop(uint32_t *w) {
    if (pio_sm_is_rx_fifo_empty(MON_PIO, hal_mon_sm)) return false;
    *w = pio_sm_get(MON_PIO, hal_mon_sm);
    return true;
}

static inline uint8_t hal_bus_pins(void) {
    uint32_t all = gpio_get_all();
    return (uint8_t)(((all >> I2C_SDA_PIN) & 1u) | (((all >> I2C_SCL_PIN) & 1u) << 1));
}

uint32_t hal_ts_hz_for(uint8_t res);  // callable from either core
