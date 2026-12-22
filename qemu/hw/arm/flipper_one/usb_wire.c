/*
 * USB 2.0's time: what a transaction takes on its wire, and the one
 * high-speed bus that everything behind a host's USB 2.0 port shares
 *
 * QEMU's USB devices answer as fast as their host asks. On the real bus a
 * hub's devices share 480 Mbit/s, and a full-speed one has 12 Mbit/s of its
 * own below the hub: whether a hub's worth of them fits is a question of the
 * wire's time, which the models of them here (a HackRF, serial devices, a
 * GPIO module's RP2350) take before they answer. By the USB 2.0
 * specification's own figures:
 * - a full-speed bulk packet of 64 bytes (5.11.3; no bit stuffing) takes
 *   52 us, 19 of them a frame (table 5-9): 1.2 MB/s;
 * - a high-speed one of 512 takes 9.6 us, 13 a microframe (table 5-10; the
 *   microframe's rest, which no packet fits, among them): 53 MB/s;
 * - a full-speed device's packets cross the high-speed bus as split
 *   transactions (11.17.1), to and from the transaction translator of the
 *   hub next to it: a start-split (three packets, 56 bytes of overhead in
 *   and between them), a complete-split that comes before the translator has
 *   the answer (56), one that fetches it (58 and the data; an OUT's data goes
 *   with its start-split): 64 bytes take 3.9 us of the shared bus.
 * A host takes the endpoints that have something in turn, so the small
 * transactions of the full-speed ones go between the parts of a big transfer,
 * which has the time they leave it. What the bus carries besides is not
 * counted: the host's asking of endpoints that have nothing (a NAK), its
 * control transfers, QEMU's own USB devices (a disk in the USB-A port).
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "hw/usb/usb.h"
#include "usb_wire.h"

#define FULL_PACKET     64
#define HIGH_PACKET     512
#define HIGH_BYTE_NS    (1000.0 / 60)           /* 480 Mbit/s */
#define HIGH_OVERHEAD   55                      /* a bulk transaction's */
#define UFRAME_WHOLE    (7500.0 / (7500 - 129)) /* ... the microframe's rest,
                                                   shared among its 13 */
#define SPLIT_OVERHEAD  (56 + 56 + 58)

typedef struct UsbWire {
    USBBus *bus;
    int64_t used;                       /* its time in use, since the start */
    QTAILQ_ENTRY(UsbWire) next;
} UsbWire;

static QTAILQ_HEAD(, UsbWire) wires = QTAILQ_HEAD_INITIALIZER(wires);

static UsbWire *wire_of(USBDevice *dev)
{
    USBBus *bus = usb_bus_from_device(dev);
    UsbWire *w;

    QTAILQ_FOREACH(w, &wires, next) {
        if (w->bus == bus) {
            return w;
        }
    }
    w = g_new0(UsbWire, 1);
    w->bus = bus;
    QTAILQ_INSERT_TAIL(&wires, w, next);
    return w;
}

static unsigned packets(unsigned bytes, unsigned size)
{
    return MAX(DIV_ROUND_UP(bytes, size), 1);   /* (an empty one too) */
}

int64_t usb_wire_full_ns(unsigned bytes)
{
    /* (9107 + 83.54 * (3 + 8 * bytes), a packet) */
    return packets(bytes, FULL_PACKET) * (9107 + 251) +
           (int64_t)(bytes * 8 * 83.54);
}

static int64_t high_ns(unsigned bytes)
{
    return (packets(bytes, HIGH_PACKET) * HIGH_OVERHEAD + bytes) *
           HIGH_BYTE_NS * UFRAME_WHOLE;
}

int64_t usb_wire_split(USBDevice *dev, int64_t from, unsigned bytes)
{
    int64_t ns = (packets(bytes, FULL_PACKET) * SPLIT_OVERHEAD + bytes) *
                 HIGH_BYTE_NS;

    wire_of(dev)->used += ns;
    return from + ns;
}

int64_t usb_wire_high_due(USBDevice *dev, const UsbWireTurn *t,
                          unsigned bytes)
{
    return t->end + high_ns(bytes) + wire_of(dev)->used - t->used;
}

void usb_wire_high_done(USBDevice *dev, UsbWireTurn *t, int64_t at,
                        unsigned bytes)
{
    UsbWire *w = wire_of(dev);

    w->used += high_ns(bytes);
    t->end = at;
    t->used = w->used;
}

void usb_wire_high_from(USBDevice *dev, UsbWireTurn *t, int64_t from)
{
    if (t->end < from) {
        t->end = from;
        t->used = wire_of(dev)->used;
    }
}

int64_t usb_wire_used(USBDevice *dev)
{
    return wire_of(dev)->used;
}
