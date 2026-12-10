#ifndef PORTHOLE_USB_WINUSB_H
#define PORTHOLE_USB_WINUSB_H

/* Picks the QuickTime bulk interface and writes a WinUSB INF for that
 * interface only. No Win32 calls, so this compiles on Linux. */

#include <stddef.h>
#include <stdbool.h>

typedef struct ph_usb_iface {
    int configuration;
    int number;
    int alternate;
    int cls;
    int in_ep;
    int out_ep;
} ph_usb_iface;

/* Prefer higher vendor interface numbers with both bulk endpoint directions.
 * Break ties by active configuration, configuration number, then alternate. */
bool ph_usb_prefer_capture(const ph_usb_iface *candidate, const ph_usb_iface *best,
                           int active_configuration);

/* INF text binding WinUSB to USB\VID_xxxx&PID_xxxx&MI_xx. Returns 0, or -1
 * if the buffer is too small or the arguments are out of range. */
int ph_usb_winusb_inf(char *out, size_t out_len, int vid, int pid, int iface);

#endif
