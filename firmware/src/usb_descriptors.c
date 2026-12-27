// USB descriptors: single CDC-ACM interface (virtual COM port).
#include <string.h>

#include "board_config.h"
#include "pico/unique_id.h"
#include "tusb.h"

static const tusb_desc_device_t desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 1,
    .iProduct           = 2,
    .iSerialNumber      = 3,
    .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&desc_device; }

enum { ITF_NUM_CDC = 0, ITF_NUM_CDC_DATA, ITF_NUM_TOTAL };

#define EPNUM_CDC_NOTIF  0x81
#define EPNUM_CDC_OUT    0x02
#define EPNUM_CDC_IN     0x82
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
};

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return desc_configuration;
}

static uint16_t desc_str[33];

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    char        serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *str;
    uint8_t     len;
    switch (index) {
    case 0:
        desc_str[1] = 0x0409;  // English
        len         = 1;
        goto done;
    case 1:
        str = USB_MANUFACTURER;
        break;
    case 2:
        str = USB_PRODUCT;
        break;
    case 3:
        pico_get_unique_board_id_string(serial, sizeof(serial));
        str = serial;
        break;
    case 4:
        str = "I2C Monitor CDC";
        break;
    default:
        return NULL;
    }
    len = (uint8_t)strlen(str);
    if (len > 32) len = 32;
    for (uint8_t i = 0; i < len; i++) desc_str[1 + i] = (uint8_t)str[i];
done:
    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2u * len + 2u));
    return desc_str;
}
