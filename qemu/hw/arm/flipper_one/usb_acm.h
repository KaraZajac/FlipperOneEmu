/*
 * A serial device on USB (usb_acm.c): CDC-ACM at full speed, as a GNSS
 * receiver (usb_ublox.c) and a Proxmark (usb_proxmark.c) are; their own
 * parts are what they say and hear
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_USB_ACM_H
#define HW_ARM_FLIPPER_ONE_USB_ACM_H

#include "qemu/timer.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"
#include "qom/object.h"

#define TYPE_USB_ACM "usb-acm"
OBJECT_DECLARE_TYPE(UsbAcm, UsbAcmClass, USB_ACM)

#define ACM_PACKET      64              /* its endpoints' packets, bytes */

struct UsbAcm {
    USBDevice parent_obj;
    uint8_t coding[7];                  /* the line coding: kept, no more */
    bool dtr;
    GByteArray *tx;                     /* to the host, from tx_at on */
    unsigned tx_at;
    GQueue *in;                         /* the host's reads, */
    USBPacket *out;                     /* ... and its write */
    int64_t out_due;
    int64_t wire;                       /* its full-speed wire is free */
    int64_t ready;                      /* bytes and a read have waited since
                                           then */
    QEMUTimer *timer;
};

struct UsbAcmClass {
    USBDeviceClass parent_class;
    uint8_t ep_out, ep_in, ep_int;      /* its endpoints */
    /* what the host sent */
    void (*rx)(UsbAcm *a, const uint8_t *b, unsigned n);
    /* a program opened the port, or closed it (its DTR) */
    void (*opened)(UsbAcm *a, bool open);
    /* a transfer went to the host: there is room again */
    void (*sent)(UsbAcm *a);
    /* the bus was reset */
    void (*bus_reset)(UsbAcm *a);
};

/* bytes for the host; how many wait; all of them forgotten */
void usb_acm_send(UsbAcm *a, const void *b, unsigned n);
unsigned usb_acm_waiting(UsbAcm *a);
void usb_acm_drop(UsbAcm *a);

/* a realize function's part: its descriptors are its class's */
void usb_acm_realize(USBDevice *dev);
void usb_acm_unrealize(USBDevice *dev);

/* its configuration's interfaces: the control one's functional descriptors
 * as @other (a USBDescOther array), the data one's bInterfaceProtocol, the
 * endpoints' numbers */
#define USB_ACM_IFACES(other, n_other, data_protocol, ep_out, ep_in, ep_int) \
    (USBDescIface[]) { {                                                     \
        .bInterfaceNumber = 0, .bNumEndpoints = 1,                           \
        .bInterfaceClass = USB_CLASS_COMM, .bInterfaceSubClass = 2,          \
        .bInterfaceProtocol = 1,                                             \
        .ndesc = (n_other), .descs = (other),                                \
        .eps = (USBDescEndpoint[]) { {                                       \
            .bEndpointAddress = USB_DIR_IN | (ep_int),                       \
            .bmAttributes = USB_ENDPOINT_XFER_INT,                           \
            .wMaxPacketSize = ACM_PACKET, .bInterval = 255,                  \
        } },                                                                 \
    }, {                                                                     \
        .bInterfaceNumber = 1, .bNumEndpoints = 2,                           \
        .bInterfaceClass = USB_CLASS_CDC_DATA,                               \
        .bInterfaceProtocol = (data_protocol),                               \
        .eps = (USBDescEndpoint[]) { {                                       \
            .bEndpointAddress = USB_DIR_OUT | (ep_out),                      \
            .bmAttributes = USB_ENDPOINT_XFER_BULK,                          \
            .wMaxPacketSize = ACM_PACKET,                                    \
        }, {                                                                 \
            .bEndpointAddress = USB_DIR_IN | (ep_in),                        \
            .bmAttributes = USB_ENDPOINT_XFER_BULK,                          \
            .wMaxPacketSize = ACM_PACKET,                                    \
        } },                                                                 \
    } }

#endif
