#include "hal_pico.h"

#include "hardware/clocks.h"
#include "hardware/structs/systick.h"
#include "hardware/timer.h"
#include "i2c_monitor.pio.h"
#include "i2c_target.pio.h"

uint hal_mon_sm;
uint hal_tgt_sm;

static uint     mon_off, tgt_off;
static ts_res_t ts_res = TS_RES_US;
static uint32_t st_last;
static uint64_t st_acc;

// ---------------------------------------------------------------- pins -----

// Configure one bus pin. gpio_set_function() rewrites the whole CTRL
// register (including overrides), so the overrides are applied afterwards.
static void pin_setup(uint pin, gpio_function_t fn, bool may_drive) {
    gpio_set_function(pin, fn);
    gpio_set_input_enabled(pin, true);
    gpio_disable_pulls(pin);
    // Safety: the pad output level is always LOW. A pin can only be pulled
    // low (output enabled) or released (input); never driven high.
    gpio_set_outover(pin, GPIO_OVERRIDE_LOW);
    gpio_set_oeover(pin, may_drive ? GPIO_OVERRIDE_NORMAL : GPIO_OVERRIDE_LOW);
}

static void release_target_pins(void) {
    uint32_t mask = (1u << I2C_SDA_PIN) | (1u << I2C_SCL_PIN);
    pio_sm_set_pins_with_mask(TGT_PIO, hal_tgt_sm, 0, mask);
    pio_sm_set_pindirs_with_mask(TGT_PIO, hal_tgt_sm, 0, mask);
}

// --------------------------------------------------------------- init ------

static float clkdiv_for(float hz) {
    float div = (float)clock_get_hz(clk_sys) / hz;
    return div < 1.0f ? 1.0f : div;
}

void hal_init(void) {
    mon_off    = pio_add_program(MON_PIO, &i2c_monitor_program);
    hal_mon_sm = (uint)pio_claim_unused_sm(MON_PIO, true);
    tgt_off    = pio_add_program(TGT_PIO, &i2c_target_program);
    hal_tgt_sm = (uint)pio_claim_unused_sm(TGT_PIO, true);

    // Bus pins start fully passive.
    pin_setup(I2C_SDA_PIN, GPIO_FUNC_SIO, false);
    pin_setup(I2C_SCL_PIN, GPIO_FUNC_SIO, false);
    gpio_set_dir(I2C_SDA_PIN, GPIO_IN);
    gpio_set_dir(I2C_SCL_PIN, GPIO_IN);
    gpio_set_drive_strength(I2C_SDA_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(I2C_SCL_PIN, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_slew_rate(I2C_SDA_PIN, GPIO_SLEW_RATE_SLOW);
    gpio_set_slew_rate(I2C_SCL_PIN, GPIO_SLEW_RATE_SLOW);
    gpio_set_input_hysteresis_enabled(I2C_SDA_PIN, true);
    gpio_set_input_hysteresis_enabled(I2C_SCL_PIN, true);

#if BUS_EN_PIN >= 0
    gpio_init(BUS_EN_PIN);
    gpio_put(BUS_EN_PIN, 0);
    gpio_set_dir(BUS_EN_PIN, GPIO_OUT);
#endif

    // Monitor SM: passive sniffer
    pio_sm_config c = i2c_monitor_program_get_default_config(mon_off);
    sm_config_set_in_pins(&c, I2C_SCL_PIN);
    sm_config_set_jmp_pin(&c, I2C_SDA_PIN);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv(&c, clkdiv_for(MON_PIO_HZ));
    pio_sm_init(MON_PIO, hal_mon_sm, mon_off, &c);

    // Target SM: open-drain bit engine
    c = i2c_target_program_get_default_config(tgt_off);
    sm_config_set_in_pins(&c, I2C_SDA_PIN);
    sm_config_set_jmp_pin(&c, I2C_SDA_PIN);
    sm_config_set_set_pins(&c, I2C_SDA_PIN, 1);
    sm_config_set_out_pins(&c, I2C_SDA_PIN, 1);
    sm_config_set_sideset_pins(&c, I2C_SCL_PIN);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_shift(&c, false, false, 32);
    sm_config_set_clkdiv(&c, clkdiv_for(TGT_PIO_HZ));
    pio_sm_init(TGT_PIO, hal_tgt_sm, tgt_off + i2c_target_offset_idle, &c);
    release_target_pins();

    // SysTick as a free-running cycle counter (core 0)
    systick_hw->rvr = 0x00FFFFFFu;
    systick_hw->cvr = 0;
    systick_hw->csr = 0x5u;  // processor clock, enabled, no interrupt
    st_last         = systick_hw->cvr;
}

// --------------------------------------------------------------- modes -----

void hal_set_mode(dev_mode_t mode, bool stretch) {
    pio_sm_set_enabled(MON_PIO, hal_mon_sm, false);
    pio_sm_set_enabled(TGT_PIO, hal_tgt_sm, false);
    release_target_pins();

#if BUS_EN_PIN >= 0
    gpio_put(BUS_EN_PIN, mode != MODE_DISABLED);
#endif

    if (MODE_HAS_TARGET(mode)) {
        pin_setup(I2C_SDA_PIN, GPIO_FUNC_PIO1, true);
        pin_setup(I2C_SCL_PIN, GPIO_FUNC_PIO1, stretch);
    } else {
        pin_setup(I2C_SDA_PIN, GPIO_FUNC_SIO, false);
        pin_setup(I2C_SCL_PIN, GPIO_FUNC_SIO, false);
        gpio_set_dir(I2C_SDA_PIN, GPIO_IN);
        gpio_set_dir(I2C_SCL_PIN, GPIO_IN);
    }

    if (mode == MODE_DISABLED) return;

    // The monitor SM runs in every active mode: it is also the START/STOP
    // detector for the target engine. Recording is controlled in software.
    pio_sm_clear_fifos(MON_PIO, hal_mon_sm);
    pio_sm_restart(MON_PIO, hal_mon_sm);
    pio_sm_exec(MON_PIO, hal_mon_sm, pio_encode_jmp(mon_off));
    MON_PIO->fdebug = 0xFFFFFFFFu;
    pio_sm_set_enabled(MON_PIO, hal_mon_sm, true);

    if (MODE_HAS_TARGET(mode)) {
        pio_sm_clear_fifos(TGT_PIO, hal_tgt_sm);
        pio_sm_restart(TGT_PIO, hal_tgt_sm);
        pio_sm_exec(TGT_PIO, hal_tgt_sm, pio_encode_jmp(tgt_off + i2c_target_offset_idle));
        TGT_PIO->fdebug = 0xFFFFFFFFu;
        pio_sm_set_enabled(TGT_PIO, hal_tgt_sm, true);
    }
}

uint16_t hal_take_pio_errors(bool stretch) {
    uint16_t err   = 0;
    uint32_t mbit  = 1u << (PIO_FDEBUG_RXSTALL_LSB + hal_mon_sm);
    uint32_t tbit  = 1u << (PIO_FDEBUG_RXSTALL_LSB + hal_tgt_sm);
    if (MON_PIO->fdebug & mbit) {
        MON_PIO->fdebug = mbit;
        err |= ERR_PIO_OVERFLOW;
    }
    if (TGT_PIO->fdebug & tbit) {
        TGT_PIO->fdebug = tbit;
        if (!stretch) err |= ERR_PIO_OVERFLOW;  // with stretching a stall is legal
    }
    return err;
}

// -------------------------------------------------------- target engine ----

void hal_tgt_push(uint32_t word) { pio_sm_put(TGT_PIO, hal_tgt_sm, word); }

uint32_t hal_tgt_tx_level(void) { return pio_sm_get_tx_fifo_level(TGT_PIO, hal_tgt_sm); }

bool hal_tgt_pop(uint32_t *word) {
    if (pio_sm_is_rx_fifo_empty(TGT_PIO, hal_tgt_sm)) return false;
    *word = pio_sm_get(TGT_PIO, hal_tgt_sm);
    return true;
}

static inline void tgt_release_and_jump(uint target) {
    pio_sm_exec(TGT_PIO, hal_tgt_sm, pio_encode_set(pio_pindirs, 0) | pio_encode_sideset_opt(1, 0));
    pio_sm_clear_fifos(TGT_PIO, hal_tgt_sm);
    pio_sm_exec(TGT_PIO, hal_tgt_sm, pio_encode_mov(pio_isr, pio_null));
    pio_sm_exec(TGT_PIO, hal_tgt_sm, pio_encode_jmp(tgt_off + target));
}

void hal_tgt_restart(void) { tgt_release_and_jump(i2c_target_offset_start); }

void hal_tgt_idle(void) { tgt_release_and_jump(i2c_target_offset_idle); }

void hal_tgt_park(void) { tgt_release_and_jump(i2c_target_offset_dead); }

void hal_tgt_drain_tx(void) { pio_sm_drain_tx_fifo(TGT_PIO, hal_tgt_sm); }

tgt_sm_where_t hal_tgt_where(void) {
    uint pc = pio_sm_get_pc(TGT_PIO, hal_tgt_sm) - tgt_off;
    if (pc == i2c_target_offset_dead) return TGT_SM_DEAD;
    if (pc < i2c_target_offset_start) return TGT_SM_IDLE;  // nack_done + idle
    if (pc < i2c_target_offset_wait_tx) return TGT_SM_RX;
    return TGT_SM_TX;
}

bool hal_tgt_waiting_cpu(void) {
    uint pc = pio_sm_get_pc(TGT_PIO, hal_tgt_sm);
    if (pc == tgt_off + i2c_target_offset_wait_push) return pio_sm_is_rx_fifo_full(TGT_PIO, hal_tgt_sm);
    if (pc == tgt_off + i2c_target_offset_wait_dec || pc == tgt_off + i2c_target_offset_wait_tx)
        return pio_sm_is_tx_fifo_empty(TGT_PIO, hal_tgt_sm);
    return false;
}

bool hal_tgt_decision_late(void) {
    if (pio_sm_get_pc(TGT_PIO, hal_tgt_sm) != tgt_off + i2c_target_offset_wait_dec) return false;
    return gpio_get(I2C_SCL_PIN);  // the ACK clock has started without us
}

// ---------------------------------------------------------------- time -----

void hal_ts_tick(void) {
    uint32_t v = systick_hw->cvr;
    st_acc += (st_last - v) & 0x00FFFFFFu;  // counts down
    st_last = v;
}

uint64_t hal_ts_now(void) {
    if (ts_res == TS_RES_CYCLES) {
        hal_ts_tick();
        return st_acc;
    }
    return time_us_64();
}

uint32_t hal_ts_hz_for(uint8_t res) { return res == TS_RES_CYCLES ? clock_get_hz(clk_sys) : 1000000u; }

uint32_t hal_ts_hz(void) { return hal_ts_hz_for((uint8_t)ts_res); }

void hal_ts_set_res(ts_res_t res) { ts_res = res; }

uint32_t hal_time_us32(void) { return timer_hw->timerawl; }
