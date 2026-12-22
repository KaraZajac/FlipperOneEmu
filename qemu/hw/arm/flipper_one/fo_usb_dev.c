/*
 * A USB device on the Flipper One's own USB whose controller is an emulated
 * chip's (fo_usb.h): a GPIO module's RP2350, on the GPIO header's USB 2.0
 * (the board hub's port 1, "1.1"), as the RK3576's xHCI sees it
 *
 * QEMU's USB devices answer whole transfers; a chip's controller answers
 * transactions, a packet at a time, as its firmware arms its buffers. This
 * is the host's side of that wire, as usb_host.c is for the computer at the
 * end of the USB-C cable: each transfer the xHCI hands it becomes
 * transactions on the controller, and is done when they are:
 * - a control transfer: SETUP, the data stage in packets of the device's
 *   bMaxPacketSize0 (an IN one ended by a short packet or the length asked
 *   for), the status stage the other way;
 * - a bulk or interrupt one: packets of the endpoint's wMaxPacketSize, an
 *   IN one done at a short packet or a full buffer, an OUT one when all of
 *   it has gone (a zero-length one, one empty packet).
 * They are asynchronous: the firmware takes and gives the packets in its
 * own time, on its own CPU. Like usb-host (a real device passed through) it
 * is a host's device (USB_DEV_FLAG_IS_HOST), so interrupt transfers wait
 * too. SET_ADDRESS, which QEMU's xHCI wants answered at once, is answered
 * at once, and goes to the chip behind it, before what the host asks next:
 * the firmware sees it as from any host. The endpoints' types and sizes,
 * which QEMU's USB core wants, come from the configuration descriptor as
 * the host reads it, at SET_CONFIGURATION (and SET_INTERFACE).
 *
 * It drives the controller a transaction at a time, on a timer of the
 * virtual clock, with usb_host.c's rules: nothing while the chip's CPU has
 * events still to take (10 ms at most), a transaction for as long as it takes
 * on the wire otherwise (usb_wire.c: a packet of 64 bytes, 52 us; 1.2 MB/s at
 * the most), a NAKed one again after 50 us, and an IN endpoint that has
 * nothing looked at less and less often, down to every 2 ms, until the
 * host sends something or the endpoint gives something again. The device
 * is on the bus while its firmware pulls D+ up (fo_usb_dev_pullup()).
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/iov.h"
#include "qemu/log.h"
#include "qemu/queue.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/usb/usb.h"
#include "flipper_one.h"
#include "fo_usb.h"
#include "usb_wire.h"

OBJECT_DECLARE_SIMPLE_TYPE(FoUsbDev, FO_USB_DEV)

#define STEP_NS         20000           /* after a transaction, at least */
#define NAK_NS          50000           /* a NAKed one again */
#define IDLE_MAX_NS     2000000         /* an IN endpoint with nothing */
#define PATIENCE_NS     10000000        /* the most it waits for the CPU */
#define CONF_MAX        1024            /* a configuration descriptor */

enum { C_SETUP, C_DATA, C_STATUS, C_DONE };

typedef struct FoUsbXfer {
    USBPacket *p;               /* NULL: the bridge's own (SET_ADDRESS) */
    int ep;                     /* 0: a control transfer */
    bool in;
    int stage;                  /* a control transfer's */
    uint8_t setup[8];
    uint8_t *data;              /* a control transfer's data */
    uint32_t len, done;
    int64_t backoff, due;
    QTAILQ_ENTRY(FoUsbXfer) next;
} FoUsbXfer;

struct FoUsbDev {
    USBDevice parent_obj;
    const FoUsbDevOps *ops;
    void *opaque;
    QEMUTimer *timer;
    uint8_t addr;               /* the chip's on its wire */
    uint8_t mps0;
    QTAILQ_HEAD(, FoUsbXfer) xfers;
    int64_t waiting;            /* since when the CPU has had events */
    unsigned carried;           /* the last transaction's data, bytes */
    uint8_t conf[CONF_MAX];     /* the configuration descriptor, as read */
    uint32_t conf_len;
};

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void dev_kick(FoUsbDev *d, int64_t at)
{
    if (!timer_pending(d->timer) || timer_expire_time_ns(d->timer) > at) {
        timer_mod(d->timer, at);
    }
}

static void xfer_free(FoUsbDev *d, FoUsbXfer *x)
{
    QTAILQ_REMOVE(&d->xfers, x, next);
    g_free(x);
}

static void xfer_add(FoUsbDev *d, FoUsbXfer *x)
{
    x->backoff = NAK_NS;
    x->due = now_ns();
    QTAILQ_INSERT_TAIL(&d->xfers, x, next);
    dev_kick(d, x->due);
}

/* the host has sent something: what waits on an IN endpoint may come now */
static void ins_wake(FoUsbDev *d, int64_t now)
{
    FoUsbXfer *x;

    QTAILQ_FOREACH(x, &d->xfers, next) {
        if (x->in && x->ep) {
            x->backoff = NAK_NS;
            x->due = MIN(x->due, now + STEP_NS);
        }
    }
}

/* the endpoints a configuration (and its interfaces' alternate settings)
 * has, from its descriptor, for QEMU's USB core */
static void eps_update(FoUsbDev *d)
{
    USBDevice *dev = USB_DEVICE(d);
    int ifnum = -1, alt = 0;

    usb_ep_reset(dev);
    if (!dev->configuration) {
        return;
    }
    for (uint32_t i = 0; i + 2 <= d->conf_len && d->conf[i] >= 2;
         i += d->conf[i]) {
        const uint8_t *desc = d->conf + i;

        if (i + desc[0] > d->conf_len) {
            break;
        }
        if (desc[1] == USB_DT_INTERFACE && desc[0] >= 9) {
            ifnum = desc[2];
            alt = desc[3];
        } else if (desc[1] == USB_DT_ENDPOINT && desc[0] >= 7 &&
                   ifnum >= 0 && ifnum < USB_MAX_INTERFACES &&
                   alt == dev->altsetting[ifnum]) {
            int pid = desc[2] & USB_DIR_IN ? USB_TOKEN_IN : USB_TOKEN_OUT;
            int ep = desc[2] & 0xf;

            if (ep) {
                usb_ep_set_max_packet_size(dev, pid, ep, lduw_le_p(desc + 4));
                usb_ep_set_type(dev, pid, ep, desc[3] & 3);
                usb_ep_set_ifnum(dev, pid, ep, ifnum);
                usb_ep_set_halted(dev, pid, ep, 0);
            }
        }
    }
}

/* a control transfer done: what it did to the device, the host told */
static void ctl_done(FoUsbDev *d, FoUsbXfer *x, int status)
{
    USBDevice *dev = USB_DEVICE(d);
    uint16_t req = x->setup[0] << 8 | x->setup[1];
    uint16_t value = lduw_le_p(x->setup + 2);

    if (status == USB_RET_SUCCESS) {
        switch (req) {
        case DeviceOutRequest | USB_REQ_SET_ADDRESS:
            d->addr = value & 0x7f;
            break;
        case DeviceRequest | USB_REQ_GET_DESCRIPTOR:
            if (value >> 8 == USB_DT_DEVICE && x->done >= 8 &&
                x->data[7] >= 8) {
                d->mps0 = x->data[7];
            } else if (value >> 8 == USB_DT_CONFIG && x->done >= 4 &&
                       x->done >= lduw_le_p(x->data + 2)) {
                d->conf_len = MIN(x->done, CONF_MAX);
                memcpy(d->conf, x->data, d->conf_len);
            }
            break;
        case DeviceOutRequest | USB_REQ_SET_CONFIGURATION:
            dev->configuration = value & 0xff;
            memset(dev->altsetting, 0, sizeof(dev->altsetting));
            eps_update(d);
            break;
        case InterfaceOutRequest | USB_REQ_SET_INTERFACE:
            if (lduw_le_p(x->setup + 4) < USB_MAX_INTERFACES) {
                dev->altsetting[lduw_le_p(x->setup + 4)] = value;
                eps_update(d);
            }
            break;
        }
    }
    if (x->p) {
        x->p->status = status;
        x->p->actual_length = status == USB_RET_SUCCESS ? x->done : 0;
        usb_generic_async_ctrl_complete(dev, x->p);
    }
    xfer_free(d, x);
}

static void data_done(FoUsbDev *d, FoUsbXfer *x, int status)
{
    USBPacket *p = x->p;

    if (!x->in) {
        p->actual_length = x->done;
    }
    p->status = status;
    xfer_free(d, x);
    usb_packet_complete(USB_DEVICE(d), p);
}

static int fo_status(FoUsbResult r)
{
    return r == FO_USB_STALL ? USB_RET_STALL : USB_RET_IOERROR;
}

/* a transaction of a control transfer's; true when the transfer is over */
static bool ctl_step(FoUsbDev *d, FoUsbXfer *x, FoUsbResult *r)
{
    uint8_t buf[FO_USB_MAX_PACKET];
    int len = 0;
    uint32_t n;

    d->carried = 8;                             /* (a SETUP's) */
    switch (x->stage) {
    case C_SETUP:
        *r = d->ops->setup(d->opaque, d->addr, x->setup);
        if (*r == FO_USB_ACK) {
            x->stage = x->len ? C_DATA : C_STATUS;
        }
        break;
    case C_DATA:
        if (x->in) {
            *r = d->ops->in(d->opaque, d->addr, 0, buf, &len);
            d->carried = len;
            if (*r == FO_USB_ACK) {
                n = MIN((uint32_t)len, x->len - x->done);
                memcpy(x->data + x->done, buf, n);
                x->done += n;
                if (len < d->mps0 || x->done >= x->len) {
                    x->stage = C_STATUS;
                }
            }
        } else {
            n = MIN((uint32_t)d->mps0, x->len - x->done);
            d->carried = n;
            *r = d->ops->out(d->opaque, d->addr, 0, x->data + x->done, n);
            if (*r == FO_USB_ACK) {
                x->done += n;
                if (x->done >= x->len) {
                    x->stage = C_STATUS;
                }
            }
        }
        break;
    case C_STATUS:                      /* (the other way, empty) */
        if (x->in) {
            static const uint8_t none[1];

            *r = d->ops->out(d->opaque, d->addr, 0, none, 0);
        } else {
            *r = d->ops->in(d->opaque, d->addr, 0, buf, &len);
        }
        if (*r == FO_USB_ACK) {
            x->stage = C_DONE;
        }
        break;
    }
    if (*r == FO_USB_ACK && x->stage == C_DONE) {
        ctl_done(d, x, USB_RET_SUCCESS);
        return true;
    }
    if (*r == FO_USB_STALL || *r == FO_USB_TIMEOUT) {
        ctl_done(d, x, fo_status(*r));
        return true;
    }
    return false;
}

/* a transaction of a bulk or interrupt transfer's; true when it is over */
static bool data_step(FoUsbDev *d, FoUsbXfer *x, FoUsbResult *r)
{
    USBDevice *dev = USB_DEVICE(d);
    USBPacket *p = x->p;
    int pid = x->in ? USB_TOKEN_IN : USB_TOKEN_OUT;
    uint32_t mps = usb_ep_get(dev, pid, x->ep)->max_packet_size ?: 64;
    uint8_t buf[FO_USB_MAX_PACKET];
    int len = 0;
    uint32_t n;

    mps = MIN(mps, FO_USB_MAX_PACKET);
    if (x->in) {
        *r = d->ops->in(d->opaque, d->addr, x->ep, buf, &len);
        d->carried = len;
        if (*r == FO_USB_ACK) {
            n = MIN((uint32_t)len, (uint32_t)p->iov.size - x->done);
            usb_packet_copy(p, buf, n);
            x->done += n;
            if ((uint32_t)len < mps || x->done >= p->iov.size) {
                data_done(d, x, USB_RET_SUCCESS);
                return true;
            }
        }
    } else {
        n = MIN(mps, (uint32_t)p->iov.size - x->done);
        d->carried = n;
        iov_to_buf(p->iov.iov, p->iov.niov, x->done, buf, n);
        *r = d->ops->out(d->opaque, d->addr, x->ep, buf, n);
        if (*r == FO_USB_ACK) {
            x->done += n;
            if (x->done >= p->iov.size) {
                data_done(d, x, USB_RET_SUCCESS);
                return true;
            }
        }
    }
    if (*r == FO_USB_STALL || *r == FO_USB_TIMEOUT) {
        data_done(d, x, fo_status(*r));
        return true;
    }
    return false;
}

/* the next transaction: the first transfer that is due (a control
 * transfer only when the ones before it are done), then the others in
 * turn */
static void dev_step(void *opaque)
{
    FoUsbDev *d = opaque;
    int64_t now = now_ns(), next = INT64_MAX, step = STEP_NS;
    bool ctl_seen = false;
    FoUsbXfer *x, *pick = NULL;
    FoUsbResult r = FO_USB_NAK;

    if (!d->ops || QTAILQ_EMPTY(&d->xfers)) {
        return;
    }
    if (d->ops->irq_pending(d->opaque)) {       /* (its CPU first) */
        if (!d->waiting) {
            d->waiting = now;
        }
        if (now - d->waiting < PATIENCE_NS) {
            dev_kick(d, now + STEP_NS);
            return;
        }
    }
    d->waiting = 0;
    QTAILQ_FOREACH(x, &d->xfers, next) {
        if (!x->ep) {
            if (ctl_seen) {
                continue;
            }
            ctl_seen = true;
        }
        if (x->due <= now) {
            pick = x;
            break;
        }
        next = MIN(next, x->due);
    }
    if (pick) {
        bool ep0 = !pick->ep, in = pick->in;

        bool over = ep0 ? ctl_step(d, pick, &r) : data_step(d, pick, &r);

        if (r == FO_USB_ACK) {                  /* (its time on the wire) */
            step = MAX(step, usb_wire_full_ns(d->carried));
            step = MAX(step, usb_wire_split(USB_DEVICE(d), now,
                                            d->carried) - now);
        }
        if (!over) {
            if (r == FO_USB_ACK) {
                pick->backoff = NAK_NS;
                pick->due = now + step;
            } else {                            /* (NAKed) */
                pick->due = now + pick->backoff;
                if (in && !ep0) {
                    pick->backoff = MIN(pick->backoff * 2, IDLE_MAX_NS);
                }
            }
            if (!ep0) {                         /* (the others in turn) */
                QTAILQ_REMOVE(&d->xfers, pick, next);
                QTAILQ_INSERT_TAIL(&d->xfers, pick, next);
            }
        }
        if (r == FO_USB_ACK && !in) {
            ins_wake(d, now);
        }
        next = now + step;
    }
    if (!QTAILQ_EMPTY(&d->xfers)) {
        int64_t first = INT64_MAX;

        QTAILQ_FOREACH(x, &d->xfers, next) {
            first = MIN(first, x->due);
        }
        dev_kick(d, MAX(MIN(next, first), now + step));
    }
}

static void fo_usb_dev_handle_control(USBDevice *dev, USBPacket *p,
                                      int request, int value, int index,
                                      int length, uint8_t *data)
{
    FoUsbDev *d = FO_USB_DEV(dev);
    FoUsbXfer *x = g_new0(FoUsbXfer, 1);

    x->setup[0] = request >> 8;
    x->setup[1] = request & 0xff;
    stw_le_p(x->setup + 2, value);
    stw_le_p(x->setup + 4, index);
    stw_le_p(x->setup + 6, length);
    x->in = request & (USB_DIR_IN << 8);
    if (request == (DeviceOutRequest | USB_REQ_SET_ADDRESS)) {
        /* (the xHCI's, answered at once: the chip's, behind it) */
        dev->addr = value;
        x->len = 0;
        xfer_add(d, x);
        p->status = USB_RET_SUCCESS;
        return;
    }
    if (!d->ops) {
        g_free(x);
        p->status = USB_RET_STALL;
        return;
    }
    x->p = p;
    x->data = data;
    x->len = length;
    xfer_add(d, x);
    p->status = USB_RET_ASYNC;
}

static void fo_usb_dev_handle_data(USBDevice *dev, USBPacket *p)
{
    FoUsbDev *d = FO_USB_DEV(dev);
    FoUsbXfer *x;

    if (!d->ops) {
        p->status = USB_RET_STALL;
        return;
    }
    x = g_new0(FoUsbXfer, 1);
    x->p = p;
    x->ep = p->ep->nr;
    x->in = p->pid == USB_TOKEN_IN;
    xfer_add(d, x);
    if (!x->in) {
        ins_wake(d, now_ns());
    }
    p->status = USB_RET_ASYNC;
}

static void fo_usb_dev_cancel_packet(USBDevice *dev, USBPacket *p)
{
    FoUsbDev *d = FO_USB_DEV(dev);
    FoUsbXfer *x, *nx;

    QTAILQ_FOREACH_SAFE(x, &d->xfers, next, nx) {
        if (x->p == p) {
            xfer_free(d, x);
        }
    }
}

/* everything the bridge was doing, forgotten (the host's packets are the
 * host's to cancel) */
static void xfers_drop(FoUsbDev *d)
{
    FoUsbXfer *x, *nx;

    QTAILQ_FOREACH_SAFE(x, &d->xfers, next, nx) {
        if (!x->p) {
            xfer_free(d, x);
        }
    }
}

static void fo_usb_dev_handle_reset(USBDevice *dev)
{
    FoUsbDev *d = FO_USB_DEV(dev);

    xfers_drop(d);
    d->addr = 0;
    d->mps0 = 64;
    d->waiting = 0;
    if (d->ops) {
        d->ops->bus_reset(d->opaque);
    }
}

void fo_usb_dev_pullup(void *opaque, bool on)
{
    FoUsbDev *d = opaque;
    USBDevice *dev = USB_DEVICE(d);
    Error *err = NULL;

    if (on == dev->attached) {
        return;
    }
    if (on) {
        usb_device_attach(dev, &err);
        if (err) {
            error_report_err(err);
        }
        return;
    }
    usb_device_detach(dev);
    xfers_drop(d);
    if (d->ops) {
        d->ops->detach(d->opaque);
    }
}

void fo_usb_dev_connect(DeviceState *dev, const FoUsbDevOps *ops,
                        void *opaque)
{
    FoUsbDev *d = FO_USB_DEV(dev);

    d->ops = ops;
    d->opaque = opaque;
    if (ops && ops->pulled_up(opaque)) {
        fo_usb_dev_pullup(d, true);
    }
}

static void fo_usb_dev_realize(USBDevice *dev, Error **errp)
{
    FoUsbDev *d = FO_USB_DEV(dev);

    dev->speed = USB_SPEED_FULL;
    dev->speedmask = USB_SPEED_MASK_FULL;
    dev->flags |= 1 << USB_DEV_FLAG_IS_HOST;
    dev->auto_attach = false;                   /* (its pull-up's) */
    d->mps0 = 64;
    QTAILQ_INIT(&d->xfers);
    d->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dev_step, d);
}

static void fo_usb_dev_unrealize(USBDevice *dev)
{
    FoUsbDev *d = FO_USB_DEV(dev);
    FoUsbXfer *x, *nx;

    timer_free(d->timer);
    QTAILQ_FOREACH_SAFE(x, &d->xfers, next, nx) {
        xfer_free(d, x);
    }
}

static void fo_usb_dev_class_init(ObjectClass *oc, const void *data)
{
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    uc->product_desc = "Flipper One module (a chip's USB)";
    uc->realize = fo_usb_dev_realize;
    uc->unrealize = fo_usb_dev_unrealize;
    uc->handle_reset = fo_usb_dev_handle_reset;
    uc->handle_control = fo_usb_dev_handle_control;
    uc->handle_data = fo_usb_dev_handle_data;
    uc->cancel_packet = fo_usb_dev_cancel_packet;
}

static const TypeInfo fo_usb_dev_info = {
    .name = TYPE_FO_USB_DEV,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(FoUsbDev),
    .class_init = fo_usb_dev_class_init,
};

static void fo_usb_dev_register_types(void)
{
    type_register_static(&fo_usb_dev_info);
}

type_init(fo_usb_dev_register_types)
