// RP2350 / RP2040 I2C monitor and target emulator.
//
// Core 0: I2C protocol engine (monitor + target), register map, capture
//         buffer producer. Runs a tight polling loop from RAM with no
//         interrupts so target ACK/NACK decisions are made within the I2C
//         timing budget.
// Core 1: USB CDC (TinyUSB), command parser, capture streaming.
// Inter-core: pico queue_t for control messages (thread safe), lock-free SPSC
//             ring for captured events.
#include <string.h>

#include "board_config.h"
#include "command.h"
#include "device.h"
#include "hal_pico.h"
#include "hardware/clocks.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "pico/util/queue.h"
#include "tusb.h"

static device_t    dev;
static cap_event_t cap_storage[CAPTURE_BUF_EVENTS];
static queue_t     ctl_q, resp_q;
static uint32_t    core1_stack[8192 / sizeof(uint32_t)];  // USB + JSON parsing

// ================================================================ core 1 ===

#define USB_LINE_MAX 4096  // longest accepted command line (see PROTOCOL.md)
static char   usb_line[USB_LINE_MAX];
static size_t usb_line_len;
static bool   usb_line_overflow;

static bool usb_connected(void) { return tud_cdc_connected(); }

static size_t usb_write_avail(void) { return tud_cdc_write_available(); }

static bool usb_write(const void *buf, size_t len) {
    const uint8_t *p        = (const uint8_t *)buf;
    absolute_time_t deadline = make_timeout_time_ms(250);
    while (len) {
        if (!tud_cdc_connected()) return false;
        uint32_t n = tud_cdc_write(p, (uint32_t)len);
        p += n;
        len -= n;
        if (len) {
            tud_cdc_write_flush();
            tud_task();
            if (time_reached(deadline)) return false;
        }
    }
    return true;
}

static int ctl_transport(ctl_msg_t *m, ctl_resp_t *r) {
    queue_add_blocking(&ctl_q, m);
    absolute_time_t deadline = make_timeout_time_ms(500);
    for (;;) {
        if (queue_try_remove(&resp_q, r)) {
            if (r->seq == m->seq) return r->status;
            continue;  // stale reply from an earlier timed-out request
        }
        tud_task();
        if (time_reached(deadline)) return CTL_E_TIMEOUT;
    }
}

static void do_reboot(bool bootloader) {
    absolute_time_t t = make_timeout_time_ms(50);
    while (!time_reached(t)) {
        tud_task();
        tud_cdc_write_flush();
    }
    if (bootloader) reset_usb_boot(0, 0);
    watchdog_reboot(0, 0, 1);
    for (;;) tight_loop_contents();
}

static uint32_t uptime_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void usb_poll_rx(void) {
    uint8_t buf[64];
    while (tud_cdc_available()) {
        uint32_t n = tud_cdc_read(buf, sizeof(buf));
        for (uint32_t i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\n') {
                if (usb_line_overflow) {
                    static const char msg[] = "{\"ok\":false,\"error\":\"line too long\"}\n";
                    usb_write(msg, sizeof(msg) - 1);
                } else {
                    usb_line[usb_line_len] = 0;
                    cmd_handle_line(usb_line, usb_line_len);
                }
                usb_line_len      = 0;
                usb_line_overflow = false;
            } else if (usb_line_len + 1 < USB_LINE_MAX) {
                usb_line[usb_line_len++] = c;
            } else {
                usb_line_overflow = true;
            }
        }
    }
}

static void led_update(void) {
#if STATUS_LED_PIN >= 0
    // Solid while capturing, slow blink otherwise.
    uint32_t ms = uptime_ms();
    bool     on = dev.cap_state == CAP_RUNNING || ((ms / 500u) & 1u);
    gpio_put(STATUS_LED_PIN, on);
#endif
}

static void core1_main(void) {
    tusb_init();
    static const cmd_env_t env = {
        .ctl         = ctl_transport,
        .write       = usb_write,
        .connected   = usb_connected,
        .write_avail = usb_write_avail,
        .reboot      = do_reboot,
        .uptime_ms   = uptime_ms,
        .ts_hz       = hal_ts_hz_for,
        .cap         = &dev.cap,
        .sys_hz      = SYS_CLOCK_KHZ * 1000u,
        .sda_pin     = I2C_SDA_PIN,
        .scl_pin     = I2C_SCL_PIN,
    };
    cmd_init(&env);
    bool was_connected = false;
    for (;;) {
        tud_task();
        bool conn = tud_cdc_connected();
        if (conn != was_connected) {
            usb_line_len      = 0;  // drop partial input across reconnects
            usb_line_overflow = false;
            was_connected     = conn;
        }
        usb_poll_rx();
        cmd_stream_poll();
        tud_cdc_write_flush();
        led_update();
    }
}

// ================================================================ core 0 ===

static void __not_in_flash_func(core0_loop)(void) {
    static ctl_msg_t  msg;
    static ctl_resp_t resp;
    uint32_t          iter          = 0;
    uint32_t          ctl_wait_from = 0;
    bool              ctl_waiting   = false;

    for (;;) {
        uint32_t w;
        // Target bytes first: the ACK/NACK decision is the tightest deadline.
        while (hal_tgt_pop(&w)) device_on_tgt_word(&dev, w);
        if (hal_mon_pop(&w)) {
            device_on_mon_word(&dev, w);
            continue;  // re-check the target FIFO before anything else
        }
        device_poll(&dev, hal_bus_pins());
        hal_ts_tick();

        if ((++iter & 63u) == 0) {
            uint16_t perr = hal_take_pio_errors(dev.tgt.cfg.stretch);
            if (perr) device_report_error(&dev, perr);

            if (!queue_is_empty(&ctl_q)) {
                uint32_t now = hal_time_us32();
                if (!ctl_waiting) {
                    ctl_waiting   = true;
                    ctl_wait_from = now;
                }
                // Apply configuration between transactions; never starve
                // the host for more than 50 ms on a permanently busy bus.
                if (device_ctl_safe(&dev) || now - ctl_wait_from > 50000u) {
                    if (queue_try_remove(&ctl_q, &msg)) {
                        device_handle_ctl(&dev, &msg, &resp);
                        queue_try_add(&resp_q, &resp);
                    }
                    ctl_waiting = false;
                }
            }
        }
    }
}

int main(void) {
    set_sys_clock_khz(SYS_CLOCK_KHZ, true);

#if STATUS_LED_PIN >= 0
    gpio_init(STATUS_LED_PIN);
    gpio_set_dir(STATUS_LED_PIN, GPIO_OUT);
#endif

    hal_init();
    device_init(&dev, cap_storage, CAPTURE_BUF_EVENTS);

    queue_init(&ctl_q, sizeof(ctl_msg_t), 4);
    queue_init(&resp_q, sizeof(ctl_resp_t), 4);

    multicore_launch_core1_with_stack(core1_main, core1_stack, sizeof(core1_stack));
    core0_loop();
}
