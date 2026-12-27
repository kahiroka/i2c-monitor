// Host command protocol (core 1): JSON-lines commands and replies, binary
// frames for capture data. See docs/PROTOCOL.md.
#pragma once

#include <stddef.h>

#include "capbuf.h"
#include "device.h"

#define FRAME_SYNC0       0xA5
#define FRAME_SYNC1       0x5A
#define FRAME_EVENTS      0x01  // payload: N x 12-byte cap_event_t
#define FRAME_MAX_EVENTS  64

typedef struct {
    int (*ctl)(ctl_msg_t *m, ctl_resp_t *r);   // send to core 0, wait for reply; returns ctl_status_t
    bool (*write)(const void *buf, size_t len);  // send to host; false on failure
    bool (*connected)(void);                    // host present (DTR)
    size_t (*write_avail)(void);                // bytes that can be written without blocking
    void (*reboot)(bool bootloader);            // does not return
    uint32_t (*uptime_ms)(void);
    uint32_t (*ts_hz)(uint8_t ts_res);
    capbuf_t *cap;
    uint32_t  sys_hz;
    uint8_t   sda_pin, scl_pin;
} cmd_env_t;

void cmd_init(const cmd_env_t *env);
// Process one command line (without the trailing newline). `line` may be modified.
void cmd_handle_line(char *line, size_t len);
// Stream captured events to the host if streaming is enabled. Call often.
void cmd_stream_poll(void);
// Report a USB-level error (counted and shown in GET_STATUS).
void cmd_note_usb_error(void);
