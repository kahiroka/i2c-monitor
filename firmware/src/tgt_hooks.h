// Dynamic response callbacks for the target emulator.
//
// All hooks have weak default implementations (hooks.c). Override any of them
// in your own source file to build custom peripheral behaviour in firmware.
// They run on core 0 in the I2C path: keep them short (a few microseconds).
// Clock stretching gives more time if the controller supports it.
#pragma once

#include "i2cmon_types.h"

// A read is about to return `*value` for `reg` (`pass` = repeated reads of the
// same register in this transaction). Modify *value to change the response.
// Must not have side effects: the byte may be prepared ahead of time and not
// actually be clocked out. Return value is ignored.
void tgt_hook_read(uint8_t reg, uint16_t pass, reg_val_t *value);

// The controller actually read (at least one byte of) `reg`.
void tgt_hook_read_done(uint8_t reg);

// The controller wrote `*value` to `reg`. Modify *value to change what is
// stored. Return false to discard the write.
bool tgt_hook_write(uint8_t reg, reg_val_t *value);

// A configured command code was written (first byte of a write transaction).
void tgt_hook_command(uint8_t code);

// General call data byte received (only when general call is enabled).
void tgt_hook_general_call(uint8_t byte);

// Return true to NACK the next data byte of the current write transaction
// (e.g. to simulate a peripheral error). `index` counts data bytes from 0.
bool tgt_hook_nack_write(uint8_t reg, uint16_t index);
