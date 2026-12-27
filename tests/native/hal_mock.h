// Host-side HAL for unit tests and the PIO co-simulation.
#pragma once

#include <stdint.h>

#include "hal.h"

typedef struct {
    // Recorded target TX FIFO pushes (unit tests)
    uint32_t tx[256];
    int      tx_n;
    uint32_t tx_level;  // reported TX FIFO level
    // Target RX FIFO contents to be popped
    uint32_t rx[64];
    int      rx_head, rx_tail;
    int      restarts, idles, parks;
    int      where;  // tgt_sm_where_t
    int      drains;
    bool     waiting_cpu;
    bool     late;
    uint64_t ts;
    uint32_t us;
    int      mode;
    bool     stretch;
    int      set_mode_calls;
    int      ts_res;

    // Optional callbacks (co-simulation). When set they replace the defaults.
    void (*cb_push)(uint32_t w);
    uint32_t (*cb_tx_level)(void);
    int (*cb_pop)(uint32_t *w);
    void (*cb_restart)(void);
    void (*cb_idle)(void);
    void (*cb_park)(void);
    int (*cb_where)(void);
    void (*cb_drain_tx)(void);
    int (*cb_waiting)(void);
    int (*cb_late)(void);
    uint64_t (*cb_ts)(void);
    uint32_t (*cb_us)(void);
} hal_mock_t;

extern hal_mock_t hal_mock;

void hal_mock_reset(void);
void hal_mock_rx_put(uint32_t w);
