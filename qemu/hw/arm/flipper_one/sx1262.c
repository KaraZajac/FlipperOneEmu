/*
 * A Semtech SX1262, LoRa (and its FSK's registers), on SPI: the LoRa
 * module's radio, as RadioLib (Meshtastic's, MeshCore's) drives it
 *
 * Its commands as the datasheet has them, a byte at a time while NSS is
 * low, carried out when it goes high: the status byte on MISO (the chip's
 * mode, and its command status: 1, nothing to say), and what a read command
 * reads after its NOP. Its 256-byte buffer (WriteBuffer, ReadBuffer, the
 * TX and RX base addresses), its registers (WriteRegister, ReadRegister:
 * the version string RadioLib looks for, "SX1261 V2D 2D02" (an SX1262
 * says so), its random number generator, the rest as written), the
 * modulation and packet parameters, the frequency (SetRfFrequency, its
 * word of 32 MHz / 2^25 Hz), the IRQ status and masks, DIO1 the IRQs its
 * mask lets out, BUSY high a while after each command (after a reset, 3.5
 * ms; a calibration, as long as the chip's).
 *
 * The air (its "air" chardev: scripts/lora_air.py, its other end, a mesh
 * of nodes; or another emulated Flipper's radio through it): a JSON line a
 * packet, each way. What it sends (SetTx) goes as {"tx": {...}} with its
 * time on air's parameters, and TxDone comes when the time on air (from
 * the spreading factor, bandwidth, coding rate, preamble, header, CRC and
 * length, as Semtech's formula has it) has gone by. What comes as
 * {"rx": {...}} is heard if the radio is receiving on its frequency (to a
 * quarter of its bandwidth), spreading factor, bandwidth, sync word and IQ
 * polarity: the channel busy (RSSI, CAD) for its time on air, its preamble
 * and header found, then RxDone with the payload in the buffer, its RSSI
 * and SNR in the packet status; a single receive ends there, a continuous
 * one goes on. SetRx's timeout, CAD (activity found if a packet is on the
 * air), standby and sleep as the chip's. Without the air, it sends into
 * nothing and hears nothing, its noise floor -118 dBm.
 *
 * What comes while it is not receiving is lost, but where a CPU as quick
 * as the device's would have had it receiving in time:
 * - one whose preamble still has the symbols a radio locks on when it comes
 *   to receive is heard, as on the chip;
 * - one that came once the radio was done (it sent, received, looked for
 *   activity, ran out of time) and before its CPU had it receiving again is
 *   kept until then, for 30 s: a few ms on the device, a second here and,
 *   on a PC with more to run than CPUs, several, just when an ack comes;
 *   so is one it received whole meanwhile, still in its continuous receive,
 *   and that its CPU has not read as it starts the next one;
 * - so is, for a second, one that comes while it stands by or sleeps, or
 *   that it had just begun to hear as it went to sleep: Meshtastic resets
 *   its AGC by a nap now and then, a few ms again.
 * What comes while it sends is lost.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qemu/guest-random.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qobject.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/ssi/ssi.h"
#include "chardev/char-fe.h"
#include "flipper_one.h"

OBJECT_DECLARE_SIMPLE_TYPE(SX1262State, SX1262)

#define SX_BUF          256
#define SX_REGS         0x1000
#define SX_CMD_MAX      (4 + SX_BUF)
#define AIR_LINE_MAX    2048
#define NOISE_DBM       (-118)
#define LOCK_SYMBOLS    6               /* of a preamble, to lock on it */
#define T_LATE_NS       (30 * NANOSECONDS_PER_SECOND)   /* its CPU's */
#define T_NAP_NS        NANOSECONDS_PER_SECOND  /* ... for a nap */
#define T_ARM_NS        (200 * SCALE_MS)    /* ... for its interrupt's
                                               handler, after SetRx */
#define N_KEPT          8

/* the status byte's chip modes */
enum { M_SLEEP = 0, M_STBY_RC = 2, M_STBY_XOSC = 3, M_FS = 4, M_RX = 5,
       M_TX = 6 };

#define IRQ_TX_DONE         (1 << 0)
#define IRQ_RX_DONE         (1 << 1)
#define IRQ_PREAMBLE        (1 << 2)
#define IRQ_SYNC_VALID      (1 << 3)
#define IRQ_HEADER_VALID    (1 << 4)
#define IRQ_CAD_DONE        (1 << 7)
#define IRQ_CAD_DETECTED    (1 << 8)
#define IRQ_TIMEOUT         (1 << 9)

#define REG_VERSION         0x0320
#define REG_RANDOM          0x0819
#define REG_SYNC_LORA       0x0740

/* a packet on the air: what a radio has to be set to, to hear it */
typedef struct SxPacket {
    uint8_t data[SX_BUF];
    int n;
    int64_t freq;
    uint32_t bw;
    int sf, sync;                       /* (its sync word, -1 any) */
    bool iq;
    int8_t rssi, snr;
    int64_t end;                        /* of its time on air */
    int64_t lock;                       /* the last a radio can lock on it */
    int64_t by;                         /* kept until then, below */
} SxPacket;

struct SX1262State {
    SSIPeripheral parent_obj;
    qemu_irq busy, dio1;
    CharFrontend air;
    /* the command NSS is low for */
    uint8_t cmd[SX_CMD_MAX];
    int cmd_len;
    /* the chip */
    bool in_reset;
    int mode, fallback;
    uint8_t pkt_type;
    uint32_t freq_reg;
    uint8_t sf, bw, cr, ldro;
    uint16_t preamble;
    uint8_t implicit, payload_len, crc_on, iq_inv;
    uint8_t tx_base, rx_base;
    uint8_t cad_symbols, cad_exit;
    uint8_t buf[SX_BUF];
    uint8_t regs[SX_REGS];
    uint16_t irq, irq_mask, dio1_mask;
    int8_t power;
    uint8_t rx_len, rx_start;
    int8_t pkt_rssi, pkt_snr;
    uint16_t stats[3];                  /* received, CRC errors, header */
    bool rx_continuous;
    QEMUTimer *busy_timer, *tx_timer, *rx_timer, *cad_timer, *pkt_timer;
    /* a packet being heard (or one kept until now) */
    bool hearing, behind;
    SxPacket pkt;
    int64_t air_busy_until;
    int air_rssi;
    /* those that came while it was not receiving, the first first; done, its
     * CPU not yet at what it does next */
    SxPacket kept[N_KEPT];
    int nkept;
    bool turning;
    bool unread;                        /* pkt received, not yet read */
    /* the air's line being read */
    char line[AIR_LINE_MAX];
    int line_len;
};

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static uint8_t sx_status(SX1262State *s)
{
    return (s->mode & 7) << 4 | 1 << 1;
}

static void sx_dio1(SX1262State *s)
{
    qemu_set_irq(s->dio1, (s->irq & s->dio1_mask) != 0);
}

static void sx_raise(SX1262State *s, uint16_t bits)
{
    s->irq |= bits & s->irq_mask;
    sx_dio1(s);
}

/* BUSY: high now, low after @ns */
static void sx_busy(SX1262State *s, int64_t ns)
{
    qemu_set_irq(s->busy, 1);
    timer_mod(s->busy_timer, now_ns() + ns);
}

static void sx_busy_done(void *opaque)
{
    SX1262State *s = opaque;

    qemu_set_irq(s->busy, 0);
}

static uint32_t bw_hz(uint8_t code)
{
    static const uint32_t hz[16] = {
        [0x00] = 7810, [0x08] = 10420, [0x01] = 15630, [0x09] = 20830,
        [0x02] = 31250, [0x0a] = 41670, [0x03] = 62500, [0x04] = 125000,
        [0x05] = 250000, [0x06] = 500000,
    };

    return hz[code & 15] ?: 125000;
}

static uint64_t freq_hz(SX1262State *s)
{
    return (uint64_t)s->freq_reg * 32000000 >> 25;
}

static uint16_t sync_word(SX1262State *s)
{
    return s->regs[REG_SYNC_LORA] << 8 | s->regs[REG_SYNC_LORA + 1];
}

/* a LoRa packet's time on air (Semtech's formula), ns */
static int64_t time_on_air(int sf, uint32_t bw, int cr, int preamble,
                           bool implicit, bool crc, bool ldro, int len)
{
    double ts = (double)(1 << sf) / bw;
    int de = ldro ? 1 : 0;
    double n = 8 * len - 4 * sf + 28 + 16 * crc - 20 * implicit;
    double sym = 8 + MAX(ceil(n / (4 * (sf - 2 * de))) * (cr + 4), 0);

    return (int64_t)(((preamble + 4.25) + sym) * ts * 1e9);
}

static int64_t sx_toa(SX1262State *s, int len)
{
    return time_on_air(s->sf, bw_hz(s->bw), s->cr, s->preamble, s->implicit,
                       s->crc_on, s->ldro, len);
}

static void sx_to_fallback(SX1262State *s)
{
    s->mode = s->fallback;
    timer_del(s->rx_timer);
}

/* --------------------------------------------------------------- the air */

static void air_send(SX1262State *s, const uint8_t *p, int n)
{
    g_autoptr(GString) j = g_string_new(NULL);

    g_string_append_printf(j, "{\"tx\": {\"t\": %" PRId64 ", \"freq\": %"
                           PRIu64 ", \"sf\": %u, \"bw\": %u, \"cr\": %u, "
                           "\"sync\": %u, \"iq\": %s, \"crc\": %s, "
                           "\"preamble\": %u, \"implicit\": %s, "
                           "\"power\": %d, \"payload\": \"", now_ns(),
                           freq_hz(s), s->sf, bw_hz(s->bw), s->cr + 4,
                           sync_word(s), s->iq_inv ? "true" : "false",
                           s->crc_on ? "true" : "false", s->preamble,
                           s->implicit ? "true" : "false", s->power);
    for (int i = 0; i < n; i++) {
        g_string_append_printf(j, "%02x", p[i]);
    }
    g_string_append(j, "\"}}\n");
    if (qemu_chr_fe_backend_connected(&s->air)) {
        qemu_chr_fe_write_all(&s->air, (uint8_t *)j->str, j->len);
    }
}

/* the radio listens, and has nothing in it that its CPU has not taken */
static bool sx_listening(SX1262State *s)
{
    return s->mode == M_RX && !timer_pending(s->cad_timer) && !s->hearing &&
           !(s->irq & IRQ_RX_DONE);
}

/* @p on the radio's channel, with what it is set to: heard, to its end; one
 * kept until now, @behind its time, with time for the CPU to arm its
 * interrupt (Meshtastic does after SetRx: no packet ends that soon) */
static void sx_hear(SX1262State *s, const SxPacket *p, bool behind)
{
    if (s->pkt_type != 1 ||
        llabs(p->freq - (int64_t)freq_hz(s)) > bw_hz(s->bw) / 4 ||
        p->sf != s->sf || p->bw != bw_hz(s->bw) ||
        (p->sync >= 0 && p->sync != sync_word(s)) || p->iq != !!s->iq_inv) {
        return;
    }
    s->pkt = *p;
    s->hearing = true;
    s->behind = behind;
    timer_del(s->rx_timer);             /* (its preamble found) */
    sx_raise(s, IRQ_PREAMBLE | IRQ_HEADER_VALID);
    timer_mod(s->pkt_timer, behind ? MAX(p->end, now_ns() + T_ARM_NS) :
              p->end);
}

/* @p kept for when it receives again, until its time: after those that came
 * before it, or @first of them */
static void sx_keep(SX1262State *s, const SxPacket *p, bool first)
{
    int n = 0;

    for (int i = 0; i < s->nkept; i++) {        /* (those out of time go) */
        if (now_ns() <= s->kept[i].by) {
            s->kept[n++] = s->kept[i];
        }
    }
    if (first) {
        n = MIN(n, N_KEPT - 1);
        memmove(s->kept + 1, s->kept, n * sizeof(s->kept[0]));
        s->kept[0] = *p;
        n++;
    } else if (n < N_KEPT) {
        s->kept[n++] = *p;
    }
    s->nkept = n;
}

/* it receives again: the first of those kept that it can hear */
static void sx_catch_up(SX1262State *s)
{
    while (s->nkept && !s->hearing) {
        SxPacket p = s->kept[0];

        memmove(s->kept, s->kept + 1, --s->nkept * sizeof(s->kept[0]));
        if (now_ns() <= p.by) {
            sx_hear(s, &p, true);
        }
    }
}

/* it stops receiving: what it was hearing, or has received unread, is kept,
 * as its CPU may be about to have it receive again (RadioLib does so after
 * each packet) */
static void sx_pause(SX1262State *s)
{
    if (s->hearing || s->unread) {
        s->hearing = s->unread = false;
        timer_del(s->pkt_timer);
        s->pkt.by = MAX(s->pkt.end, now_ns() + T_LATE_NS);
        sx_keep(s, &s->pkt, true);
    }
}

/* it sends, or starts anew: it hears nothing */
static void sx_deaf(SX1262State *s)
{
    s->hearing = s->turning = s->unread = false;
    s->nkept = 0;
    timer_del(s->pkt_timer);
}

/* it sleeps: for a nap, maybe */
static void sx_nap(SX1262State *s)
{
    SxPacket p = s->pkt;
    bool begun = s->hearing && now_ns() <= p.lock;

    sx_deaf(s);
    if (begun) {
        p.by = now_ns() + T_NAP_NS;
        sx_keep(s, &p, true);
    }
}

/* a packet the air brings: heard if the radio is on it */
static void air_heard(SX1262State *s, QDict *rx)
{
    const char *hex = qdict_get_try_str(rx, "payload");
    int cr = qdict_get_try_int(rx, "cr", 5);
    int preamble = qdict_get_try_int(rx, "preamble", 16);
    bool crc = qdict_get_try_bool(rx, "crc", true);
    int64_t now = now_ns();
    SxPacket p = {
        .n = hex ? strlen(hex) / 2 : 0,
        .freq = qdict_get_try_int(rx, "freq", 0),
        .bw = qdict_get_try_int(rx, "bw", 0),
        .sf = qdict_get_try_int(rx, "sf", 0),
        .sync = qdict_get_try_int(rx, "sync", -1),
        .iq = qdict_get_try_bool(rx, "iq", false),
        .rssi = MAX(MIN(qdict_get_try_int(rx, "rssi", -80), 0), -127),
        .snr = MAX(MIN(qdict_get_try_int(rx, "snr", 8), 31), -32),
    };
    int sf = p.sf ?: 7;
    uint32_t bw = p.bw ?: 125000;

    if (!hex || p.n > SX_BUF || p.n == 0) {
        return;
    }
    for (int i = 0; i < p.n; i++) {
        unsigned v;

        if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
            return;
        }
        p.data[i] = v;
    }
    p.end = now + time_on_air(sf, bw, cr - 4, preamble,
                              qdict_get_try_bool(rx, "implicit", false), crc,
                              sf >= 11 && bw <= 125000, p.n);
    p.lock = now + (int64_t)(MAX(preamble - LOCK_SYMBOLS, 0) *
                             (double)(1 << sf) / bw * 1e9);
    /* (on its channel: the channel's busy for RSSI and CAD) */
    if (llabs(p.freq - (int64_t)freq_hz(s)) <= bw_hz(s->bw) / 4) {
        s->air_busy_until = p.end;
        s->air_rssi = qdict_get_try_int(rx, "rssi", -80);
    }
    if (sx_listening(s)) {
        sx_hear(s, &p, false);
    } else if (!s->hearing || s->behind) {      /* (else: over the other) */
        p.by = s->turning || s->hearing || (s->irq & IRQ_RX_DONE) ?
               now + T_LATE_NS :
               s->mode == M_TX ? p.lock : MAX(p.lock, now + T_NAP_NS);
        sx_keep(s, &p, false);
    }
}

/* the packet's end: in the buffer, RxDone */
static void sx_pkt_done(void *opaque)
{
    SX1262State *s = opaque;

    s->hearing = false;
    if (s->mode != M_RX) {
        return;
    }
    for (int i = 0; i < s->pkt.n; i++) {
        s->buf[(s->rx_base + i) & 0xff] = s->pkt.data[i];
    }
    s->rx_len = s->pkt.n;
    s->rx_start = s->rx_base;
    s->pkt_rssi = s->pkt.rssi;
    s->pkt_snr = s->pkt.snr;
    s->stats[0]++;
    s->turning = s->unread = true;
    if (!s->rx_continuous) {
        sx_to_fallback(s);
    }
    sx_raise(s, IRQ_RX_DONE);
}

static int air_can_receive(void *opaque)
{
    return AIR_LINE_MAX;
}

static void air_receive(void *opaque, const uint8_t *buf, int size)
{
    SX1262State *s = opaque;

    for (int i = 0; i < size; i++) {
        if (buf[i] != '\n') {
            if (s->line_len < AIR_LINE_MAX - 1) {
                s->line[s->line_len++] = buf[i];
            }
            continue;
        }
        s->line[s->line_len] = 0;
        s->line_len = 0;
        {
            QObject *o = qobject_from_json(s->line, NULL);
            QDict *d = qobject_to(QDict, o);
            QDict *rx = d ? qdict_get_qdict(d, "rx") : NULL;

            if (rx) {
                air_heard(s, rx);
            }
            qobject_unref(o);
        }
    }
}

/* ---------------------------------------------------------- its commands */

static void sx_tx_done(void *opaque)
{
    SX1262State *s = opaque;

    if (s->mode == M_TX) {
        s->turning = true;
        sx_to_fallback(s);
        sx_raise(s, IRQ_TX_DONE);
    }
}

static void sx_rx_timeout(void *opaque)
{
    SX1262State *s = opaque;

    if (s->mode == M_RX && !s->hearing) {
        s->turning = true;
        sx_to_fallback(s);
        sx_raise(s, IRQ_TIMEOUT);
    }
}

static void sx_cad_done(void *opaque)
{
    SX1262State *s = opaque;
    bool busy = now_ns() < s->air_busy_until;

    s->mode = s->fallback;
    sx_raise(s, IRQ_CAD_DONE | (busy ? IRQ_CAD_DETECTED : 0));
}

static void sx_defaults(SX1262State *s)
{
    static const char version[16] = "SX1261 V2D 2D02";

    timer_del(s->tx_timer);
    timer_del(s->rx_timer);
    timer_del(s->cad_timer);
    sx_deaf(s);
    s->mode = M_STBY_RC;
    s->fallback = M_STBY_RC;
    s->pkt_type = 0;
    s->freq_reg = (uint32_t)((915000000ull << 25) / 32000000);
    s->sf = 7;
    s->bw = 0x04;
    s->cr = 1;
    s->ldro = 0;
    s->preamble = 8;
    s->implicit = 0;
    s->payload_len = 0xff;
    s->crc_on = 1;
    s->iq_inv = 0;
    s->tx_base = s->rx_base = 0;
    s->cad_symbols = 1;
    s->cad_exit = 0;
    s->irq = s->irq_mask = s->dio1_mask = 0;
    s->rx_len = s->rx_start = 0;
    memset(s->regs, 0, sizeof(s->regs));
    memcpy(s->regs + REG_VERSION, version, sizeof(version));
    s->regs[REG_SYNC_LORA] = 0x14;               /* (private) */
    s->regs[REG_SYNC_LORA + 1] = 0x24;
    s->regs[0x08e7] = 0x38;                     /* OCP: 140 mA */
    s->regs[0x0889] = 0x04;
    s->regs[0x0902] = 0x12;                     /* XTA, XTB trims */
    s->regs[0x0911] = 0x12;
    sx_dio1(s);
}

/* the command NSS was low for, as it goes high */
static void sx_execute(SX1262State *s)
{
    const uint8_t *c = s->cmd;
    int n = s->cmd_len;
    int64_t busy = 5000;
    uint32_t t;

    if (n < 1) {
        return;
    }
    switch (c[0]) {
    case 0x80:                                  /* SetStandby */
        sx_pause(s);
        sx_to_fallback(s);
        s->mode = n > 1 && c[1] ? M_STBY_XOSC : M_STBY_RC;
        timer_del(s->tx_timer);
        timer_del(s->cad_timer);
        break;
    case 0x84:                                  /* SetSleep */
        s->mode = M_SLEEP;
        sx_nap(s);
        timer_del(s->rx_timer);
        timer_del(s->tx_timer);
        break;
    case 0xc1:                                  /* SetFs */
        sx_pause(s);
        s->mode = M_FS;
        break;
    case 0x83:                                  /* SetTx */
        s->mode = M_TX;
        sx_deaf(s);
        {
            uint8_t p[SX_BUF];
            int len = s->payload_len;

            for (int i = 0; i < len; i++) {
                p[i] = s->buf[(s->tx_base + i) & 0xff];
            }
            air_send(s, p, len);
            qemu_log("sx1262: TX %d bytes at %.3f MHz, SF%u, %u kHz\n",
                     len, freq_hz(s) / 1e6, s->sf, bw_hz(s->bw) / 1000);
            timer_mod(s->tx_timer, now_ns() + sx_toa(s, len));
        }
        busy = 50000;
        break;
    case 0x82:                                  /* SetRx */
        t = n >= 4 ? c[1] << 16 | c[2] << 8 | c[3] : 0;
        sx_pause(s);
        s->mode = M_RX;
        s->turning = false;
        s->rx_continuous = t == 0xffffff;
        timer_del(s->rx_timer);
        if (t && t != 0xffffff) {
            timer_mod(s->rx_timer, now_ns() + (int64_t)t * 15625);
        }
        sx_catch_up(s);
        busy = 50000;
        break;
    case 0xc5:                                  /* SetCad */
        sx_pause(s);
        s->turning = true;
        s->mode = M_RX;
        timer_mod(s->cad_timer, now_ns() +
                  ((int64_t)(1 << s->cad_symbols) << s->sf) * 1000000000ll /
                  bw_hz(s->bw));
        break;
    case 0x93:                                  /* SetRxTxFallbackMode */
        s->fallback = n > 1 && c[1] == 0x40 ? M_FS :
                      n > 1 && c[1] == 0x30 ? M_STBY_XOSC : M_STBY_RC;
        break;
    case 0x89:                                  /* Calibrate */
        busy = 3500000;
        break;
    case 0x98:                                  /* CalibrateImage */
        busy = 1000000;
        break;
    case 0x0d:                                  /* WriteRegister */
        if (n > 3) {
            uint16_t a = c[1] << 8 | c[2];

            for (int i = 3; i < n; i++) {
                s->regs[(a + i - 3) & (SX_REGS - 1)] = c[i];
            }
        }
        break;
    case 0x0e:                                  /* WriteBuffer */
        if (n > 2) {
            for (int i = 2; i < n; i++) {
                s->buf[(c[1] + i - 2) & 0xff] = c[i];
            }
        }
        break;
    case 0x08:                                  /* SetDioIrqParams */
        if (n >= 5) {
            s->irq_mask = c[1] << 8 | c[2];
            s->dio1_mask = c[3] << 8 | c[4];
            sx_dio1(s);
        }
        break;
    case 0x02:                                  /* ClearIrqStatus */
        if (n >= 3) {
            s->irq &= ~(c[1] << 8 | c[2]);
            sx_dio1(s);
        }
        break;
    case 0x86:                                  /* SetRfFrequency */
        if (n >= 5) {
            s->freq_reg = ldl_be_p(c + 1);
        }
        break;
    case 0x8a:                                  /* SetPacketType */
        if (n >= 2) {
            s->pkt_type = c[1];
        }
        break;
    case 0x8e:                                  /* SetTxParams */
        if (n >= 2) {
            s->power = c[1];
        }
        break;
    case 0x8b:                                  /* SetModulationParams */
        if (n >= 5 && s->pkt_type == 1) {
            s->sf = c[1];
            s->bw = c[2];
            s->cr = c[3];
            s->ldro = c[4];
        }
        break;
    case 0x8c:                                  /* SetPacketParams */
        if (n >= 7 && s->pkt_type == 1) {
            s->preamble = c[1] << 8 | c[2];
            s->implicit = c[3];
            s->payload_len = c[4];
            s->crc_on = c[5];
            s->iq_inv = c[6];
        }
        break;
    case 0x88:                                  /* SetCadParams */
        if (n >= 5) {
            s->cad_symbols = MIN(c[1], 4);
            s->cad_exit = c[4];
        }
        break;
    case 0x8f:                                  /* SetBufferBaseAddress */
        if (n >= 3) {
            s->tx_base = c[1];
            s->rx_base = c[2];
        }
        break;
    case 0x00:                                  /* ResetStats */
        memset(s->stats, 0, sizeof(s->stats));
        break;
    case 0x96: case 0x95: case 0x9d: case 0x97: case 0xa0: case 0x9f:
    case 0x07: case 0x94: case 0xd1: case 0xd2:
        /* (the regulator, the PA, DIO2 as the RF switch, DIO3 the TCXO's,
         * the symbol timeout, the preamble timer, the device errors' clear,
         * the RX duty cycle, CW: taken) */
        break;
    case 0x13: case 0x1e:                       /* GetRxBufferStatus, */
        s->unread = false;                      /* ReadBuffer (done) */
        break;
    case 0x1d: case 0x12: case 0x14: case 0x15: case 0x11: case 0x17:
    case 0x10: case 0xc0:
        break;                                  /* (reads: done) */
    default:
        qemu_log_mask(LOG_UNIMP, "sx1262: command 0x%02x (%d bytes): "
                      "not modelled\n", c[0], n);
        break;
    }
    sx_busy(s, busy);
}

/* MISO for byte @i of the command under way */
static uint8_t sx_miso(SX1262State *s, int i)
{
    const uint8_t *c = s->cmd;
    int rssi;

    switch (c[0]) {
    case 0x1d:                                  /* ReadRegister */
        if (i >= 4) {
            uint16_t a = (c[1] << 8 | c[2]) + i - 4;

            if (a >= REG_RANDOM && a < REG_RANDOM + 4) {
                uint8_t r;

                qemu_guest_getrandom_nofail(&r, 1);
                return r;
            }
            return s->regs[a & (SX_REGS - 1)];
        }
        break;
    case 0x1e:                                  /* ReadBuffer */
        if (i >= 3) {
            return s->buf[(c[1] + i - 3) & 0xff];
        }
        break;
    case 0x12:                                  /* GetIrqStatus */
        if (i == 2) {
            return s->irq >> 8;
        } else if (i == 3) {
            return s->irq;
        }
        break;
    case 0x13:                                  /* GetRxBufferStatus */
        if (i == 2) {
            return s->rx_len;
        } else if (i == 3) {
            return s->rx_start;
        }
        break;
    case 0x14:                                  /* GetPacketStatus */
        if (i == 2 || i == 4) {
            return -2 * s->pkt_rssi;
        } else if (i == 3) {
            return (uint8_t)(s->pkt_snr * 4);
        }
        break;
    case 0x15:                                  /* GetRssiInst */
        if (i == 2) {
            rssi = now_ns() < s->air_busy_until ? s->air_rssi : NOISE_DBM;
            return -2 * rssi;
        }
        break;
    case 0x11:                                  /* GetPacketType */
        if (i == 2) {
            return s->pkt_type;
        }
        break;
    case 0x17:                                  /* GetDeviceErrors */
        if (i >= 2) {
            return 0;
        }
        break;
    case 0x10:                                  /* GetStats */
        if (i >= 2 && i < 8) {
            uint16_t v = s->stats[(i - 2) / 2];

            return i & 1 ? v : v >> 8;
        }
        break;
    }
    return sx_status(s);
}

static uint32_t sx1262_transfer(SSIPeripheral *dev, uint32_t val)
{
    SX1262State *s = SX1262(dev);
    int i = s->cmd_len;

    if (s->in_reset) {
        return 0;
    }
    if (i < SX_CMD_MAX) {
        s->cmd[i] = val;
        s->cmd_len++;
    }
    return i ? sx_miso(s, i) : sx_status(s);
}

/* NSS's level (QEMU's SSI gives the line, not "selected"): low, a command
 * starts; high, it is carried out */
static int sx1262_set_cs(SSIPeripheral *dev, bool high)
{
    SX1262State *s = SX1262(dev);

    if (!high) {
        s->cmd_len = 0;
        if (s->mode == M_SLEEP && !s->in_reset) {
            s->mode = M_STBY_RC;                /* (NSS wakes it) */
            sx_busy(s, 500000);
        }
    } else if (s->cmd_len && !s->in_reset) {
        sx_execute(s);
        s->cmd_len = 0;
    }
    return 0;
}

/* NRESET (low: held in reset); let go, it starts afresh */
static void sx1262_nreset(void *opaque, int n, int level)
{
    SX1262State *s = opaque;

    if (!level) {
        s->in_reset = true;
        qemu_set_irq(s->busy, 1);
        return;
    }
    if (s->in_reset) {
        s->in_reset = false;
        sx_defaults(s);
        sx_busy(s, 3500000);
    }
}

static void sx1262_reset(DeviceState *dev)
{
    SX1262State *s = SX1262(dev);

    s->in_reset = false;
    s->cmd_len = 0;
    s->air_busy_until = 0;
    sx_defaults(s);
    qemu_set_irq(s->busy, 0);
}

static void sx1262_realize(SSIPeripheral *dev, Error **errp)
{
    SX1262State *s = SX1262(dev);

    qdev_init_gpio_out_named(DEVICE(s), &s->busy, "busy", 1);
    qdev_init_gpio_out_named(DEVICE(s), &s->dio1, "dio1", 1);
    qdev_init_gpio_in_named(DEVICE(s), sx1262_nreset, "nreset", 1);
    s->busy_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sx_busy_done, s);
    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sx_tx_done, s);
    s->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sx_rx_timeout, s);
    s->cad_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sx_cad_done, s);
    s->pkt_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, sx_pkt_done, s);
    qemu_chr_fe_set_handlers(&s->air, air_can_receive, air_receive, NULL,
                             NULL, s, NULL, true);
}

static const Property sx1262_props[] = {
    DEFINE_PROP_CHR("air", SX1262State, air),
};

static void sx1262_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    SSIPeripheralClass *k = SSI_PERIPHERAL_CLASS(oc);

    k->realize = sx1262_realize;
    k->transfer = sx1262_transfer;
    k->set_cs = sx1262_set_cs;
    k->cs_polarity = SSI_CS_LOW;
    device_class_set_legacy_reset(dc, sx1262_reset);
    device_class_set_props(dc, sx1262_props);
}

static const TypeInfo sx1262_info = {
    .name = TYPE_SX1262,
    .parent = TYPE_SSI_PERIPHERAL,
    .instance_size = sizeof(SX1262State),
    .class_init = sx1262_class_init,
};

static void sx1262_register_types(void)
{
    type_register_static(&sx1262_info);
}

type_init(sx1262_register_types)
