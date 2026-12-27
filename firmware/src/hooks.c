// Default (no-op) dynamic response hooks. Override them with strong
// definitions in another source file to implement custom behaviour.
#include "tgt_hooks.h"

#define WEAK __attribute__((weak))

WEAK void tgt_hook_read(uint8_t reg, uint16_t pass, reg_val_t *value) {
    (void)reg;
    (void)pass;
    (void)value;
}

WEAK void tgt_hook_read_done(uint8_t reg) { (void)reg; }

WEAK bool tgt_hook_write(uint8_t reg, reg_val_t *value) {
    (void)reg;
    (void)value;
    return true;
}

WEAK void tgt_hook_command(uint8_t code) { (void)code; }

WEAK void tgt_hook_general_call(uint8_t byte) { (void)byte; }

WEAK bool tgt_hook_nack_write(uint8_t reg, uint16_t index) {
    (void)reg;
    (void)index;
    return false;
}
