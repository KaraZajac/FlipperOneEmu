/*
 * A serial device on USB: CDC-ACM at full speed
 *
 * The part a u-blox receiver (usb_ublox.c) and a Proxmark (usb_proxmark.c)
 * have in common: the control interface's requests (the line coding, which
 * means nothing without a UART behind it, and DTR), and the data
 * interface's two bulk endpoints, at the pace of a full-speed wire and of
 * the high-speed bus above its hub (usb_wire.c): 1.2 MB/s at the most,
 * both ways together. A read of the host's waits until there are bytes, and
 * ends with what there is then, as the short packet does that a device ends
 * its data with.
 *
 * A transfer is over when its time on the wire is. QEMU's timers run late
 * when the PC is busy; the wire's clock does not: while bytes wait, the next
 * transfer starts when the last one ended, not when its timer ran. And while
 * they flow, reads end a few at a time (cdc_acm has sixteen of 128 bytes
 * under way): an interrupt for each would be more than an emulated CPU takes.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/iov.h"
#include "qemu/bswap.h"
#include "usb_acm.h"
#include "usb_wire.h"

#define ClassOut            (0x2100)
#define ClassIn             (0xa100)
#define SET_LINE_CODING     0x20
#define GET_LINE_CODING     0x21
#define SET_CONTROL_LINE    0x22
#define SEND_BREAK          0x23

#define BUNDLE_NS           400000      /* reads that end within it end
                                           together, while bytes flow */

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

unsigned usb_acm_waiting(UsbAcm *a)
{
    return a->tx->len - a->tx_at;
}

/* when the next read of @n bytes is over: it starts once there are bytes and
 * a read for them, and the wire has carried the one before */
static int64_t acm_until(UsbAcm *a, unsigned n)
{
    return MAX(a->wire, a->ready) + usb_wire_full_ns(n);
}

static void acm_timer(UsbAcm *a)
{
    int64_t at = INT64_MAX;
    unsigned n = usb_acm_waiting(a);
    USBPacket *p = g_queue_peek_head(a->in);

    if (p && n) {
        unsigned one = MIN(n, p->iov.size);

        at = acm_until(a, one);
        if (n > one && g_queue_get_length(a->in) > 1) {
            at += BUNDLE_NS;
        }
    }
    if (a->out) {
        at = MIN(at, a->out_due);
    }
    if (at == INT64_MAX) {
        timer_del(a->timer);
    } else {
        timer_mod(a->timer, at);
    }
}

/* the reads that are over by now */
static void acm_in(UsbAcm *a)
{
    UsbAcmClass *c = USB_ACM_GET_CLASS(a);
    int64_t now = now_ns();
    USBPacket *p;

    while ((p = g_queue_peek_head(a->in)) && usb_acm_waiting(a)) {
        unsigned n = MIN(usb_acm_waiting(a), p->iov.size);
        int64_t end = acm_until(a, n);

        if (end > now) {
            break;
        }
        usb_wire_split(USB_DEVICE(a), now, n);
        a->wire = end;
        usb_packet_copy(p, a->tx->data + a->tx_at, n);
        a->tx_at += n;
        if (a->tx_at == a->tx->len) {
            g_byte_array_set_size(a->tx, 0);
            a->tx_at = 0;
        } else if (a->tx_at >= 65536) {
            g_byte_array_remove_range(a->tx, 0, a->tx_at);
            a->tx_at = 0;
        }
        g_queue_pop_head(a->in);
        if (c->sent) {
            c->sent(a);
        }
        p->status = USB_RET_SUCCESS;
        usb_packet_complete(USB_DEVICE(a), p);
    }
}

static void acm_run(void *opaque)
{
    UsbAcm *a = opaque;
    UsbAcmClass *c = USB_ACM_GET_CLASS(a);

    if (a->out && a->out_due <= now_ns()) {
        USBPacket *p = a->out;
        g_autofree uint8_t *b = g_malloc(p->iov.size + 1);
        unsigned n = p->iov.size;

        usb_packet_copy(p, b, n);
        a->out = NULL;
        p->status = USB_RET_SUCCESS;
        if (n && c->rx) {
            c->rx(a, b, n);
        }
        usb_packet_complete(USB_DEVICE(a), p);
    }
    acm_in(a);
    acm_timer(a);
}

void usb_acm_send(UsbAcm *a, const void *b, unsigned n)
{
    if (!usb_acm_waiting(a)) {
        a->ready = now_ns();
    }
    g_byte_array_append(a->tx, b, n);
    acm_timer(a);
}

void usb_acm_drop(UsbAcm *a)
{
    g_byte_array_set_size(a->tx, 0);
    a->tx_at = 0;
}

static void acm_handle_data(USBDevice *dev, USBPacket *p)
{
    UsbAcm *a = USB_ACM(dev);
    UsbAcmClass *c = USB_ACM_GET_CLASS(a);

    if (p->pid == USB_TOKEN_IN && p->ep->nr == c->ep_in) {
        if (g_queue_is_empty(a->in)) {
            a->ready = MAX(a->ready, now_ns());
        }
        g_queue_push_tail(a->in, p);
        p->status = USB_RET_ASYNC;
        acm_timer(a);
    } else if (p->pid == USB_TOKEN_OUT && p->ep->nr == c->ep_out &&
               !a->out) {
        a->out = p;
        a->out_due = MAX(a->wire, now_ns()) + usb_wire_full_ns(p->iov.size);
        usb_wire_split(dev, now_ns(), p->iov.size);
        a->wire = a->out_due;
        p->status = USB_RET_ASYNC;
        acm_timer(a);
    } else if (p->pid == USB_TOKEN_IN && p->ep->nr == c->ep_int) {
        p->status = USB_RET_NAK;                /* (no notifications) */
    } else {
        p->status = USB_RET_STALL;
    }
}

static void acm_cancel_packet(USBDevice *dev, USBPacket *p)
{
    UsbAcm *a = USB_ACM(dev);

    g_queue_remove(a->in, p);
    if (a->out == p) {
        a->out = NULL;
    }
    acm_timer(a);
}

static void acm_handle_control(USBDevice *dev, USBPacket *p, int request,
                               int value, int index, int length,
                               uint8_t *data)
{
    UsbAcm *a = USB_ACM(dev);
    UsbAcmClass *c = USB_ACM_GET_CLASS(a);
    bool dtr;

    if (usb_desc_handle_control(dev, p, request, value, index, length,
                                data) >= 0) {
        if (request == (DeviceOutRequest | USB_REQ_SET_CONFIGURATION)) {
            /* (its reads in flight together) */
            usb_ep_get(dev, USB_TOKEN_IN, c->ep_in)->pipeline = true;
        }
        return;
    }
    switch (request) {
    case ClassOut | SET_LINE_CODING:
        memcpy(a->coding, data, MIN(length, sizeof(a->coding)));
        break;
    case ClassIn | GET_LINE_CODING:
        memcpy(data, a->coding, sizeof(a->coding));
        p->actual_length = MIN(length, sizeof(a->coding));
        break;
    case ClassOut | SET_CONTROL_LINE:
        dtr = value & 1;
        if (dtr != a->dtr) {
            a->dtr = dtr;
            if (c->opened) {
                c->opened(a, dtr);
            }
        }
        break;
    case ClassOut | SEND_BREAK:
        break;
    default:
        p->status = USB_RET_STALL;
    }
}

static void acm_handle_reset(USBDevice *dev)
{
    UsbAcm *a = USB_ACM(dev);
    UsbAcmClass *c = USB_ACM_GET_CLASS(a);

    a->dtr = false;
    a->wire = a->ready = 0;
    usb_acm_drop(a);
    if (c->bus_reset) {
        c->bus_reset(a);
    }
}

void usb_acm_realize(USBDevice *dev)
{
    UsbAcm *a = USB_ACM(dev);
    static const uint8_t coding[7] = { 0x80, 0x25, 0, 0, 0, 0, 8 };

    usb_desc_init(dev);
    memcpy(a->coding, coding, sizeof(coding));  /* (9600 8N1) */
    a->tx = g_byte_array_new();
    a->in = g_queue_new();
    a->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, acm_run, a);
}

void usb_acm_unrealize(USBDevice *dev)
{
    UsbAcm *a = USB_ACM(dev);

    timer_free(a->timer);
    g_byte_array_free(a->tx, true);
    g_queue_free(a->in);
}

static void usb_acm_class_init(ObjectClass *oc, const void *data)
{
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    uc->unrealize = usb_acm_unrealize;
    uc->handle_reset = acm_handle_reset;
    uc->handle_control = acm_handle_control;
    uc->handle_data = acm_handle_data;
    uc->cancel_packet = acm_cancel_packet;
    uc->handle_attach = usb_desc_attach;
}

static const TypeInfo usb_acm_info = {
    .name = TYPE_USB_ACM,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(UsbAcm),
    .class_size = sizeof(UsbAcmClass),
    .class_init = usb_acm_class_init,
    .abstract = true,
};

static void usb_acm_register_types(void)
{
    type_register_static(&usb_acm_info);
}

type_init(usb_acm_register_types)
