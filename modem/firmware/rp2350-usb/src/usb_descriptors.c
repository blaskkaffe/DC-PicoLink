/* USB descriptors: one CDC-ACM serial port, the modem's AT command port. */
#include <string.h>
#include "tusb.h"
#include "pico/unique_id.h"
#include "board.h"

#define EP_NOTIF   0x81
#define EP_OUT     0x02
#define EP_IN      0x82

static const tusb_desc_device_t dev = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID, .idProduct = USB_PID, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1,
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&dev; }

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)
static const uint8_t cfg[] = {
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, CONFIG_LEN, 0x00, 100),
    TUD_CDC_DESCRIPTOR(0, 4, EP_NOTIF, 16, EP_OUT, EP_IN, 64),
};

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return cfg; }

uint8_t usb_notif_ep(void) { return EP_NOTIF; }

static const char *const str[] = { NULL, "DC-PicoLink", "Dreamcast soft modem (RP2350)", NULL, "Modem" };

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    static uint16_t d[40];
    char serial[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    const char *s;
    int n;
    if (index == 0) { d[1] = 0x0409; n = 1; }
    else {
        if (index == 3) { pico_get_unique_board_id_string(serial, sizeof serial); s = serial; }
        else if (index < sizeof str / sizeof str[0] && str[index]) s = str[index];
        else return NULL;
        n = (int)strlen(s);
        if (n > 39) n = 39;
        for (int i = 0; i < n; i++) d[1 + i] = (uint8_t)s[i];
    }
    d[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return d;
}
