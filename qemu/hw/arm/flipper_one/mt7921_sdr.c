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
 * What it hears is a scene, at the levels an antenna would have them:
 * thermal noise (8 dB noise figure), the LO's leak at DC; carriers (2425
 * and 2452.5 MHz, 5500 MHz); the Wi-Fi model's networks on their channels
 * (OFDM frames, each network's beacon every 102.4 ms and other traffic);
 * an analog FPV transmitter on F4 (5800 MHz), FM (4 MHz deviation) with
 * PAL colour bars, a box moving across and a grey ramp, which the FPV
 * Receiver app shows.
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

#define PS_US           1000000LL       /* ps in a µs */
#define LINE_PS         64000000u       /* a PAL line */
#define HALF_PS         32000000u
#define FRAME_PS        (625ULL * LINE_PS)
#define PAL_FSC         4433618.75
#define FPV_DEV         4e6             /* FM's deviation, Hz */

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

typedef enum { EM_TONE, EM_WIFI, EM_FPV, EM_IQ } EmKind;

/* an I/Q recording's sample format */
typedef enum { IQ_CS16, IQ_CS8, IQ_CU8, IQ_CF32 } IqFormat;

typedef struct Emitter {
    EmKind kind;
    double hz;                          /* its centre */
    double dbm;                         /* its level at the antenna */
    double bw;                          /* its width, Hz */
    uint32_t ph;                        /* its carrier's phase, 2^32 a turn */
    uint32_t rng;
    int64_t on, off, beacon;            /* Wi-Fi: its frame, its next beacon
                                           (stream time, ps) */
    uint32_t sc;                        /* FPV: its colour subcarrier */
    GMappedFile *rec;                   /* IQ: its recording */
    IqFormat fmt;                       /* ... its samples' format */
    size_t len;                         /* ... how many */
    float scale;                        /* ... to a power of 1 */
    double pos;                         /* ... where it is, in samples */
} Emitter;

#define EMITTERS_MAX    32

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
    /* the scene */
    Emitter em[EMITTERS_MAX];
    int n_em;
    uint32_t noise_rng;
    float *ofdm;                        /* an OFDM frame's I/Q at rate */
    unsigned ofdm_len;
    double ofdm_rate;
};

/* cos and sin a turn round; N(0, 1); the colour bars' Y, U and V */
static float lut[4096][2];
static float gauss[4096];
static float bars[8][3];

static uint32_t xs(uint32_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    return *x;
}

static void tables_make(void)
{
    static const float rgb[8][3] = {    /* 100/0/75/0: white, yellow,
                                           cyan, green, magenta, red,
                                           blue, black */
        { 1, 1, 1 }, { .75, .75, 0 }, { 0, .75, .75 }, { 0, .75, 0 },
        { .75, 0, .75 }, { .75, 0, 0 }, { 0, 0, .75 }, { 0, 0, 0 },
    };
    uint32_t x = 0x9e3779b9;

    if (lut[0][0]) {
        return;
    }
    for (int i = 0; i < 4096; i++) {
        lut[i][0] = cos(2 * M_PI * i / 4096);
        lut[i][1] = sin(2 * M_PI * i / 4096);
    }
    for (int i = 0; i < 4096; i += 2) {          /* (Box-Muller) */
        double u = (xs(&x) + 1.0) / 4294967297.0;
        double v = xs(&x) / 4294967296.0;
        double r = sqrt(-2 * log(u));

        gauss[i] = r * cos(2 * M_PI * v);
        gauss[i + 1] = r * sin(2 * M_PI * v);
    }
    for (int i = 0; i < 8; i++) {
        float y = .299f * rgb[i][0] + .587f * rgb[i][1] + .114f * rgb[i][2];

        bars[i][0] = y;
        bars[i][1] = .493f * (rgb[i][2] - y);
        bars[i][2] = .877f * (rgb[i][0] - y);
    }
}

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

/* the filter's response @off from the centre (flat to 0.45 of its width,
 * 45 dB down from 0.75) */
static double filter_db(double off, double width)
{
    double x = fabs(off) / width;

    return x <= 0.45 ? 0 : x >= 0.75 ? -45 : -45 * (x - 0.45) / 0.30;
}

/* a carrier of @dbm's amplitude in the ADC's units */
static float amp(double dbm, double gain)
{
    return FULL * pow(10, (dbm + gain + LEVEL_K) / 20);
}

static uint32_t phase_step(double hz, double rate)
{
    return (uint32_t)(int64_t)llround(hz / rate * 4294967296.0);
}

/* an I/Q recording's sample @k, as it is in its file */
static void iq_at(const Emitter *e, size_t k, float *i, float *q)
{
    const uint8_t *b = (const uint8_t *)g_mapped_file_get_contents(e->rec);

    switch (e->fmt) {
    case IQ_CS16:
        *i = (int16_t)lduw_le_p(b + 4 * k);
        *q = (int16_t)lduw_le_p(b + 4 * k + 2);
        break;
    case IQ_CS8:
        *i = (int8_t)b[2 * k];
        *q = (int8_t)b[2 * k + 1];
        break;
    case IQ_CU8:
        *i = b[2 * k] - 127.5f;
        *q = b[2 * k + 1] - 127.5f;
        break;
    case IQ_CF32: {
        uint32_t x = ldl_le_p(b + 8 * k), y = ldl_le_p(b + 8 * k + 4);

        memcpy(i, &x, 4);
        memcpy(q, &y, 4);
        break;
    }
    }
}

/* a recording, played on at its rate (linearly between its samples) and
 * moved by its offset from the centre (@d); over and over */
static void em_iq(MT7921Sdr *s, Emitter *e, float *iq, unsigned n, float a,
                  uint32_t d)
{
    double step = e->bw / s->rate, pos = e->pos;
    uint32_t ph = e->ph;
    float g = a * e->scale;

    for (unsigned k = 0; k < n; k++, ph += d) {
        size_t j = (size_t)pos;
        float f = pos - j, i0, q0, i1, q1, x, y;
        float c = lut[ph >> 20][0], sn = lut[ph >> 20][1];

        iq_at(e, j, &i0, &q0);
        iq_at(e, j + 1 < e->len ? j + 1 : 0, &i1, &q1);
        x = g * (i0 + f * (i1 - i0));
        y = g * (q0 + f * (q1 - q0));
        iq[2 * k] += x * c - y * sn;
        iq[2 * k + 1] += x * sn + y * c;
        pos += step;
        if (pos >= e->len) {
            pos -= e->len;
        }
    }
    e->pos = pos;
    e->ph = ph;
}

static void em_tone(Emitter *e, float *iq, unsigned n, float a, uint32_t d)
{
    uint32_t ph = e->ph;

    for (unsigned i = 0; i < n; i++, ph += d) {
        iq[2 * i] += a * lut[ph >> 20][0];
        iq[2 * i + 1] += a * lut[ph >> 20][1];
    }
    e->ph = ph;
}

/* a Wi-Fi frame's I/Q at @rate: OFDM symbols of 4 µs (0.8 of it the
 * cyclic prefix), 52 subcarriers of random QPSK (those within the rate),
 * a power of 1 */
static void ofdm_make(MT7921Sdr *s)
{
    unsigned sym = lround(s->rate * 4e-6), cp = sym / 5, n_sym = 100;
    uint32_t x = 0x1234567;
    double p = 0;

    g_free(s->ofdm);
    s->ofdm_len = sym * n_sym;
    s->ofdm = g_new0(float, 2 * s->ofdm_len);
    s->ofdm_rate = s->rate;
    for (unsigned k = 0; k < n_sym; k++) {
        float *o = s->ofdm + 2 * k * sym;

        for (int c = -26; c <= 26; c++) {
            uint32_t d = phase_step(c * 312500.0, s->rate), ph;
            float re = xs(&x) & 1 ? 1 : -1, im = xs(&x) & 1 ? 1 : -1;

            if (!c || fabs(c * 312500.0) >= s->rate / 2) {
                continue;
            }
            ph = (uint32_t)(-(int64_t)cp) * d;
            for (unsigned i = 0; i < sym; i++, ph += d) {
                o[2 * i] += re * lut[ph >> 20][0] - im * lut[ph >> 20][1];
                o[2 * i + 1] += re * lut[ph >> 20][1] + im * lut[ph >> 20][0];
            }
        }
    }
    for (unsigned i = 0; i < 2 * s->ofdm_len; i++) {
        p += s->ofdm[i] * s->ofdm[i];
    }
    p = sqrt(p / s->ofdm_len);
    for (unsigned i = 0; i < 2 * s->ofdm_len; i++) {
        s->ofdm[i] /= p;
    }
}

/* its next frame: a beacon each 102.4 ms, other traffic between (25
 * frames a second, 60 µs to 1.46 ms long), each 16 µs or more after the
 * last */
static void wifi_next(Emitter *e)
{
    double u = (xs(&e->rng) + 1.0) / 4294967297.0;
    int64_t start = e->off + 16 * PS_US - (int64_t)(log(u) * 40000) * PS_US;
    int64_t len;

    if (start >= e->beacon) {
        start = MAX(e->beacon, e->off + 16 * PS_US);
        e->beacon += 102400 * PS_US;
        len = 400 * PS_US;
    } else {
        len = (60 + xs(&e->rng) % 1400) * PS_US;
    }
    e->on = start;
    e->off = start + len;
}

static void em_wifi(MT7921Sdr *s, Emitter *e, float *iq, unsigned n,
                    float a, uint32_t d, int64_t t0, int64_t step)
{
    int64_t t1 = t0 + n * step;

    while (e->on < t1) {
        if (e->off > t0 && a) {
            unsigned i0 = e->on <= t0 ? 0 : (e->on - t0 + step - 1) / step;
            unsigned i1 = e->off >= t1 ? n : (e->off - t0 + step - 1) / step;
            uint64_t j = (t0 + i0 * step - e->on) / step;
            uint32_t ph = e->ph + i0 * d;

            for (unsigned i = i0; i < i1; i++, j++, ph += d) {
                const float *w = s->ofdm + 2 * (j % s->ofdm_len);
                float c = lut[ph >> 20][0], sn = lut[ph >> 20][1];

                iq[2 * i] += a * (w[0] * c - w[1] * sn);
                iq[2 * i + 1] += a * (w[0] * sn + w[1] * c);
            }
        }
        if (e->off > t1) {
            break;
        }
        wifi_next(e);
    }
    e->ph += n * d;
}

/* a half-line's pulse in PAL's field blanking (line @l, 1 to 625; @half
 * its second half): 'e' equalizing, 'b' broad, '-' none, else 0 */
static char pal_pulse(unsigned l, bool half)
{
    switch (l) {
    case 1: case 2: case 314: case 315:
        return 'b';
    case 3:
        return half ? 'e' : 'b';
    case 313:
        return half ? 'b' : 'e';
    case 4: case 5: case 311: case 312: case 316: case 317: case 624: case 625:
        return 'e';
    case 318:
        return half ? '-' : 'e';
    case 623:
        return half ? 'e' : 0;
    }
    return 0;
}

/* PAL's composite at @pos (ps) into line @l, white 1 and sync -0.43: the
 * colour bars (75 %), a box moving across, a grey ramp; @sc the
 * subcarrier (cos, sin) */
static float pal(unsigned l, uint32_t pos, const float *sc, uint64_t frame)
{
    const float sync = -0.3f / 0.7f;
    char p = pal_pulse(l, pos >= HALF_PS);
    uint32_t x = pos % HALF_PS;
    bool sw = l & 1;                            /* (PAL's V switch) */
    float u, r, y, cu, cv;

    if (p) {
        return p == 'e' ? (x < 2350000 ? sync : 0) :
               p == 'b' ? (x < HALF_PS - 4700000 ? sync : 0) : 0;
    }
    if (pos < 4700000) {
        return sync;
    }
    if (pos >= 5600000 && pos < 7850000) {      /* the burst: -U, +-V */
        return l <= 6 || (l >= 310 && l <= 319) || l >= 622 ? 0 :
               0.214f * 0.70711f * (-sc[1] + (sw ? -sc[0] : sc[0]));
    }
    if (pos < 10500000 || pos >= 62500000) {
        return 0;
    }
    if (l >= 23 && l <= 310) {
        r = (l - 23) / 288.0f;
    } else if (l >= 336 && l <= 623) {
        r = (l - 336) / 288.0f;
    } else {
        return 0;
    }
    u = (pos - 10500000) / 52000000.0f;
    if (r < 0.62f) {
        const float *b = bars[MIN((int)(u * 8), 7)];

        y = b[0];
        cu = b[1];
        cv = b[2];
    } else if (r < 0.75f) {
        float bx = (frame % 100) * 0.009f;

        y = u >= bx && u < bx + 0.1f;
        cu = cv = 0;
    } else {
        y = u;
        cu = cv = 0;
    }
    return y + cu * sc[1] + (sw ? -cv : cv) * sc[0];
}

static void em_fpv(MT7921Sdr *s, Emitter *e, float *iq, unsigned n,
                   float a, double off, int64_t t0, int64_t step)
{
    uint64_t frame = t0 / FRAME_PS, x = t0 % FRAME_PS;
    unsigned line = x / LINE_PS;
    uint32_t pos = x % LINE_PS, dsc = phase_step(PAL_FSC, s->rate);
    double k = 4294967296.0 / s->rate, f0 = (off - 0.4 * FPV_DEV) * k;
    double fk = 1.4 * FPV_DEV * k;              /* (sync -DEV, white +DEV) */
    uint32_t ph = e->ph, sc = e->sc;

    if (!a) {
        e->sc += n * dsc;
        return;
    }
    for (unsigned i = 0; i < n; i++, sc += dsc) {
        float c = pal(line + 1, pos, lut[sc >> 20], frame);

        ph += (uint32_t)(int64_t)(f0 + fk * c);
        iq[2 * i] += a * lut[ph >> 20][0];
        iq[2 * i + 1] += a * lut[ph >> 20][1];
        pos += step;
        if (pos >= LINE_PS) {
            pos -= LINE_PS;
            if (++line == 625) {
                line = 0;
                frame++;
            }
        }
    }
    e->ph = ph;
    e->sc = sc;
}

/* what the ADC has of the scene, @n samples on from s->t */
static void scene(MT7921Sdr *s, float *iq, unsigned n)
{
    int64_t step = llround(1e12 / s->rate);
    int64_t t0 = s->go_ns * 1000 + (int64_t)s->t * step;
    double width = filter_width(s), gain = gain_codes(s), peak = -200;
    double lvl[EMITTERS_MAX];
    float sg, dc;
    uint32_t x = s->noise_rng;

    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];
        double off = e->hz - s->centre;

        lvl[i] = -INFINITY;
        if (fabs(off) - e->bw / 2 < s->rate / 2) {
            lvl[i] = e->dbm + filter_db(off, width);
            peak = MAX(peak, lvl[i]);
        }
    }
    if (isnan(gain)) {                          /* the chip's AGC */
        gain = MAX(MIN(AGC_GAIN, AGC_PEAK - LEVEL_K - peak), 0);
    }
    sg = amp(-174 + 10 * log10(s->rate) + NOISE_FIGURE, gain) * M_SQRT1_2;
    dc = amp(-84, gain);                        /* (the LO's leak) */
    for (unsigned i = 0; i < n; i++) {
        xs(&x);
        iq[2 * i] = sg * gauss[x >> 20] + dc;
        iq[2 * i + 1] = sg * gauss[(x >> 8) & 0xfff] - 0.6f * dc;
    }
    s->noise_rng = x;
    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];
        double off = e->hz - s->centre;
        float a = isfinite(lvl[i]) ? amp(lvl[i], gain) : 0;
        uint32_t d = phase_step(off, s->rate);

        switch (e->kind) {
        case EM_TONE:
            if (a) {
                em_tone(e, iq, n, a, d);
            }
            break;
        case EM_WIFI:
            em_wifi(s, e, iq, n, a, d, t0, step);
            break;
        case EM_FPV:
            em_fpv(s, e, iq, n, a, off, t0, step);
            break;
        case EM_IQ:
            if (a) {
                em_iq(s, e, iq, n, a, d);
            }
            break;
        }
    }
    s->t += n;
}

static void scene_start(MT7921Sdr *s)
{
    int64_t t = s->go_ns * 1000;

    if (s->ofdm_rate != s->rate) {
        ofdm_make(s);
    }
    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];

        if (e->kind == EM_WIFI) {
            e->on = e->off = t;
            e->beacon = t + (xs(&e->rng) % 102400) * PS_US;
        }
        if (e->kind == EM_IQ) {
            e->pos = 0;                         /* (from its start) */
        }
    }
}

static void scene_add(MT7921Sdr *s, EmKind kind, double hz, double dbm,
                      double bw)
{
    Emitter *e;

    if (s->n_em == EMITTERS_MAX) {
        return;
    }
    e = &s->em[s->n_em++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->hz = hz;
    e->dbm = dbm;
    e->bw = bw;
    e->rng = 0x51ed27 + 977 * s->n_em;
}

/*
 * A scene of one's own (the chip's "sdr-scene": run --sdr-scene FILE), in
 * place of the built-in one's carriers and FPV transmitter; the Wi-Fi
 * model's networks stay. A line an emitter, its centre in MHz and its level
 * at the antenna in dBm, "#" to the line's end a comment:
 *
 *     tone MHZ DBM                     a carrier
 *     wifi MHZ DBM                     an 802.11 transmitter, 20 MHz wide:
 *                                      a network's frames (a beacon every
 *                                      102.4 ms, other traffic)
 *     fpv MHZ DBM                      an analog FPV transmitter: FM, PAL
 *                                      colour bars
 *     iq MHZ DBM FILE RATE [FORMAT]    a recording at RATE samples a second,
 *                                      I and Q interleaved (cs16 unless
 *                                      told: cs8, cu8, cf32; little-endian),
 *                                      its file relative to the scene's;
 *                                      played over and over from each start
 *                                      of a capture, its power DBM on
 *                                      average, its middle at MHZ
 *
 * A recording is taken as it comes, linearly between its samples: what it
 * has beyond the capture's span folds in, as no filter takes it out first.
 */
static bool scene_line(MT7921Sdr *s, const char *dir, char **w, int n,
                       Error **errp)
{
    static const char *const kinds[] = { "tone", "wifi", "fpv", "iq" };
    static const char *const fmts[] = { "cs16", "cs8", "cu8", "cf32" };
    static const int sample_bytes[] = { 4, 2, 2, 8 };
    double mhz, dbm, rate;
    char *end;
    int kind = -1, fmt = IQ_CS16;
    Emitter *e;

    for (int i = 0; i < ARRAY_SIZE(kinds); i++) {
        if (!strcmp(w[0], kinds[i])) {
            kind = i;
        }
    }
    if (kind < 0 || n < 3 || (kind != EM_IQ && n != 3) ||
        (kind == EM_IQ && n != 5 && n != 6)) {
        error_setg(errp, "tone|wifi|fpv MHZ DBM, or iq MHZ DBM FILE RATE "
                   "[cs16|cs8|cu8|cf32]");
        return false;
    }
    mhz = g_ascii_strtod(w[1], &end);
    if (*end || !(mhz > 0)) {
        error_setg(errp, "%s: not a frequency in MHz", w[1]);
        return false;
    }
    dbm = g_ascii_strtod(w[2], &end);
    if (*end || !isfinite(dbm)) {
        error_setg(errp, "%s: not a level in dBm", w[2]);
        return false;
    }
    if (s->n_em == EMITTERS_MAX) {
        error_setg(errp, "more than %d emitters", EMITTERS_MAX);
        return false;
    }
    if (kind == EM_IQ) {
        g_autofree char *path = g_path_is_absolute(w[3]) ? g_strdup(w[3]) :
                                g_build_filename(dir, w[3], NULL);
        GError *gerr = NULL;
        GMappedFile *f;
        Emitter rec = { 0 };
        double p = 0;
        size_t len;

        rate = g_ascii_strtod(w[4], &end);
        if (*end || !(rate >= 1000 && rate <= 1e9)) {
            error_setg(errp, "%s: not a rate in samples a second", w[4]);
            return false;
        }
        if (n == 6) {
            fmt = -1;
            for (int i = 0; i < ARRAY_SIZE(fmts); i++) {
                if (!strcmp(w[5], fmts[i])) {
                    fmt = i;
                }
            }
            if (fmt < 0) {
                error_setg(errp, "%s: cs16, cs8, cu8 or cf32", w[5]);
                return false;
            }
        }
        f = g_mapped_file_new(path, false, &gerr);
        if (!f) {
            error_setg(errp, "%s: %s", path, gerr->message);
            g_error_free(gerr);
            return false;
        }
        len = g_mapped_file_get_length(f) / sample_bytes[fmt];
        if (len < 2) {
            error_setg(errp, "%s: not two samples of %s", path, fmts[fmt]);
            g_mapped_file_unref(f);
            return false;
        }
        rec.rec = f;
        rec.fmt = fmt;
        rec.len = len;
        for (size_t k = 0; k < len; k++) {      /* (its power, to 1) */
            float i, q;

            iq_at(&rec, k, &i, &q);
            p += (double)i * i + (double)q * q;
        }
        if (!(p > 0) || !isfinite(p)) {
            error_setg(errp, "%s: silent, or not %s", path, fmts[fmt]);
            g_mapped_file_unref(f);
            return false;
        }
        scene_add(s, EM_IQ, mhz * 1e6, dbm, rate);
        e = &s->em[s->n_em - 1];
        e->rec = f;
        e->fmt = fmt;
        e->len = len;
        e->scale = 1 / sqrt(p / len);
        return true;
    }
    scene_add(s, kind, mhz * 1e6, dbm, kind == EM_WIFI ? 20e6 :
              kind == EM_FPV ? 18e6 : 0);
    return true;
}

bool mt7921_sdr_scene(MT7921Sdr *s, const char *path, Error **errp)
{
    g_autofree char *text = NULL, *dir = g_path_get_dirname(path);
    g_auto(GStrv) lines = NULL;
    GError *gerr = NULL;
    int n_lines = 0;

    if (!g_file_get_contents(path, &text, NULL, &gerr)) {
        error_setg(errp, "sdr-scene: %s", gerr->message);
        g_error_free(gerr);
        return false;
    }
    s->n_em = 0;                                /* (the built-in one's off) */
    lines = g_strsplit(text, "\n", -1);
    for (char **l = lines; *l; l++) {
        g_auto(GStrv) w = NULL;
        char *hash = strchr(*l, '#');
        int n = 0;
        Error *err = NULL;

        n_lines++;
        if (hash) {
            *hash = 0;
        }
        g_strdelimit(*l, "\t\r", ' ');
        w = g_strsplit(g_strstrip(*l), " ", -1);
        for (char **x = w; *x; x++) {           /* (the words, no blanks) */
            if (**x) {
                w[n++] = *x;
            } else {
                g_free(*x);
            }
        }
        w[n] = NULL;
        if (n && !scene_line(s, dir, w, n, &err)) {
            error_propagate_prepend(errp, err, "sdr-scene: %s, line %d: ",
                                    path, n_lines);
            return false;
        }
    }
    return true;
}

void mt7921_sdr_set_speed(MT7921Sdr *s, double speed)
{
    s->speed = speed;
}

void mt7921_sdr_add_wifi(MT7921Sdr *s, unsigned mhz, double dbm)
{
    scene_add(s, EM_WIFI, mhz * 1e6, dbm, 20e6);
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
    scene_start(s);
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

    tables_make();
    s->dev = dev;
    s->regs = regs;
    s->pace = timer_new_ns(QEMU_CLOCK_VIRTUAL, sdr_pace, s);
    s->buf = g_malloc(AGG_MAX + EVENT_MAX);
    s->pend = g_malloc(EVENT_MAX);
    s->noise_rng = 0x2545f491;
    s->rate = 40e6;
    s->speed = 1;
    mt7921_sdr_reset(s, true);
    scene_add(s, EM_TONE, 2425e6, -62, 0);
    scene_add(s, EM_TONE, 2452.5e6, -74, 0);
    scene_add(s, EM_TONE, 5500e6, -68, 0);
    scene_add(s, EM_FPV, 5800e6, -48, 18e6);
    return s;
}
