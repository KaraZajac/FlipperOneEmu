/*
 * What is on the air around the Flipper One: carriers, Wi-Fi networks, an
 * analog FPV transmitter, a broadcast station, a remote control, recordings,
 * each at the level an antenna would have it
 *
 * A receiver (mt7921_sdr.c, usb_hackrf.c) reads it at its own centre, rate,
 * filter and gain: thermal noise by its noise figure, its LO's leak at DC,
 * then every emitter whose signal reaches into its rate, 45 dB down where
 * its channel filter is shut. The built-in scene:
 * - carriers at 2425 and 2452.5 MHz and at 5500 MHz;
 * - an analog FPV transmitter on F4 (5800 MHz), FM (4 MHz deviation) with
 *   PAL colour bars, a box moving across and a grey ramp;
 * - an FM broadcast station at 100.1 MHz: a 1 kHz tone, 37.5 kHz of
 *   deviation, and a stereo station's 19 kHz pilot;
 * - a remote control at 433.92 MHz, on-off keyed, as the common 24-bit
 *   encoders send (EV1527, PT2262: 350 us a step): the code 0x123458, its
 *   key held for half a second every two.
 * The Wi-Fi model's networks come from the chip (OFDM frames, a beacon every
 * 102.4 ms and other traffic); a scene of one's own replaces the built-in
 * one's emitters (rf_scene_load()).
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "rf_scene.h"

#define PS_US           1000000LL       /* ps in a µs */
#define LINE_PS         64000000u       /* a PAL line */
#define HALF_PS         32000000u
#define FRAME_PS        (625ULL * LINE_PS)
#define PAL_FSC         4433618.75
#define FPV_DEV         4e6             /* FM's deviation, Hz */

/* the broadcast station's: a tone and the pilot, each its deviation, Hz */
#define FM_TONE         1000.0
#define FM_TONE_DEV     37500.0
#define FM_PILOT        19000.0
#define FM_PILOT_DEV    6750.0

/* the remote's: a step; a frame's, 32 of its sync and 4 a bit; its key's
 * turn, 11 frames of every 2 s */
#define OOK_STEP_PS     (350 * PS_US)
#define OOK_CODE        0x123458u
#define OOK_BITS        24
#define OOK_FRAME       (32 + 4 * OOK_BITS)
#define OOK_FRAMES      11
#define OOK_TURN_PS     (2000000 * PS_US)

typedef enum { EM_TONE, EM_WIFI, EM_FPV, EM_FM, EM_OOK, EM_IQ } EmKind;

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
    uint32_t sc;                        /* FPV: its colour subcarrier; FM:
                                           its tone, */
    uint32_t pilot;                     /* ... and its pilot */
    GMappedFile *rec;                   /* IQ: its recording */
    IqFormat fmt;                       /* ... its samples' format */
    size_t len;                         /* ... how many */
    float scale;                        /* ... to a power of 1 */
    double pos;                         /* ... where it is, in samples */
} Emitter;

#define EMITTERS_MAX    32

struct RfScene {
    Emitter em[EMITTERS_MAX];
    int n_em;
    uint32_t noise_rng;
    float *ofdm;                        /* an OFDM frame's I/Q at a rate */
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

/* the filter's response @off from the centre (flat to 0.45 of its width,
 * 45 dB down from 0.75) */
static double filter_db(double off, double width)
{
    double x = fabs(off) / width;

    return x <= 0.45 ? 0 : x >= 0.75 ? -45 : -45 * (x - 0.45) / 0.30;
}

/* a carrier of @dbm's amplitude in the ADC's units */
static float amp(const RfRx *rx, double dbm, double gain)
{
    return rx->full * pow(10, (dbm + gain + rx->level) / 20);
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
static void em_iq(Emitter *e, double rate, float *iq, unsigned n, float a,
                  uint32_t d)
{
    double step = e->bw / rate, pos = e->pos;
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
 * cyclic prefix), 52 subcarriers of random QPSK, a power of 1; those within
 * the rate, with their share of it */
static void ofdm_make(RfScene *s, double rate)
{
    unsigned sym = MAX(lround(rate * 4e-6), 1), cp = sym / 5, n_sym = 100;
    int in = 0;
    uint32_t x = 0x1234567;
    double p = 0;

    g_free(s->ofdm);
    s->ofdm_len = sym * n_sym;
    s->ofdm = g_new0(float, 2 * s->ofdm_len);
    s->ofdm_rate = rate;
    for (unsigned k = 0; k < n_sym; k++) {
        float *o = s->ofdm + 2 * k * sym;

        for (int c = -26; c <= 26; c++) {
            uint32_t d = phase_step(c * 312500.0, rate), ph;
            float re = xs(&x) & 1 ? 1 : -1, im = xs(&x) & 1 ? 1 : -1;

            if (!c || fabs(c * 312500.0) >= rate / 2) {
                continue;
            }
            in += !k;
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
    if (!in) {                                  /* (between two of them) */
        return;
    }
    p = sqrt(p / s->ofdm_len * 52 / in);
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

static void em_wifi(RfScene *s, Emitter *e, float *iq, unsigned n,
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

static void em_fpv(Emitter *e, double rate, float *iq, unsigned n, float a,
                   double off, int64_t t0, int64_t step)
{
    uint64_t frame = t0 / FRAME_PS, x = t0 % FRAME_PS;
    unsigned line = x / LINE_PS;
    uint32_t pos = x % LINE_PS, dsc = phase_step(PAL_FSC, rate);
    double k = 4294967296.0 / rate, f0 = (off - 0.4 * FPV_DEV) * k;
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

/* a broadcast station: FM, a tone and a pilot */
static void em_fm(Emitter *e, double rate, float *iq, unsigned n, float a,
                  uint32_t d)
{
    double k = 4294967296.0 / rate;
    uint32_t dt = phase_step(FM_TONE, rate), dp = phase_step(FM_PILOT, rate);
    uint32_t ph = e->ph, tone = e->sc, pilot = e->pilot;

    for (unsigned i = 0; i < n; i++, tone += dt, pilot += dp) {
        double f = FM_TONE_DEV * lut[tone >> 20][1] +
                   FM_PILOT_DEV * lut[pilot >> 20][1];

        ph += d + (uint32_t)(int64_t)(f * k);
        iq[2 * i] += a * lut[ph >> 20][0];
        iq[2 * i + 1] += a * lut[ph >> 20][1];
    }
    e->ph = ph;
    e->sc = tone;
    e->pilot = pilot;
}

/* the remote's carrier at @step of its turn: a frame starts with its sync (a
 * step on, 31 off), then its bits, a 1 three steps on and one off, a 0 one
 * on and three off */
static bool ook_on(uint64_t step)
{
    unsigned k = step % OOK_FRAME, bit;

    if (step >= OOK_FRAMES * OOK_FRAME) {
        return false;                           /* (its key let go) */
    }
    if (k < 32) {
        return k == 0;
    }
    k -= 32;
    bit = (OOK_CODE >> (OOK_BITS - 1 - k / 4)) & 1;
    return k % 4 < (bit ? 3 : 1);
}

/* a remote control: its carrier, on and off */
static void em_ook(Emitter *e, float *iq, unsigned n, float a, uint32_t d,
                   int64_t t0, int64_t step)
{
    for (unsigned i = 0; i < n; ) {
        int64_t t = (t0 + i * step) % OOK_TURN_PS;
        int64_t left = OOK_STEP_PS - t % OOK_STEP_PS;
        unsigned run = MIN((left + step - 1) / step, n - i);

        if (ook_on(t / OOK_STEP_PS)) {
            uint32_t ph = e->ph + i * d;

            for (unsigned k = i; k < i + run; k++, ph += d) {
                iq[2 * k] += a * lut[ph >> 20][0];
                iq[2 * k + 1] += a * lut[ph >> 20][1];
            }
        }
        i += run;
    }
    e->ph += n * d;
}

void rf_scene_read(RfScene *s, const RfRx *rx, int64_t ps, float *iq,
                   unsigned n)
{
    int64_t step = llround(1e12 / rx->rate);
    double gain = rx->gain, peak = -200;
    double lvl[EMITTERS_MAX];
    float sg, dc;
    uint32_t x = s->noise_rng;

    if (s->ofdm_rate != rx->rate) {
        ofdm_make(s, rx->rate);
    }
    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];
        double off = e->hz - rx->centre;

        lvl[i] = -INFINITY;
        if (fabs(off) - e->bw / 2 < rx->rate / 2) {
            lvl[i] = e->dbm + filter_db(off, rx->width);
            peak = MAX(peak, lvl[i]);
        }
    }
    if (isnan(gain)) {                          /* the receiver's AGC */
        gain = MAX(MIN(rx->agc_max, rx->agc_peak - rx->level - peak), 0);
    }
    sg = hypot(amp(rx, -174 + 10 * log10(rx->rate) + rx->noise_figure, gain),
               rx->adc_noise) * M_SQRT1_2;
    dc = amp(rx, rx->leak, gain);               /* (the LO's leak) */
    for (unsigned i = 0; i < n; i++) {
        xs(&x);
        iq[2 * i] = sg * gauss[x >> 20] + dc;
        iq[2 * i + 1] = sg * gauss[(x >> 8) & 0xfff] - 0.6f * dc;
    }
    s->noise_rng = x;
    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];
        double off = e->hz - rx->centre;
        float a = isfinite(lvl[i]) ? amp(rx, lvl[i], gain) : 0;
        uint32_t d = phase_step(off, rx->rate);

        switch (e->kind) {
        case EM_TONE:
            if (a) {
                em_tone(e, iq, n, a, d);
            }
            break;
        case EM_WIFI:
            em_wifi(s, e, iq, n, a, d, ps, step);
            break;
        case EM_FPV:
            em_fpv(e, rx->rate, iq, n, a, off, ps, step);
            break;
        case EM_FM:
            if (a) {
                em_fm(e, rx->rate, iq, n, a, d);
            }
            break;
        case EM_OOK:
            if (a) {
                em_ook(e, iq, n, a, d, ps, step);
            }
            break;
        case EM_IQ:
            if (a) {
                em_iq(e, rx->rate, iq, n, a, d);
            }
            break;
        }
    }
}

void rf_scene_start(RfScene *s, double rate, int64_t ps)
{
    if (s->ofdm_rate != rate) {
        ofdm_make(s, rate);
    }
    for (int i = 0; i < s->n_em; i++) {
        Emitter *e = &s->em[i];

        if (e->kind == EM_WIFI) {
            e->on = e->off = ps;
            e->beacon = ps + (xs(&e->rng) % 102400) * PS_US;
        }
        if (e->kind == EM_IQ) {
            e->pos = 0;                         /* (from its start) */
        }
    }
}

static void scene_add(RfScene *s, EmKind kind, double hz, double dbm,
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
 * A scene of one's own (run --sdr-scene FILE: the Wi-Fi chip's "sdr-scene",
 * a HackRF's "scene"), in place of the built-in one's emitters; the Wi-Fi
 * model's networks stay. A line an emitter, its centre in MHz and its level
 * at the antenna in dBm, "#" to the line's end a comment:
 *
 *     tone MHZ DBM                     a carrier
 *     wifi MHZ DBM                     an 802.11 transmitter, 20 MHz wide:
 *                                      a network's frames (a beacon every
 *                                      102.4 ms, other traffic)
 *     fpv MHZ DBM                      an analog FPV transmitter: FM, PAL
 *                                      colour bars
 *     fm MHZ DBM                       a broadcast station: FM, a 1 kHz tone
 *                                      and a stereo pilot
 *     ook MHZ DBM                      a remote control: on-off keyed, the
 *                                      24-bit code 0x123458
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
static bool scene_line(RfScene *s, const char *dir, char **w, int n,
                       Error **errp)
{
    static const char *const kinds[] = { "tone", "wifi", "fpv", "fm", "ook",
                                         "iq" };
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
        error_setg(errp, "tone|wifi|fpv|fm|ook MHZ DBM, or iq MHZ DBM FILE "
                   "RATE [cs16|cs8|cu8|cf32]");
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
              kind == EM_FPV ? 18e6 : kind == EM_FM ? 200e3 : 0);
    return true;
}

bool rf_scene_load(RfScene *s, const char *path, Error **errp)
{
    g_autofree char *text = NULL, *dir = g_path_get_dirname(path);
    g_auto(GStrv) lines = NULL;
    GError *gerr = NULL;
    int n_lines = 0;

    if (!g_file_get_contents(path, &text, NULL, &gerr)) {
        error_setg(errp, "the RF scene: %s", gerr->message);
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
            error_propagate_prepend(errp, err, "the RF scene: %s, line %d: ",
                                    path, n_lines);
            return false;
        }
    }
    return true;
}

void rf_scene_wifi(RfScene *s, double hz, double dbm)
{
    scene_add(s, EM_WIFI, hz, dbm, 20e6);
}

void rf_scene_builtin(RfScene *s)
{
    scene_add(s, EM_TONE, 2425e6, -62, 0);
    scene_add(s, EM_TONE, 2452.5e6, -74, 0);
    scene_add(s, EM_TONE, 5500e6, -68, 0);
    scene_add(s, EM_FPV, 5800e6, -48, 18e6);
    scene_add(s, EM_FM, 100.1e6, -50, 200e3);
    scene_add(s, EM_OOK, 433.92e6, -45, 0);
}

RfScene *rf_scene_new(void)
{
    RfScene *s = g_new0(RfScene, 1);

    tables_make();
    s->noise_rng = 0x2545f491;
    return s;
}
