#include "usb/packet.h"
#include "usb/winusb.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);               \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

static void test_select(void)
{
    const ph_usb_iface interfaces[] = {
        {.configuration = 1, .number = 0, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x81, .out_ep = 2},
        {.configuration = 1, .number = 1, .cls = PH_USB_VENDOR_CLASS, .in_ep = PH_USB_NOT_SCREEN_EP, .out_ep = 2},
        {.configuration = 1, .number = 2, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x83, .out_ep = 2},
        {.configuration = 1, .number = 4, .alternate = 1, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x85, .out_ep = 2},
        {.configuration = 3, .number = 4, .alternate = 2, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x89, .out_ep = 3},
        {.configuration = 3, .number = 4, .alternate = 0, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x87, .out_ep = 4},
        {.configuration = 3, .number = 6, .cls = 0x01, .in_ep = 0x87, .out_ep = 2},
        {.configuration = 3, .number = 7, .cls = PH_USB_VENDOR_CLASS, .in_ep = 0x89},
    };
    const ph_usb_iface *best = NULL;

    for (size_t i = 0; i < sizeof interfaces / sizeof interfaces[0]; i++) {
        if (ph_usb_prefer_capture(&interfaces[i], best, 3))
            best = &interfaces[i];
    }
    CHECK(best == &interfaces[5]);
    CHECK(best && best->configuration == 3 && best->alternate == 0 && best->out_ep == 4);
    CHECK(ph_usb_prefer_capture(&interfaces[3], best, 1));
    CHECK(!ph_usb_prefer_capture(best, &interfaces[3], 1));
    CHECK(!ph_usb_prefer_capture(&interfaces[0], NULL, 1));
    CHECK(!ph_usb_prefer_capture(&interfaces[1], NULL, 1));
    CHECK(!ph_usb_prefer_capture(&interfaces[7], &interfaces[2], 3));
    CHECK(!ph_usb_prefer_capture(NULL, NULL, 1));
}

static int line_has_bare_vid_pid(const char *text, const char *needle)
{
    const char *p = text;
    while ((p = strstr(p, needle)) != NULL) {
        const char *start = p;
        const char *end;
        const char *q;
        int has_mi = 0;
        while (start > text && start[-1] != '\n')
            start--;
        end = strchr(p, '\n');
        if (!end)
            end = p + strlen(p);
        for (q = start; q + 3 <= end; q++) {
            if (q[0] == 'M' && q[1] == 'I' && q[2] == '_')
                has_mi = 1;
        }
        if (!has_mi)
            return 1;
        p += strlen(needle);
    }
    return 0;
}

static void test_inf(void)
{
    char buf[4096];
    const char *needle = "VID_05AC&PID_12AB";

    CHECK(ph_usb_winusb_inf(buf, sizeof buf, 0x05AC, 0x12AB, 2) == 0);
    CHECK(strstr(buf, "WinUSB") != NULL);
    CHECK(strstr(buf, "MI_02") != NULL);
    CHECK(strstr(buf, "USB\\VID_05AC&PID_12AB&MI_02") != NULL);
    CHECK(!line_has_bare_vid_pid(buf, needle));
    CHECK(ph_usb_winusb_inf(buf, 8, 0x05AC, 0x12AB, 2) != 0);
    CHECK(ph_usb_winusb_inf(NULL, sizeof buf, 0x05AC, 0x12AB, 2) != 0);
    CHECK(ph_usb_winusb_inf(buf, sizeof buf, 0x05AC, 0x12AB, 256) != 0);
    CHECK(ph_usb_winusb_inf(buf, sizeof buf, -1, 1, 1) != 0);
    CHECK(ph_usb_winusb_inf(buf, sizeof buf, 0x05AC, 0x10000, 1) != 0);
    CHECK(ph_usb_winusb_inf(buf, sizeof buf, PH_USB_APPLE_VID, 0x12AB, 0) == 0);
    CHECK(strstr(buf, "MI_00") != NULL);
    CHECK(strstr(buf, "WinUSB") != NULL);
}

int main(void)
{
    test_select();
    test_inf();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all usb winusb checks passed\n");
    return 0;
}
