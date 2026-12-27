#include "hal_mock.h"

#include <string.h>

hal_mock_t hal_mock;

void hal_mock_reset(void) { memset(&hal_mock, 0, sizeof(hal_mock)); }

void hal_mock_rx_put(uint32_t w) { hal_mock.rx[(hal_mock.rx_head++) & 63] = w; }

void hal_tgt_push(uint32_t word) {
    if (hal_mock.cb_push) {
        hal_mock.cb_push(word);
        return;
    }
    if (hal_mock.tx_n < 256) hal_mock.tx[hal_mock.tx_n++] = word;
    hal_mock.tx_level++;
}

uint32_t hal_tgt_tx_level(void) {
    if (hal_mock.cb_tx_level) return hal_mock.cb_tx_level();
    return hal_mock.tx_level;
}

bool hal_tgt_pop(uint32_t *word) {
    if (hal_mock.cb_pop) return hal_mock.cb_pop(word) != 0;
    if (hal_mock.rx_tail == hal_mock.rx_head) return false;
    *word = hal_mock.rx[(hal_mock.rx_tail++) & 63];
    return true;
}

void hal_tgt_restart(void) {
    if (hal_mock.cb_restart) {
        hal_mock.cb_restart();
        return;
    }
    hal_mock.restarts++;
    hal_mock.tx_level = 0;
}

void hal_tgt_idle(void) {
    if (hal_mock.cb_idle) {
        hal_mock.cb_idle();
        return;
    }
    hal_mock.idles++;
    hal_mock.tx_level = 0;
}

void hal_tgt_park(void) {
    if (hal_mock.cb_park) {
        hal_mock.cb_park();
        return;
    }
    hal_mock.parks++;
    hal_mock.tx_level = 0;
}

void hal_tgt_drain_tx(void) {
    if (hal_mock.cb_drain_tx) {
        hal_mock.cb_drain_tx();
        return;
    }
    hal_mock.drains++;
    hal_mock.tx_level = 0;
}

tgt_sm_where_t hal_tgt_where(void) {
    if (hal_mock.cb_where) return (tgt_sm_where_t)hal_mock.cb_where();
    return (tgt_sm_where_t)hal_mock.where;
}

bool hal_tgt_waiting_cpu(void) {
    if (hal_mock.cb_waiting) return hal_mock.cb_waiting() != 0;
    return hal_mock.waiting_cpu;
}

bool hal_tgt_decision_late(void) {
    if (hal_mock.cb_late) return hal_mock.cb_late() != 0;
    return hal_mock.late;
}

void hal_set_mode(dev_mode_t mode, bool stretch) {
    hal_mock.mode    = (int)mode;
    hal_mock.stretch = stretch;
    hal_mock.set_mode_calls++;
}

uint64_t hal_ts_now(void) {
    if (hal_mock.cb_ts) return hal_mock.cb_ts();
    return hal_mock.ts;
}

uint32_t hal_ts_hz(void) { return hal_mock.ts_res ? 125000000u : 1000000u; }

void hal_ts_set_res(ts_res_t res) { hal_mock.ts_res = (int)res; }

uint32_t hal_time_us32(void) {
    if (hal_mock.cb_us) return hal_mock.cb_us();
    return hal_mock.us;
}
