// Board / build configuration. Override any value with -D on the CMake
// command line, e.g. cmake -DI2C_SDA_PIN=16 ..
#pragma once

// SDA GPIO. SCL is always the next GPIO (the target PIO program reads SCL as
// "in pin 1" relative to SDA). Default: GP4 = SDA, GP5 = SCL.
#ifndef I2C_SDA_PIN
#define I2C_SDA_PIN 4
#endif
#define I2C_SCL_PIN (I2C_SDA_PIN + 1)

// Optional GPIO that enables an external bus switch / isolator (active high).
// Driven low in DISABLED mode so the hardware is physically disconnected.
// -1 = not fitted.
#ifndef BUS_EN_PIN
#define BUS_EN_PIN -1
#endif

// Status LED (-1 = none)
#ifndef STATUS_LED_PIN
#ifdef PICO_DEFAULT_LED_PIN
#define STATUS_LED_PIN PICO_DEFAULT_LED_PIN
#else
#define STATUS_LED_PIN -1
#endif
#endif

// System clock, set explicitly at boot on both chips. RP2350 defaults to
// 150 MHz and RP2040 to 125 MHz. At 125 MHz the PIO clock dividers are whole
// numbers (2 and 4, no fractional jitter), and the PIO programs' delays and
// glitch filter have exactly the timing verified in tests/pio_sim. Changing
// it requires re-checking that.
#ifndef SYS_CLOCK_KHZ
#define SYS_CLOCK_KHZ 125000
#endif

// PIO state machine clocks (the programs' timing assumes these values).
#define MON_PIO_HZ 62500000.0f  // 16 ns per instruction
#define TGT_PIO_HZ 31250000.0f  // 32 ns per instruction

// Capture buffer size in events (power of two). 12 bytes each.
#ifndef CAPTURE_BUF_EVENTS
#define CAPTURE_BUF_EVENTS 8192
#endif

// USB identity. 0x2E8A:0x000A is the Pico SDK's generic CDC identity; change
// these for a product with its own VID/PID.
#ifndef USB_VID
#define USB_VID 0x2E8A
#endif
#ifndef USB_PID
#define USB_PID 0x000A
#endif
#define USB_MANUFACTURER "Open Hardware"
#if defined(PICO_RP2040) && PICO_RP2040
#define USB_PRODUCT      "RP2040 I2C Monitor"
#else
#define USB_PRODUCT      "RP2350 I2C Monitor"
#endif
