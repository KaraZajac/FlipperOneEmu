/*
 * The MT7921 as BirriaSDR has it: a receiver, 2.19 to 2.61 and 4.5 to 6.2
 * GHz, 10 to 80 MSps of 14-bit I/Q
 *
 * BirriaSDR (libbirriasdr, which SoapyBirria and FlipCTL's FPV Receiver
 * use) takes the chip from Wi-Fi: with no driver on it and the chip cold
 * (rfkill's power cycle), it boots a program of its own by the boot ROM's
 * download, as mt76 boots the vendor's firmware (TARGET_ADDRESS_LEN for
 * 0x00915000, the image on OUT 0x04, FW_START). The program streams what
 * the capture engine (ICAP) writes to SRAM from the receiver to IN 0x84,
 * 8,192 bytes of I/Q an event, while the host tunes, sets the gain and the
 * filter over the RF SPI bridge and the chip's registers.
 *
 * The model cannot run the program's NDS32 code. It knows the program by
 * its SHA-256 (BirriaSDR's Flipper One release, which FlipCTL's apps
 * bundle, and the main branch's before it) and does what the program does,
 * as the host sees it:
 * - its mailbox (0x02038360): at its start, the nonce's answer, state 1
 *   and the boot magic, last; GO (+60) starts the stream, STOP (+36) ends
 *   it, and a packet limit (+32) ends it by itself; then the counts and the
 *   terminal state, last again (2, done; 3, stopped);
 * - its events: sequence numbers from 0 and the boot's nonce in the
 *   release's 128-byte headers (8,320 bytes an event), or the older 44-byte
 *   ones with a 4-byte trailer (8,240); as many to a USB transfer as the
 *   UDMA's aggregation (0x74000018) lets the chip put there; first, the
 *   ROM's 40-byte FW_START ACK, as the chip leaves one;
 * - the samples: dense at 40 and 80 MSps (a word each, I in [29:16], Q in
 *   [13:0]), packed at 10 and 20 (two words and two of zeros), the rate as
 *   the capture's tap and packer set it (0x830ad448[19:18], 0x800210b8[17]);
 *   made as the host takes them, never ahead of the rate's own time, so a
 *   reader that holds back (a full queue, BirriaSDR's backpressure) hears
 *   time go slower and never an overrun. An emulated CPU slower than the
 *   real one can have that time slowed itself ("sdr-speed", real time's
 *   share): an app that keeps pace on the real Flipper, but drops work
 *   it falls behind on (as the FPV Receiver's video does), keeps pace.
 * The RF SPI bridge (0x7c004000) reaches ports 0 and 1 (the receive
 * chains) and 5 (TOP), as register files: TOP's ID (0x02c), the VCO's
 * calibration done (0xd7c[21]), a synthesizer's LOAD bit clearing itself
 * (0xc68, 0xca8). RF0's secondary synthesizer (0xca8) is the receive LO:
 * its word tunes the model, by RF0 0x160[29]'s band. The gain is the
 * forced codes' (0x830000c4 LNA and filter, 0x83000108 digital; chain 1's
 * 0x10000 above) by BirriaSDR's own calibration, else the chip's AGC; the
 * filter's width, RF0 0x160[31:30] and 0x83081000[30:28].
 *
 * What it hears is a scene (rf_scene.c), at the levels an antenna would have
 * them: noise (8 dB noise figure), the LO's leak at DC, carriers, the Wi-Fi
 * model's networks on their channels, an analog FPV transmitter on F4, which
 * the FPV Receiver app shows.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/usb/usb.h"
#include "qapi/error.h"
#include "mt7921_sdr.h"
#include "rf_scene.h"

#define SDR_PROG        0x00915000u     /* the program's load and entry */
#define SDR_MODE        0x80000000u     /* its download's mode */
#define MBOX            0x02038360u     /* its mailbox */
#define MB_MAGIC        0x41495242u     /* its boot magic */
#define MB_NONCE        0xb1771a5du     /* the nonce's answer: nonce ^ this */
#define PAYLOAD         8192            /* an event's I/Q, bytes */
#define EVENT_MAX       (128 + PAYLOAD)
#define AGG_MAX         (255 * 1024)    /* the UDMA's aggregate, at most */

#define FULL            8191.0f         /* the ADC's full scale */
#define LEVEL_K         16.0            /* dBFS = dBm + gain + this */
#define NOISE_FIGURE    8.0
#define AGC_GAIN        30.0            /* the chip's AGC, at most */
#define AGC_PEAK        (-20.0)         /* (where it keeps the strongest) */
#define LO_LEAK         (-84.0)         /* dBm, at DC */

/* the programs it knows */
typedef struct SdrImage {
    uint32_t len;
    const char *sha256;
    unsigned head;                      /* an event's bytes before its I/Q */
    unsigned tail;                      /* ... and after */
    const char *what;
} SdrImage;

static const SdrImage sdr_images[] = {
    { 1664, "086ff3b48bb6274999d223f59754e8b7423ae9f3f06651a32826d68626822573",
      128, 0, "v0.1.0-flipperone.3" },
    { 1632, "80d343a047f5dc7ace98976dc2c0668d010a621062282688616c4c7fa61e8cae",
      44, 4, "0.1.0, 8ddab14" },
};

enum { PROG_OFF, PROG_READY, PROG_RUN, PROG_DONE };

struct MT7921Sdr {
    USBDevice *dev;
    GHashTable *regs;
    QEMUTimer *pace;
    /* the ROM's download */
    uint32_t dl_addr, dl_len, dl_mode, dl_got;
    GChecksum *dl_sum;
    const SdrImage *loaded;             /* what it left at 0x00915000 */
    /* the program */
    const SdrImage *prog;
    int state;
    uint64_t made;                      /* events made (the sequence) */
    uint64_t limit;
    uint32_t nonce;
    int64_t go_ns;                      /* GO, QEMU_CLOCK_VIRTUAL */
    uint64_t t;                         /* samples since GO */
    double rate;
    double speed;                       /* its clock, real time's share */
    bool packed;
    unsigned chain;
    uint8_t *pend;                      /* an event split by a transfer */
    unsigned pend_len, pend_off;
    uint8_t *buf;
    /* its RF: ports 0, 1 and 5 (TOP) */
    uint32_t rf[3][1024];
    double centre;                      /* the receive LO, Hz */
    RfScene *scene;                     /* what it hears */
};

static uint32_t get(MT7921Sdr *s, uint32_t a)
{
    return GPOINTER_TO_UINT(g_hash_table_lookup(s->regs, GUINT_TO_POINTER(a)));
}

static void put(MT7921Sdr *s, uint32_t a, uint32_t v)
{
    g_hash_table_insert(s->regs, GUINT_TO_POINTER(a), GUINT_TO_POINTER(v));
}

static uint32_t mb_get(MT7921Sdr *s, unsigned o)
{
    return get(s, MBOX + o);
}

static void mb_put(MT7921Sdr *s, unsigned o, uint32_t v)
{
    put(s, MBOX + o, v);
}

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* samples an event, its bytes, events a second */
static unsigned spp(MT7921Sdr *s)
{
    return s->packed ? 1024 : 2048;
}

static unsigned ev_size(const SdrImage *im)
{
    return im->head + PAYLOAD + im->tail;
}

static double pps(MT7921Sdr *s)
{
    return s->rate / spp(s);
}

/* ... as it makes them: real time's (scaled by "sdr-speed") */
static double paced(MT7921Sdr *s)
{
    return pps(s) * s->speed;
}

/* ------------------------------------------------------ the RF bridge */

/* ports 0 and 1 (the receive chains) and 5 (TOP): 0, 1, 2; else -1 */
static int rf_index(unsigned port)
{
    return port == 5 ? 2 : port < 2 ? (int)port : -1;
}

static uint32_t rf_read(MT7921Sdr *s, int i, unsigned addr)
{
    uint32_t v = s->rf[i][addr >> 2];

    if (i == 2 && addr == 0x02c) {              /* TOP: its ID */
        return 0x79728a10;
    }
    if (i < 2 && addr == 0xd7c) {               /* the VCO's calibration */
        return v | BIT(21);                     /* done */
    }
    return v;
}

static void rf_write(MT7921Sdr *s, int i, unsigned addr, uint32_t v)
{
    if (i < 2 && (addr == 0xc68 || addr == 0xca8)) {    /* a synthesizer's */
        if (i == 0 && addr == 0xca8) {          /* word; RF0's secondary, */
            bool high = s->rf[0][0x160 >> 2] & BIT(29); /* the receive LO */

            s->centre = (v & 0x3fffffff) * (high ? 50e6 : 30e6) / 1048576.0;
        }
        v &= 0x7fffffff;                        /* (LOAD clears itself) */
    }
    s->rf[i][addr >> 2] = v;
}

/* the data written: a transaction, as the command (port [15:13], read
 * [12], its register [11:0]) says */
static void rf_go(MT7921Sdr *s, uint32_t cmd_reg, uint32_t res_reg,
                  uint32_t data)
{
    uint32_t cmd = get(s, cmd_reg);
    unsigned port = (cmd >> 13) & 7, addr = cmd & 0xffc;
    int i = rf_index(port);

    if (i < 0) {
        qemu_log_mask(LOG_GUEST_ERROR, "mt7921: the RF bridge's port %u: "
                      "none\n", port);
        return;
    }
    if (cmd & BIT(12)) {
        put(s, res_reg, rf_read(s, i, addr));
    } else {
        rf_write(s, i, addr, data);
    }
}

/* ------------------------------------------------------------ the scene */

/* the gain, dB: the forced codes' (manual), by BirriaSDR's calibration
 * (LNA, filter in tenths of a dB; digital, a dB a code); NAN, the AGC's */
static double gain_codes(MT7921Sdr *s)
{
    static const uint16_t lna_db[2][6] = {
        { 0, 60, 120, 210, 240, 300 }, { 0, 60, 110, 130, 190, 240 },
    };
    static const uint16_t lpf_db[9] = { 0, 0, 0, 0, 0, 0, 0, 20, 40 };
    uint32_t chain = s->chain ? 0x10000 : 0;
    uint32_t c4 = get(s, 0x830000c4 + chain);
    unsigned lna = MIN((c4 >> 8) & 7, 5), lpf = MIN((c4 >> 12) & 0xf, 8);
    unsigned dig = MIN((get(s, 0x83000108 + chain) >> 24) & 0x3f, 12);

    if ((c4 & 7) != 7) {
        return NAN;
    }
    return (lna_db[s->centre >= 4.5e9][lna] + lpf_db[lpf]) / 10.0 + dig;
}

static double filter_width(MT7921Sdr *s)
{
    unsigned analog = s->rf[0][0x160 >> 2] >> 30;

    if (analog == 2) {
        return 80e6;
    }
    if (analog == 1) {
        return 40e6;
    }
    return ((get(s, 0x83081000) >> 28) & 7) == 7 ? 10e6 : 20e6;
}

/* the receiver as it is set now, for its scene (rf_scene.c) */
static RfRx sdr_rx(MT7921Sdr *s)
{
    return (RfRx){
        .centre = s->centre, .rate = s->rate, .width = filter_width(s),
        .gain = gain_codes(s), .agc_max = AGC_GAIN, .agc_peak = AGC_PEAK,
        .full = FULL, .level = LEVEL_K, .noise_figure = NOISE_FIGURE,
        .leak = LO_LEAK,
    };
}

/* what the ADC has of the scene, @n samples on from s->t */
static void scene(MT7921Sdr *s, float *iq, unsigned n)
{
    RfRx rx = sdr_rx(s);

    rf_scene_read(s->scene, &rx, s->go_ns * 1000 + (int64_t)s->t *
                  llround(1e12 / s->rate), iq, n);
    s->t += n;
}

void mt7921_sdr_set_speed(MT7921Sdr *s, double speed)
{
    s->speed = speed;
}

void mt7921_sdr_add_wifi(MT7921Sdr *s, unsigned mhz, double dbm)
{
    rf_scene_wifi(s->scene, mhz * 1e6, dbm);
}

bool mt7921_sdr_scene(MT7921Sdr *s, const char *path, Error **errp)
{
    return rf_scene_load(s->scene, path, errp);
}

/* ------------------------------------------------------- the program */

static uint32_t sample_word(float i, float q)
{
    int vi = MIN(MAX((int)lrintf(i), -8192), 8191);
    int vq = MIN(MAX((int)lrintf(q), -8192), 8191);

    return ((uint32_t)vi & 0x3fff) << 16 | ((uint32_t)vq & 0x3fff);
}

/* an event: its header (RXD0's type 7 and length, the data's DW6 and
 * extended ID 0xf5, its sequence and the boot's nonce), its I/Q */
static void sdr_event(MT7921Sdr *s, uint8_t *e)
{
    const SdrImage *im = s->prog;
    uint8_t *o = e + im->head;
    float iq[2 * 2048];
    unsigned n = spp(s);

    memset(e, 0, im->head);
    stl_le_p(e, 0x38000000 | (im->head + PAYLOAD + im->tail - 4));
    stl_le_p(e + 24, 0x38000014 + PAYLOAD);
    e[28] = 0xed;
    e[32] = 0xf5;
    stl_le_p(e + 36, s->made);
    stl_le_p(e + 40, s->nonce);
    scene(s, iq, n);
    if (s->packed) {                            /* two samples, two zeros */
        for (unsigned k = 0; k < n / 2; k++) {
            stl_le_p(o + 16 * k, sample_word(iq[4 * k], iq[4 * k + 1]));
            stl_le_p(o + 16 * k + 4, sample_word(iq[4 * k + 2],
                                                 iq[4 * k + 3]));
            stq_le_p(o + 16 * k + 8, 0);
        }
    } else {
        for (unsigned k = 0; k < n; k++) {
            stl_le_p(o + 4 * k, sample_word(iq[2 * k], iq[2 * k + 1]));
        }
    }
    memset(o + PAYLOAD, 0, im->tail);
    s->made++;
}

/* its end: the counts, then its state, last */
static void sdr_finish(MT7921Sdr *s, uint32_t state)
{
    timer_del(s->pace);
    mb_put(s, 40, s->made);                     /* submitted, */
    mb_put(s, 44, s->made);                     /* completed */
    mb_put(s, 48, s->state == PROG_RUN ? (now_ns() - s->go_ns) / 1000 : 0);
    mb_put(s, 52, 0);                           /* no DMA error */
    mb_put(s, 68, 0x4f0);                       /* ICAP, stopped */
    mb_put(s, 108, 0);
    put(s, 0x80021090, 0x4f0);
    mb_put(s, 28, state);
    if (s->state == PROG_RUN) {
        qemu_log("mt7921: the SDR's stream %s after %" PRIu64 " packets\n",
                 state == 2 ? "done" : "stopped", s->made);
    }
    s->state = PROG_DONE;
}

static void sdr_go(MT7921Sdr *s)
{
    uint32_t tap = get(s, 0x830ad448);
    double fast = ((tap >> 18) & 3) == 2 ? 80e6 : 40e6;

    s->packed = get(s, 0x800210b8) & BIT(17);   /* (a sample in four) */
    s->rate = s->packed ? fast / 4 : fast;
    s->chain = ((tap >> 8) & 0xf) == 5;
    s->limit = mb_get(s, 32);
    s->go_ns = now_ns();
    s->t = 0;
    mb_put(s, 56, s->go_ns / 1000);             /* the timer at GO */
    mb_put(s, 80, 0);
    mb_put(s, 84, 0);
    mb_put(s, 100, s->made);                    /* the epoch's first */
    mb_put(s, 104, 0);
    mb_put(s, 108, 1);                          /* ICAP producing */
    put(s, 0x80021090, 0x24f3);
    s->state = PROG_RUN;
    rf_scene_start(s->scene, s->rate, s->go_ns * 1000);
    qemu_log("mt7921: the SDR streams: %.3f MHz, %g MSps%s%s\n",
             s->centre / 1e6, s->rate / 1e6, s->limit ? "" : ", until STOP",
             s->speed < 1 ? " (its clock slowed: sdr-speed)" : "");
    usb_wakeup(usb_ep_get(s->dev, USB_TOKEN_IN, 4), 0);
}

static void sdr_pace(void *opaque)
{
    MT7921Sdr *s = opaque;

    usb_wakeup(usb_ep_get(s->dev, USB_TOKEN_IN, 4), 0);
}

bool mt7921_sdr_in(MT7921Sdr *s, USBPacket *p)
{
    size_t size = p->iov.size, out = 0, lim, ev;
    uint64_t due, room;
    uint32_t agg;
    int64_t now = now_ns();

    if (!s->prog ||
        (s->state != PROG_RUN && s->pend_off >= s->pend_len)) {
        return false;
    }
    ev = ev_size(s->prog);
    if (s->pend_off < s->pend_len) {            /* a split one's rest */
        out = MIN(size, s->pend_len - s->pend_off);
        memcpy(s->buf, s->pend + s->pend_off, out);
        s->pend_off += out;
        if (s->pend_off < s->pend_len || s->state != PROG_RUN) {
            goto done;
        }
    }
    agg = get(s, 0x74000018);                   /* (bit 21, [15:8] KiB) */
    lim = agg & BIT(21) ? MAX(((agg >> 8) & 0xff) * 1024u, ev) : ev;
    lim = MIN(MIN(lim, size), AGG_MAX);
    due = (uint64_t)((now - s->go_ns) * 1e-9 * paced(s)) + 1;
    room = due > s->made ? due - s->made : 0;
    if (s->limit) {
        room = MIN(room, s->limit - s->made);
    }
    while (room && out + ev <= lim) {
        sdr_event(s, s->buf + out);
        out += ev;
        room--;
    }
    if (!out && room && lim < ev) {             /* no room for one */
        sdr_event(s, s->pend);
        s->pend_len = ev;
        s->pend_off = out = lim;
        memcpy(s->buf, s->pend, out);
    }
done:
    if (!out) {
        if (s->state == PROG_RUN && (!s->limit || s->made < s->limit)) {
            timer_mod(s->pace, MAX(s->go_ns + (int64_t)(s->made /
                                                        paced(s) * 1e9),
                                   now + 200 * SCALE_US));
        }
        return false;
    }
    usb_packet_copy(p, s->buf, out);
    if (s->state == PROG_RUN) {
        mb_put(s, 40, s->made);
        mb_put(s, 44, s->made);
        if (s->limit && s->made == s->limit && s->pend_off >= s->pend_len) {
            sdr_finish(s, 2);
        }
    }
    return true;
}

bool mt7921_sdr_start(MT7921Sdr *s, uint32_t option, uint32_t addr)
{
    if (addr != SDR_PROG || !s->loaded) {
        return false;
    }
    s->prog = s->loaded;
    s->nonce = mb_get(s, 4);
    mb_put(s, 8, s->nonce ^ MB_NONCE);
    mb_put(s, 76, 0);                           /* the ROM's PHY power-on */
    mb_put(s, 108, 0);
    mb_put(s, 28, 1);                           /* ready, */
    mb_put(s, 0, MB_MAGIC);                     /* and its magic, last */
    s->made = 0;
    s->pend_len = s->pend_off = 0;
    s->state = PROG_READY;
    qemu_log("mt7921: BirriaSDR's program (%s) running\n", s->prog->what);
    return true;
}

/* ------------------------------------------------- the ROM's download */

void mt7921_sdr_target(MT7921Sdr *s, uint32_t addr, uint32_t len,
                       uint32_t mode)
{
    s->dl_addr = addr;
    s->dl_len = len;
    s->dl_mode = mode;
    s->dl_got = 0;
    if (s->dl_sum) {
        g_checksum_free(s->dl_sum);
        s->dl_sum = NULL;
    }
    if (addr == SDR_PROG) {
        s->loaded = NULL;
        s->dl_sum = g_checksum_new(G_CHECKSUM_SHA256);
    }
}

void mt7921_sdr_download(MT7921Sdr *s, const uint8_t *b, int n)
{
    uint32_t k;
    const char *hex;

    if (n < 4 || s->dl_got >= s->dl_len) {
        return;
    }
    k = MIN(MIN(ldl_le_p(b) & 0xffff, (uint32_t)n - 4), s->dl_len - s->dl_got);
    if (s->dl_sum) {
        g_checksum_update(s->dl_sum, b + 4, k);
    }
    s->dl_got += k;
    if (s->dl_got < s->dl_len) {
        return;
    }
    put(s, 0x54000808, 0x25);                   /* the PDA: done, */
    put(s, 0x54000814, 0);                      /* its checksum good */
    if (!s->dl_sum) {
        return;
    }
    hex = g_checksum_get_string(s->dl_sum);
    for (int i = 0; i < ARRAY_SIZE(sdr_images); i++) {
        if (s->dl_len == sdr_images[i].len && s->dl_mode == SDR_MODE &&
            !strcmp(hex, sdr_images[i].sha256)) {
            s->loaded = &sdr_images[i];
        }
    }
    if (!s->loaded) {
        qemu_log_mask(LOG_UNIMP, "mt7921: a program of %u bytes for "
                      "0x%08x (SHA-256 %s): not one the model knows, so "
                      "not run\n", s->dl_len, s->dl_addr, hex);
    }
    g_checksum_free(s->dl_sum);
    s->dl_sum = NULL;
}

/* ------------------------------------------------------ its registers */

bool mt7921_sdr_read(MT7921Sdr *s, uint32_t a, uint32_t *v)
{
    switch (a) {
    case 0x7c004000:                            /* the RF bridge: idle */
        *v = get(s, a) & ~(BIT(1) | BIT(5));
        return true;
    case 0x70000148:                            /* the clock handoff done */
        *v = get(s, a) | BIT(7);
        return true;
    case 0x02004600:                            /* the crystal: 40 MHz */
        *v = 40000000;
        return true;
    }
    return false;
}

void mt7921_sdr_write(MT7921Sdr *s, uint32_t a, uint32_t v)
{
    switch (a) {
    case MBOX + 36:                             /* STOP */
        if (v && (s->state == PROG_READY || s->state == PROG_RUN)) {
            sdr_finish(s, 3);
        }
        break;
    case MBOX + 60:                             /* GO */
        if (v && s->state == PROG_READY) {
            if (mb_get(s, 36)) {
                sdr_finish(s, 3);
            } else {
                sdr_go(s);
            }
        }
        break;
    case 0x7c004014:                            /* the RF bridge's data: */
        rf_go(s, 0x7c004010, 0x7c004018, v);    /* ports 0, 1 */
        break;
    case 0x7c004054:                            /* TOP */
        rf_go(s, 0x7c004050, 0x7c004058, v);
        break;
    }
}

void mt7921_sdr_reset(MT7921Sdr *s, bool power)
{
    timer_del(s->pace);
    s->state = PROG_OFF;
    s->prog = s->loaded = NULL;
    s->pend_len = s->pend_off = 0;
    s->dl_addr = s->dl_len = s->dl_got = 0;
    if (s->dl_sum) {
        g_checksum_free(s->dl_sum);
        s->dl_sum = NULL;
    }
    if (power) {                                /* (else the analog's kept) */
        memset(s->rf, 0, sizeof(s->rf));
        s->centre = 2437e6;
    }
}

MT7921Sdr *mt7921_sdr_new(USBDevice *dev, GHashTable *regs)
{
    MT7921Sdr *s = g_new0(MT7921Sdr, 1);

    s->dev = dev;
    s->regs = regs;
    s->pace = timer_new_ns(QEMU_CLOCK_VIRTUAL, sdr_pace, s);
    s->buf = g_malloc(AGG_MAX + EVENT_MAX);
    s->pend = g_malloc(EVENT_MAX);
    s->scene = rf_scene_new();
    s->rate = 40e6;
    s->speed = 1;
    mt7921_sdr_reset(s, true);
    rf_scene_builtin(s->scene);
    return s;
}
