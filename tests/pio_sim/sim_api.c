// C entry points for the Python PIO co-simulation: the real device core and
// command processor, with HAL calls routed to Python callbacks.
#include <string.h>

#include "command.h"
#include "device.h"
#include "hal_mock.h"

static device_t    dev;
static cap_event_t store[8192];
static char       *out_buf;
static size_t      out_cap, out_len;

static int env_ctl(ctl_msg_t *m, ctl_resp_t *r) {
    device_handle_ctl(&dev, m, r);
    return r->status;
}
static bool env_write(const void *b, size_t n) {
    if (!out_buf || out_len + n + 1 > out_cap) return false;
    memcpy(out_buf + out_len, b, n);
    out_len += n;
    out_buf[out_len] = 0;
    return true;
}
static bool     env_conn(void) { return true; }
static size_t   env_avail(void) { return 4096; }
static void     env_reboot(bool bl) { (void)bl; }
static uint32_t env_up(void) { return 0; }
static uint32_t env_hz(uint8_t r) { return r ? 125000000u : 1000000u; }

static const cmd_env_t env = {
    .ctl = env_ctl, .write = env_write, .connected = env_conn, .write_avail = env_avail,
    .reboot = env_reboot, .uptime_ms = env_up, .ts_hz = env_hz, .cap = &dev.cap,
    .sys_hz = 125000000, .sda_pin = 4, .scl_pin = 5,
};

void sim_set_callbacks(void (*push)(uint32_t), uint32_t (*tx_level)(void), int (*pop)(uint32_t *),
                       void (*restart)(void), void (*idle)(void), void (*park)(void), int (*where)(void),
                       void (*drain_tx)(void), int (*waiting)(void), int (*late)(void), uint64_t (*ts)(void),
                       uint32_t (*us)(void)) {
    hal_mock.cb_late     = late;
    hal_mock.cb_park     = park;
    hal_mock.cb_where    = where;
    hal_mock.cb_drain_tx = drain_tx;
    hal_mock.cb_push     = push;
    hal_mock.cb_tx_level = tx_level;
    hal_mock.cb_pop      = pop;
    hal_mock.cb_restart  = restart;
    hal_mock.cb_idle     = idle;
    hal_mock.cb_waiting  = waiting;
    hal_mock.cb_ts       = ts;
    hal_mock.cb_us       = us;
}

void sim_init(void) {
    hal_mock_reset();
    device_init(&dev, store, 8192);
    cmd_init(&env);
}

int sim_mode(void) { return hal_mock.mode; }
int sim_stretch(void) { return hal_mock.stretch; }

void sim_mon_word(uint32_t w) { device_on_mon_word(&dev, w); }
void sim_tgt_word(uint32_t w) { device_on_tgt_word(&dev, w); }
void sim_poll(uint8_t pins) { device_poll(&dev, pins); }

// Run one protocol command line; the reply text is written to `out`.
size_t sim_command(const char *line, char *out, size_t cap) {
    static char l[4096];
    size_t      n = strlen(line);
    if (n >= sizeof(l)) n = sizeof(l) - 1;
    memcpy(l, line, n);
    l[n]    = 0;
    out_buf = out;
    out_cap = cap;
    out_len = 0;
    if (cap) out[0] = 0;
    cmd_handle_line(l, n);
    out_buf = NULL;
    return out_len;
}

int sim_pop_events(cap_event_t *out, int max) { return (int)capbuf_pop(&dev.cap, out, (uint32_t)max); }

uint64_t sim_reg_value(uint8_t reg) { return dev.rm.regs[reg].value; }
uint16_t sim_err_sticky(void) { return dev.err_sticky; }
