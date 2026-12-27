// Device core: owns all I2C-side state on core 0 (monitor, target, register
// map, capture control, error handling). Core 1 talks to it only through
// control messages (ctl_msg_t / ctl_resp_t) passed over thread-safe queues,
// and reads captured events from the lock-free capture buffer.
#pragma once

#include "capbuf.h"
#include "i2cmon_types.h"
#include "monitor_engine.h"
#include "regmap.h"
#include "target_engine.h"

typedef struct {
    uint8_t   mode;                  // dev_mode_t
    uint8_t   ts_res;                // ts_res_t
    uint32_t  stretch_threshold_us;  // SCL low longer than this -> EVF_STRETCH (0 = off)
    uint32_t  stuck_timeout_ms;      // SCL/SDA low longer than this -> stuck error (0 = off)
    tgt_cfg_t tgt;
} dev_cfg_t;

typedef enum {
    CAP_STOPPED = 0,
    CAP_ARMED   = 1,  // waiting for the trigger
    CAP_RUNNING = 2,
    CAP_PAUSED  = 3,
} cap_state_t;

// Trigger event kinds (OR-ed). 0 = any event.
#define TRIG_EV_START 0x01  // START or repeated START
#define TRIG_EV_STOP  0x02
#define TRIG_EV_ADDR  0x04
#define TRIG_EV_DATA  0x08
#define TRIG_EV_NACK  0x10
#define TRIG_EV_ERROR 0x20  // bus errors (ERR_MASK_BUS)

typedef struct {
    bool    enabled;
    uint8_t events;     // TRIG_EV_* mask
    int16_t addr;       // -1 = any
    int8_t  rw;         // -1 = any, 0 = write, 1 = read
    int16_t data;       // -1 = any
    uint8_t data_mask;  // applied to both data and pattern
} trigger_t;

typedef struct {
    uint32_t events;        // decoded events (all, recorded or not)
    uint32_t captured;      // events stored in the capture buffer
    uint32_t dropped;       // events lost to buffer overflow
    uint32_t transactions;  // START conditions
    uint32_t bytes;         // address + data bytes
    uint32_t err_counts[ERR_COUNT];
} dev_stats_t;

typedef struct {
    uint8_t     mode;
    uint8_t     cap_state;
    uint8_t     tgt_state;
    uint8_t     bus_pins;  // bit0 SDA, bit1 SCL
    uint8_t     reg_ptr;
    uint16_t    err_sticky;
    dev_stats_t stats;
    tgt_stats_t tgt;
} dev_status_t;

typedef struct {
    dev_cfg_t   cfg;  // cfg.tgt is mirrored from tgt.cfg (live)
    cap_state_t cap_state;
    cap_state_t paused_from;
    trigger_t   trig;
    capbuf_t    cap;
    uint32_t    pending_drop;

    mon_t    mon;
    tgt_t    tgt;
    regmap_t rm;

    dev_stats_t stats;
    uint16_t    err_sticky;
    uint8_t     bus_pins;

    // bus watcher
    bool     scl_low, sda_low, stretch_marked, scl_stuck, sda_stuck;
    uint32_t scl_low_since, sda_low_since;
} device_t;

void device_default_cfg(dev_cfg_t *cfg);
void device_init(device_t *d, cap_event_t *storage, uint32_t n_pow2);
bool device_set_cfg(device_t *d, const dev_cfg_t *cfg);
void device_get_cfg(device_t *d, dev_cfg_t *cfg);

// Core 0 hot path
void device_on_mon_word(device_t *d, uint32_t word);
void device_on_tgt_word(device_t *d, uint32_t word);
void device_poll(device_t *d, uint8_t pins);  // pins: bit0 SDA, bit1 SCL
void device_report_error(device_t *d, uint16_t err);

bool trigger_match(const trigger_t *t, const cap_event_t *ev);

// ------------------------------------------------------ control messages ---
typedef enum {
    CTL_GET_STATUS = 1,
    CTL_GET_CFG,
    CTL_SET_CFG,
    CTL_SET_REG,
    CTL_GET_REG,
    CTL_DEL_REG,
    CTL_CLEAR_REGS,
    CTL_RESET_REGS,
    CTL_SET_CMD,
    CTL_GET_CMD,  // arg = slot index
    CTL_DEL_CMD,
    CTL_CLEAR_CMDS,
    CTL_GET_TRIGGER,
    CTL_SET_TRIGGER,
    CTL_CAPTURE,  // arg = CAPA_*
    CTL_CLEAR_ERRORS,
    CTL_SOFT_RESET,
} ctl_op_t;

typedef enum {
    CAPA_START = 1,
    CAPA_STOP,
    CAPA_PAUSE,
    CAPA_RESUME,
    CAPA_CLEAR,  // reset overflow bookkeeping (core 1 empties the buffer)
} cap_action_t;

typedef enum {
    CTL_OK        = 0,
    CTL_E_INVALID = -1,
    CTL_E_FULL    = -2,
    CTL_E_NOTFOUND = -3,
    CTL_E_TIMEOUT = -4,
} ctl_status_t;

typedef struct {
    uint32_t seq;
    uint8_t  op;
    uint8_t  arg;
    union {
        dev_cfg_t cfg;
        reg_t     reg;
        tgt_cmd_t cmd;
        trigger_t trig;
    } u;
} ctl_msg_t;

typedef struct {
    uint32_t seq;
    int8_t   status;
    union {
        dev_status_t st;
        dev_cfg_t    cfg;
        reg_t        reg;
        tgt_cmd_t    cmd;
        trigger_t    trig;
    } u;
} ctl_resp_t;

void device_handle_ctl(device_t *d, const ctl_msg_t *m, ctl_resp_t *r);
// True when control messages can be processed without disturbing a transaction.
bool device_ctl_safe(const device_t *d);
