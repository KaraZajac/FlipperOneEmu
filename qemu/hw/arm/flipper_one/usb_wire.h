/*
 * USB 2.0's time (usb_wire.c): what a transaction takes on its wire, and the
 * one high-speed bus that everything behind a host's USB 2.0 port shares
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_USB_WIRE_H
#define HW_ARM_FLIPPER_ONE_USB_WIRE_H

struct USBDevice;

/* a full-speed device's bulk transfer of @bytes on its own wire, below the
 * hub that translates for it: how long it takes (ns) */
int64_t usb_wire_full_ns(unsigned bytes);

/* a full-speed device's transfer of @bytes on the high-speed bus above that
 * hub, split, wanted from @from on (ns of the virtual clock): when it is over.
 * It goes between the parts of the others' */
int64_t usb_wire_split(struct USBDevice *dev, int64_t from, unsigned bytes);

/* a high-speed device's transfers there, one after the other: where the last
 * one ended. The next, of @bytes: when it is over, by what the bus has carried
 * of the others' since (asked again then, they may have had more); and that it
 * is, at @at */
typedef struct UsbWireTurn {
    int64_t end;
    int64_t used;
} UsbWireTurn;
int64_t usb_wire_high_due(struct USBDevice *dev, const UsbWireTurn *t,
                          unsigned bytes);
void usb_wire_high_done(struct USBDevice *dev, UsbWireTurn *t, int64_t at,
                        unsigned bytes);
/* ... a turn starts afresh at @from */
void usb_wire_high_from(struct USBDevice *dev, UsbWireTurn *t, int64_t from);

/* how long that bus has been in use by now (ns): of two moments, the
 * difference over the time between them is its load */
int64_t usb_wire_used(struct USBDevice *dev);

#endif
