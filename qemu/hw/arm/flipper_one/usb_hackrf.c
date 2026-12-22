/*
 * A HackRF Pro on USB: Great Scott Gadgets' software-defined radio
 *
 * What a computer sees of one that runs their firmware 2026.01.3 (its USB
 * API 1.10): 1d50:6089 at high speed, vendor requests on endpoint 0 that
 * tune it, set its rate, filter and gains and start it, and its samples, I
 * and Q in turn, 8 bits signed, on IN 0x81 (receiving) or OUT 0x02
 * (sending). libhackrf and what uses it (hackrf_info, hackrf_transfer,
 * hackrf_sweep, SoapySDR, GNU Radio) work with it unchanged.
 *
 * Receiving, it hears the scene its owner is in (rf_scene.c), at its tuned
 * frequency, 100 kHz to 7.25 GHz, through its filter and its gains; sending,
 * its samples go to a file ("tx") or nowhere. It does one or the other, as
 * the radio does. Its samples come at their rate, 200 kHz to 21.8 MHz: two
 * bytes each, 40 MB/s at 20 million a second, and take their time on the USB
 * 2.0 bus (usb_wire.c), which carries 53 MB/s at the very most and which the
 * port's other devices share.
 *
 * The radio has 64 KB of buffer: 1.6 ms at 20 MSps. A computer that comes
 * later than that loses samples. An emulated one often does, where a real
 * one would not, so here its clock waits for the computer instead: no
 * samples lost, their time slower. With "lossy" on they are lost, and
 * counted as the firmware counts them (its M0 state: hackrf_transfer -B,
 * hackrf_debug -S). QEMU's log says how a stream went. What it hears is made
 * on a thread of its own, a few blocks ahead: at 20 MSps the scene takes most
 * of a PC's core, which QEMU's main thread, and every device with it, would
 * miss.
 *
 * Not modelled: its flash and firmware updates, its FPGA's other sample
 * formats, the triggers, Opera Cake, the registers of its chips.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/lockable.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"
#include "rf_scene.h"
#include "usb_wire.h"

#define TYPE_USB_HACKRF "usb-hackrf"
OBJECT_DECLARE_SIMPLE_TYPE(UsbHackrf, USB_HACKRF)

#define EP_IN           1
#define EP_OUT          2

#define BLOCK           16384           /* the firmware's USB transfers */
#define SAMPLES         (BLOCK / 2)
#define BUFFER          65536           /* its two, of 32 KB each */
#define PART            (16 * BLOCK)    /* what it gives or takes at once */
#define AHEAD           32              /* blocks made ahead: two of those */
#define RATE_MIN        200e3           /* its processor's part's limits */
#define RATE_MAX        21.8e6

/* its receiver, about: the ADC full at -50 dBm with 60 dB of gain, noise
 * that shows in the last bit from there on */
#define LEVEL           (-10.0)
#define NOISE_FIGURE    11.0
#define NOISE_FIGURE_AMP 7.0
#define AMP_GAIN        14.0
#define LO_LEAK         (-95.0)         /* (its FPGA takes DC out) */
#define ADC_NOISE       0.8             /* its own, of 128 */

/* the vendor requests */
enum {
    REQ_MODE = 1, REQ_RATE = 6, REQ_FILTER = 7, REQ_BOARD_ID = 14,
    REQ_VERSION = 15, REQ_FREQ = 16, REQ_AMP = 17, REQ_SERIAL = 18,
    REQ_LNA = 19, REQ_VGA = 20, REQ_TXVGA = 21, REQ_BIAS = 23,
    REQ_FREQ_EXPLICIT = 24, REQ_SWEEP = 26, REQ_OPERACAKES = 27,
    REQ_SYNC = 29, REQ_RESET = 30, REQ_CLKOUT = 32, REQ_UI = 37,
    REQ_M0_STATE = 41, REQ_TX_LIMIT = 42, REQ_RX_LIMIT = 43,
    REQ_CLKIN = 44, REQ_BOARD_REV = 45, REQ_PLATFORM = 46, REQ_LEDS = 47,
    REQ_BIAS_OPTS = 48, REQ_P2 = 51, REQ_P1 = 52, REQ_NARROW = 53,
    REQ_BITSTREAM = 54, REQ_CLKIN_CTRL = 55, REQ_SELFTEST = 56,
};

#define BOARD_PRO       5
#define REV_1_2         11
#define REV_GSG         0x80            /* made by Great Scott Gadgets */
#define PLATFORM_PRO    (1 << 4)

/* REQ_MODE's */
enum { MODE_OFF, MODE_RX, MODE_TX, MODE_SWEEP = 5 };

#define RANGES_MAX      10

/* a sweep: from range to range, by its steps */
typedef struct Sweep {
    uint16_t ranges[RANGES_MAX][2];     /* MHz */
    int n_ranges, range;
    uint32_t dwell, dwelt, step, offset;
    bool interleaved, odd;
    uint64_t hz;
} Sweep;

/* the blocks it receives, made by a thread; all of it under @lock but the
 * scene and @iq, which are the thread's */
typedef struct Maker {
    QemuThread thread;
    QemuMutex lock;
    QemuCond wanted;
    bool quit;
    bool on, sweeping;
    bool start;                         /* a new capture: the scene's too */
    unsigned job;                       /* what follows goes for this one */
    RfRx rx;
    Sweep sweep;
    int64_t ps;                         /* the next block's time */
    uint8_t ring[AHEAD][BLOCK];
    unsigned first, n;
    RfScene *scene;
    float iq[2 * SAMPLES];
} Maker;

enum { STR_MANUFACTURER = 1, STR_PRODUCT, STR_CONFIG, STR_SERIAL };

struct UsbHackrf {
    USBDevice parent_obj;
    /* properties */
    char *scene_file, *tx_file, *speed_text;
    bool lossy, gsg;
    double speed;                       /* its clock, real time's share */

    Maker maker;
    FILE *tx;
    /* as it is set */
    double freq, rate, width;           /* Hz; the filter: 0, by the rate */
    unsigned lna, vga, txvga;
    bool amp;
    uint32_t limit[2];                  /* shortfalls it bears (0: any) */

    /* the stream: byte @moved of it is its next, which its clock gets to at
     * t0 + moved / bytes a second */
    int mode;
    USBPacket *in, *out;                /* the host's read, its write */
    int64_t t0;
    uint64_t moved;
    UsbWireTurn wire;                   /* its last part on the bus */
    bool playing;                       /* (sending: its buffer was full) */
    int64_t scene_ps;                   /* the scene's time at @moved 0 */
    QEMUTimer *timer;
    uint8_t block[BLOCK];
    Sweep sweep;

    /* how it went */
    int64_t started, bus_used;
    uint64_t total;
    uint32_t shortfalls, longest;
    int64_t held;
    QEMUTimer *back;                    /* on the bus again after a reset */
};

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* its bytes a second on USB, by its clock: a sweep gives every other block
 * (the first after each tuning is thrown away) */
static double byte_rate(UsbHackrf *h)
{
    return h->rate * 2 * h->speed / (h->mode == MODE_SWEEP ? 2 : 1);
}

static int64_t clock_at(UsbHackrf *h, uint64_t bytes)
{
    return h->t0 + (int64_t)(bytes / byte_rate(h) * 1e9);
}

/* ------------------------------------------------------- its samples */

/* the scene's time at the stream's next block */
static int64_t scene_time(UsbHackrf *h)
{
    return h->scene_ps + (int64_t)(QEMU_ALIGN_UP(h->moved, BLOCK) / 2) *
           llround(1e12 / h->rate);
}

static void sweep_next(Sweep *w)
{
    uint64_t end = w->ranges[w->range][1] * 1000000ull;

    if (++w->dwelt < w->dwell) {
        return;
    }
    w->dwelt = 0;
    if (!(w->interleaved && w->odd) && w->hz + w->step >= end) {
        w->range = (w->range + 1) % w->n_ranges;
        w->hz = w->ranges[w->range][0] * 1000000ull;
    } else if (w->interleaved) {
        w->hz += w->odd ? w->step / 4 : 3 * (uint64_t)w->step / 4;
    } else {
        w->hz += w->step;
    }
    w->odd = !w->odd;
}

/* the maker: a block after the other, as long as there is room */
static void *maker_run(void *opaque)
{
    Maker *m = opaque;

    qemu_mutex_lock(&m->lock);
    while (!m->quit) {
        unsigned job = m->job;
        bool start = m->start, sweeping = m->sweeping;
        uint64_t hz = m->sweep.hz;
        int64_t ps = m->ps;
        RfRx rx = m->rx;
        uint8_t b[BLOCK];

        if (!m->on || m->n == AHEAD) {
            qemu_cond_wait(&m->wanted, &m->lock);
            continue;
        }
        m->start = false;
        if (sweeping) {
            rx.centre = hz + m->sweep.offset;
        }
        qemu_mutex_unlock(&m->lock);
        if (start) {
            rf_scene_start(m->scene, rx.rate, ps);
        }
        rf_scene_read(m->scene, &rx, ps, m->iq, SAMPLES);
        for (int i = 0; i < BLOCK; i++) {       /* (rounded, clipped) */
            float v = m->iq[i] + 128.5f;

            b[i] = (int)(v < 0 ? 0 : v > 255 ? 255 : v) - 128;
        }
        if (sweeping) {
            b[0] = b[1] = 0x7f;
            stq_le_p(b + 2, hz);
        }
        qemu_mutex_lock(&m->lock);
        if (job != m->job) {
            continue;                           /* (it has moved on) */
        }
        memcpy(m->ring[(m->first + m->n) % AHEAD], b, BLOCK);
        if (sweeping) {
            sweep_next(&m->sweep);
        }
        m->ps += SAMPLES * llround(1e12 / rx.rate);
        m->n++;
    }
    qemu_mutex_unlock(&m->lock);
    return NULL;
}

/* the receiver as it is set now, from the stream's next block on: what was
 * made ahead goes */
static void maker_set(UsbHackrf *h, bool start)
{
    Maker *m = &h->maker;

    qemu_mutex_lock(&m->lock);
    m->job++;
    m->n = 0;
    m->on = h->mode == MODE_RX || h->mode == MODE_SWEEP;
    m->sweeping = h->mode == MODE_SWEEP;
    m->start |= start;
    m->rx = (RfRx){
        .centre = h->freq, .rate = h->rate,
        .width = h->width ? h->width : 0.75 * h->rate,
        .gain = (h->amp ? AMP_GAIN : 0) + h->lna + h->vga,
        .full = 128, .level = LEVEL,
        .noise_figure = h->amp ? NOISE_FIGURE_AMP : NOISE_FIGURE,
        .adc_noise = ADC_NOISE, .leak = LO_LEAK,
    };
    if (start) {
        m->sweep = h->sweep;
    }
    m->ps = scene_time(h);
    qemu_cond_signal(&m->wanted);
    qemu_mutex_unlock(&m->lock);
}

/* the next block it receives, if @blocks are made */
static bool receive_ready(UsbHackrf *h, unsigned blocks)
{
    QEMU_LOCK_GUARD(&h->maker.lock);
    return h->maker.n >= blocks;
}

static void receive(UsbHackrf *h)
{
    Maker *m = &h->maker;

    qemu_mutex_lock(&m->lock);
    memcpy(h->block, m->ring[m->first], BLOCK);
    m->first = (m->first + 1) % AHEAD;
    m->n--;
    qemu_cond_signal(&m->wanted);
    qemu_mutex_unlock(&m->lock);
}

/* the host was @bytes late for its buffer: they are lost, or its clock had
 * waited */
static void shortfall(UsbHackrf *h, uint64_t bytes)
{
    int64_t ns = bytes / byte_rate(h) * 1e9;

    bytes &= ~1ull;
    if (!h->lossy) {
        h->held += ns;
        h->t0 += ns;
        return;
    }
    h->shortfalls++;
    h->longest = MAX(h->longest, bytes);
    if (h->mode == MODE_TX) {
        h->t0 += ns;                            /* (it sent nothing) */
    } else {
        h->moved += QEMU_ALIGN_UP(bytes, BLOCK);    /* (whole blocks) */
        maker_set(h, false);
    }
}

/* when the next @n bytes are over: once the radio has them, or room for them,
 * and the bus has carried them */
static int64_t part_due(UsbHackrf *h, unsigned n)
{
    int64_t ready = 0;

    if (h->mode != MODE_TX) {
        ready = clock_at(h, h->moved + n);
    } else {
        if (!h->playing && h->moved + n >= BUFFER / 2) {
            h->playing = true;                  /* (its first buffer full) */
            h->t0 = usb_wire_high_due(USB_DEVICE(h), &h->wire,
                                      BUFFER / 2 - h->moved);
        }
        if (h->playing && h->moved + n > BUFFER) {
            ready = clock_at(h, h->moved + n - BUFFER);
        }
    }
    return MAX(ready, usb_wire_high_due(USB_DEVICE(h), &h->wire, n));
}

static void part_in(UsbHackrf *h, USBPacket *p, unsigned n)
{
    while (n) {
        unsigned at = h->moved % BLOCK, k = MIN(BLOCK - at, n);

        if (!at) {
            receive(h);
        }
        usb_packet_copy(p, h->block + at, k);
        h->moved += k;
        n -= k;
    }
}

static void part_out(UsbHackrf *h, USBPacket *p, unsigned n)
{
    while (n) {
        unsigned k = MIN(BLOCK, n);

        usb_packet_copy(p, h->block, k);
        if (h->tx && fwrite(h->block, 1, k, h->tx) != k) {
            qemu_log("hackrf: tx: %s\n", strerror(errno));
            fclose(h->tx);
            h->tx = NULL;
        }
        h->moved += k;
        n -= k;
    }
}

/* the stream goes on, as far as it is by now */
static void run(UsbHackrf *h)
{
    USBDevice *dev = USB_DEVICE(h);
    int64_t now = now_ns();

    while (h->mode != MODE_OFF) {
        USBPacket **q = h->mode == MODE_TX ? &h->out : &h->in, *p = *q;
        unsigned n = p ? MIN(p->iov.size - p->actual_length, PART) : 0;
        int64_t due;

        if (!p) {
            return;                             /* (it waits for the host) */
        }
        due = part_due(h, n);
        if (due <= now && h->mode != MODE_TX &&
            !receive_ready(h, (h->moved % BLOCK + n - 1) / BLOCK +
                           !(h->moved % BLOCK))) {
            due = now + 200000;                 /* (still being made) */
        }
        if (due > now) {
            timer_mod(h->timer, due);
            return;
        }
        usb_wire_high_done(dev, &h->wire, due, n);
        h->total += n;
        if (h->mode != MODE_TX) {
            part_in(h, p, n);
        } else {
            part_out(h, p, n);
        }
        if (p->actual_length == p->iov.size) {
            *q = NULL;
            p->status = USB_RET_SUCCESS;
            usb_packet_complete(dev, p);        /* (the next may come) */
        }
    }
}

static void hackrf_timer(void *opaque)
{
    run(opaque);
}

static void hackrf_handle_data(USBDevice *dev, USBPacket *p)
{
    UsbHackrf *h = USB_HACKRF(dev);
    bool in = p->pid == USB_TOKEN_IN;
    USBPacket **q = in ? &h->in : &h->out;

    if (p->ep->nr != (in ? EP_IN : EP_OUT) || *q) {
        p->status = USB_RET_STALL;
        return;
    }
    if (!p->iov.size) {
        p->status = USB_RET_SUCCESS;
        return;
    }
    p->status = USB_RET_ASYNC;
    *q = p;
    if (h->mode != MODE_OFF && in == (h->mode != MODE_TX)) {
        /* how far its clock is, against what its buffer bears */
        double got = (now_ns() - h->t0) / 1e9 * byte_rate(h);

        if (in && got > h->moved + BUFFER) {
            shortfall(h, got - h->moved - BUFFER);
        } else if (!in && h->playing && got > h->moved) {
            shortfall(h, got - h->moved);
        }
        usb_wire_high_from(dev, &h->wire, now_ns() - 1000000);
        timer_mod(h->timer, now_ns());
    }
}

static void hackrf_cancel_packet(USBDevice *dev, USBPacket *p)
{
    UsbHackrf *h = USB_HACKRF(dev);

    if (h->in == p) {
        h->in = NULL;
    }
    if (h->out == p) {
        h->out = NULL;
    }
}

/* ------------------------------------------------------- its requests */

static void stream_from_here(UsbHackrf *h)
{
    h->scene_ps = h->rate ? scene_time(h) : 0;
    h->t0 = now_ns();
    usb_wire_high_from(USB_DEVICE(h), &h->wire, h->t0);
    h->moved = 0;
    h->playing = false;
}

static void set_mode(UsbHackrf *h, int mode)
{
    static const char *const what[] = {
        [MODE_RX] = "received", [MODE_TX] = "sent", [MODE_SWEEP] = "swept",
    };

    if (h->mode != MODE_OFF && h->total) {
        double s = (now_ns() - h->started) / 1e9;
        g_autofree char *late = NULL;

        if (h->lossy) {
            late = g_strdup_printf(", %u shortfalls, %u bytes the longest",
                                   h->shortfalls, h->longest);
        } else if (h->held > 1000000) {
            late = g_strdup_printf(", its clock %.2f s behind for the "
                                   "computer", h->held / 1e9);
        }
        qemu_log("hackrf: %s %.1f MB in %.2f s at %g MSps: %.1f MB/s, the "
                 "USB 2.0 bus %.0f %% in use%s\n", what[h->mode],
                 h->total / 1e6, s, h->rate / 1e6, h->total / 1e6 / s,
                 (usb_wire_used(USB_DEVICE(h)) - h->bus_used) / s / 1e7,
                 late ?: "");
    }
    if (h->tx) {
        fflush(h->tx);
    }
    timer_del(h->timer);
    h->mode = mode;
    stream_from_here(h);
    if (mode == MODE_OFF) {                     /* (its counts stay) */
        maker_set(h, false);
        return;
    }
    h->started = now_ns();
    h->bus_used = usb_wire_used(USB_DEVICE(h));
    h->total = 0;
    h->held = 0;
    h->shortfalls = h->longest = 0;
    h->sweep.dwelt = 0;
    h->sweep.odd = true;
    h->sweep.range = 0;
    h->sweep.hz = h->sweep.ranges[0][0] * 1000000ull;
    maker_set(h, true);
    timer_mod(h->timer, now_ns());
}

/* the firmware's record of its sampling processor: the mode asked for and
 * the one it is in, what it and its other half counted, the shortfalls */
static int m0_state(UsbHackrf *h, uint8_t *data)
{
    uint32_t mode = h->mode == MODE_OFF ? 0 : h->mode == MODE_TX ?
                    (h->playing ? 4 : 3) : 2;
    uint32_t v[10] = {
        mode, mode, h->total, h->total, h->shortfalls, h->longest,
        h->limit[h->mode != MODE_TX],
    };

    for (int i = 0; i < 10; i++) {
        stl_le_p(data + 4 * i, v[i]);
    }
    return sizeof(v);
}

static int request_in(UsbHackrf *h, int req, int value, int index,
                      uint8_t *data)
{
    static const char version[] = "2026.01.3";
    static const char report[] =
        "Mixer: RFFC5072, ID: 1, Rev: 2, Locks: 11111 (PASS)\n"
        "Clock: Si5351, Rev: 1, readback: OK\n"
        "Transceiver: MAX2831, RSSI mux test: PASS\n"
        "FPGA configuration: PASS\nFPGA SPI: PASS\nSGPIO RX test: PASS\n"
        "Loopback test: PASS\n";

    switch (req) {
    case REQ_BOARD_ID:
        data[0] = BOARD_PRO;
        return 1;
    case REQ_VERSION:
        memcpy(data, version, sizeof(version) - 1);
        return sizeof(version) - 1;
    case REQ_SERIAL: {                          /* an LPC4330's part ID, */
        const char *s = usb_desc_get_string(USB_DEVICE(h), STR_SERIAL);

        stl_le_p(data, 0xa0000a30);
        stl_le_p(data + 4, 0x00000000);
        for (int i = 0; i < 4; i++) {           /* its serial number */
            char part[9] = { 0 };

            memcpy(part, s + 8 * i, 8);
            stl_le_p(data + 8 + 4 * i, strtoul(part, NULL, 16));
        }
        return 24;
    }
    case REQ_LNA:                               /* (these answer: done) */
        h->lna = MIN(index, 40) & ~7;
        maker_set(h, false);
        data[0] = 1;
        return 1;
    case REQ_VGA:
        h->vga = MIN(index, 62) & ~1;
        maker_set(h, false);
        data[0] = 1;
        return 1;
    case REQ_TXVGA:
        h->txvga = MIN(index, 47);
        data[0] = 1;
        return 1;
    case REQ_OPERACAKES:                        /* none on it */
        memset(data, 0xff, 8);
        return 8;
    case REQ_M0_STATE:
        return m0_state(h, data);
    case REQ_CLKIN:                             /* no outside clock */
        data[0] = 0;
        return 1;
    case REQ_BOARD_REV:
        data[0] = REV_1_2 | (h->gsg ? REV_GSG : 0);
        return 1;
    case REQ_PLATFORM:
        stl_be_p(data, PLATFORM_PRO);
        return 4;
    case REQ_SELFTEST:
        memset(data, 0, 512);
        data[0] = 1;                            /* passed */
        memcpy(data + 1, report, sizeof(report));
        return 512;
    }
    return -1;
}

static int request_out(UsbHackrf *h, int req, int value, int index,
                       const uint8_t *data, int len)
{
    switch (req) {
    case REQ_MODE:
        if (value != MODE_OFF && value != MODE_RX && value != MODE_TX &&
            !(value == MODE_SWEEP && h->sweep.n_ranges)) {
            return -1;
        }
        set_mode(h, value);
        return 0;
    case REQ_RATE:
        if (len < 8) {
            return -1;
        }
        stream_from_here(h);
        h->rate = (double)ldl_le_p(data) / MAX(ldl_le_p(data + 4), 1);
        h->rate = MIN(MAX(h->rate, RATE_MIN), RATE_MAX);
        maker_set(h, false);
        return 0;
    case REQ_FILTER:
        h->width = (uint32_t)index << 16 | value;
        maker_set(h, false);
        return 0;
    case REQ_FREQ:
        if (len < 8) {
            return -1;
        }
        h->freq = ldl_le_p(data) * 1e6 + ldl_le_p(data + 4);
        maker_set(h, false);
        return 0;
    case REQ_FREQ_EXPLICIT: {                   /* its IF, its LO, a path */
        double ifreq, lo;

        if (len < 17) {
            return -1;
        }
        ifreq = ldq_le_p(data);
        lo = ldq_le_p(data + 8);
        h->freq = data[16] == 1 ? fabs(ifreq - lo) :    /* low pass */
                  data[16] == 2 ? ifreq + lo : ifreq;   /* high; bypass */
        maker_set(h, false);
        return 0;
    }
    case REQ_AMP:
        h->amp = value;
        maker_set(h, false);
        return 0;
    case REQ_SWEEP: {                           /* its ranges (the blocks to
                                                   stay for in the value) */
        int n = (len - 9) / 4;
        uint32_t bytes = (uint32_t)index << 16 | value;

        if (n < 1 || n > RANGES_MAX || bytes < BLOCK || !ldl_le_p(data) ||
            data[8] > 1) {
            return -1;
        }
        h->sweep.dwell = bytes / BLOCK;
        h->sweep.step = ldl_le_p(data);
        h->sweep.offset = ldl_le_p(data + 4);
        h->sweep.interleaved = data[8];
        for (int i = 0; i < n; i++) {
            h->sweep.ranges[i][0] = lduw_le_p(data + 9 + 4 * i);
            h->sweep.ranges[i][1] = lduw_le_p(data + 11 + 4 * i);
        }
        h->sweep.n_ranges = n;
        return 0;
    }
    case REQ_TX_LIMIT:
    case REQ_RX_LIMIT:
        h->limit[req == REQ_RX_LIMIT] = (uint32_t)index << 16 | value;
        return 0;
    case REQ_RESET:                             /* off the bus, and back */
        timer_mod(h->back, now_ns() + 100000000);
        return 0;
    case REQ_BIAS:
    case REQ_BIAS_OPTS:
    case REQ_SYNC:
    case REQ_CLKOUT:
    case REQ_UI:
    case REQ_LEDS:
    case REQ_P1:
    case REQ_P2:
    case REQ_NARROW:
    case REQ_CLKIN_CTRL:
        return 0;                               /* (nothing to see of it) */
    }
    return -1;
}

static void hackrf_handle_control(USBDevice *dev, USBPacket *p, int request,
                                  int value, int index, int length,
                                  uint8_t *data)
{
    UsbHackrf *h = USB_HACKRF(dev);
    int n = -1;

    if (usb_desc_handle_control(dev, p, request, value, index, length,
                                data) >= 0) {
        return;
    }
    if ((request & 0xff00) == VendorDeviceRequest) {
        n = request_in(h, request & 0xff, value, index, data);
    } else if ((request & 0xff00) == VendorDeviceOutRequest) {
        n = request_out(h, request & 0xff, value, index, data, length);
    }
    if (n < 0) {
        qemu_log_mask(LOG_UNIMP, "hackrf: request %u (%04x, %04x), %d "
                      "bytes: not modelled\n", request & 0xff, value, index,
                      length);
        p->status = USB_RET_STALL;
    } else {
        p->actual_length = MIN(n, length);
    }
}

static void hackrf_handle_reset(USBDevice *dev)
{
    UsbHackrf *h = USB_HACKRF(dev);

    if (h->mode != MODE_OFF) {
        set_mode(h, MODE_OFF);
    }
}

/* its power gone: as it starts */
static void hackrf_power_reset(DeviceState *dev)
{
    UsbHackrf *h = USB_HACKRF(dev);

    set_mode(h, MODE_OFF);
    timer_del(h->back);
    h->freq = 100e6;
    h->rate = 10e6;
    h->width = 0;
    h->lna = 16;
    h->vga = 20;
    h->txvga = 0;
    h->amp = false;
    h->limit[0] = h->limit[1] = 0;
    h->total = 0;
    h->shortfalls = h->longest = 0;
}

static void hackrf_back(void *opaque)
{
    UsbHackrf *h = opaque;
    USBDevice *dev = USB_DEVICE(h);

    if (dev->attached) {
        usb_device_detach(dev);
        timer_mod(h->back, now_ns() + 700000000);
    } else {
        usb_device_attach(dev, &error_abort);
    }
}

/* ------------------------------------------------------- the device */

static const USBDescStrings hackrf_strings = {
    [STR_MANUFACTURER] = "Great Scott Gadgets",
    [STR_PRODUCT] = "HackRF Pro",
    [STR_CONFIG] = "Transceiver",
    [STR_SERIAL] = "0000000000000000f11bbe40e0e0e0e0",
};

#define HACKRF_DEVICE(mps) {                                                \
    .bcdUSB = 0x0200,                                                       \
    .bMaxPacketSize0 = 64, .bNumConfigurations = 1,                         \
    .confs = (USBDescConfig[]) { {                                          \
        .bNumInterfaces = 1, .bConfigurationValue = 1,                      \
        .iConfiguration = STR_CONFIG,                                       \
        .bmAttributes = USB_CFG_ATT_ONE, .bMaxPower = 250,                  \
        .nif = 1,                                                           \
        .ifs = (USBDescIface[]) { {                                         \
            .bInterfaceNumber = 0, .bNumEndpoints = 2,                      \
            .bInterfaceClass = USB_CLASS_VENDOR_SPEC,                       \
            .bInterfaceSubClass = 0xff, .bInterfaceProtocol = 0xff,         \
            .eps = (USBDescEndpoint[]) { {                                  \
                .bEndpointAddress = USB_DIR_IN | EP_IN,                     \
                .bmAttributes = USB_ENDPOINT_XFER_BULK,                     \
                .wMaxPacketSize = (mps),                                    \
            }, {                                                            \
                .bEndpointAddress = USB_DIR_OUT | EP_OUT,                   \
                .bmAttributes = USB_ENDPOINT_XFER_BULK,                     \
                .wMaxPacketSize = (mps),                                    \
            } },                                                            \
        } },                                                                \
    } } }

static const USBDescDevice hackrf_full = HACKRF_DEVICE(64);
static const USBDescDevice hackrf_high = HACKRF_DEVICE(512);

static const USBDesc hackrf_desc = {
    .id = {
        .idVendor = 0x1d50, .idProduct = 0x6089, .bcdDevice = 0x0110,
        .iManufacturer = STR_MANUFACTURER, .iProduct = STR_PRODUCT,
        .iSerialNumber = STR_SERIAL,
    },
    .full = &hackrf_full,
    .high = &hackrf_high,
    .str = hackrf_strings,
};

static void hackrf_realize(USBDevice *dev, Error **errp)
{
    UsbHackrf *h = USB_HACKRF(dev);
    RfScene *scene;

    h->speed = 1;
    if (h->speed_text) {
        char *end;

        h->speed = g_ascii_strtod(h->speed_text, &end);
        if (*end || !(h->speed > 0 && h->speed <= 1)) {
            error_setg(errp, "speed: more than 0, at most 1");
            return;
        }
    }
    if (dev->serial && (strlen(dev->serial) != 32 ||
                        strspn(dev->serial, "0123456789abcdef") != 32)) {
        error_setg(errp, "serial: 32 hex digits, as a HackRF's");
        return;
    }
    scene = rf_scene_new();
    if (!h->scene_file) {
        rf_scene_builtin(scene);
    } else if (!rf_scene_load(scene, h->scene_file, errp)) {
        return;
    }
    if (h->tx_file) {
        h->tx = fopen(h->tx_file, "wb");
        if (!h->tx) {
            error_setg_errno(errp, errno, "tx: %s", h->tx_file);
            return;
        }
    }
    usb_desc_init(dev);
    usb_desc_set_string(dev, STR_SERIAL, dev->serial ?:
                        hackrf_strings[STR_SERIAL]);
    h->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hackrf_timer, h);
    h->back = timer_new_ns(QEMU_CLOCK_VIRTUAL, hackrf_back, h);
    h->rate = 10e6;
    h->maker.scene = scene;
    qemu_mutex_init(&h->maker.lock);
    qemu_cond_init(&h->maker.wanted);
    qemu_thread_create(&h->maker.thread, "hackrf-scene", maker_run,
                       &h->maker, QEMU_THREAD_JOINABLE);
}

static void hackrf_unrealize(USBDevice *dev)
{
    UsbHackrf *h = USB_HACKRF(dev);

    qemu_mutex_lock(&h->maker.lock);
    h->maker.quit = true;
    qemu_cond_signal(&h->maker.wanted);
    qemu_mutex_unlock(&h->maker.lock);
    qemu_thread_join(&h->maker.thread);
    timer_free(h->timer);
    timer_free(h->back);
    if (h->tx) {
        fclose(h->tx);
    }
}

static const Property hackrf_properties[] = {
    DEFINE_PROP_STRING("scene", UsbHackrf, scene_file),
    DEFINE_PROP_STRING("tx", UsbHackrf, tx_file),
    DEFINE_PROP_STRING("speed", UsbHackrf, speed_text),
    DEFINE_PROP_BOOL("lossy", UsbHackrf, lossy, false),
    DEFINE_PROP_BOOL("gsg", UsbHackrf, gsg, true),
};

static void hackrf_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    dc->desc = "HackRF Pro software-defined radio";
    uc->product_desc = "HackRF Pro";
    uc->usb_desc = &hackrf_desc;
    uc->realize = hackrf_realize;
    uc->unrealize = hackrf_unrealize;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = hackrf_handle_reset;
    uc->handle_control = hackrf_handle_control;
    uc->handle_data = hackrf_handle_data;
    uc->cancel_packet = hackrf_cancel_packet;
    device_class_set_props(dc, hackrf_properties);
    device_class_set_legacy_reset(dc, hackrf_power_reset);
}

static const TypeInfo hackrf_info = {
    .name = TYPE_USB_HACKRF,
    .parent = TYPE_USB_DEVICE,
    .instance_size = sizeof(UsbHackrf),
    .class_init = hackrf_class_init,
};

static void hackrf_register_types(void)
{
    type_register_static(&hackrf_info);
}

type_init(hackrf_register_types)
