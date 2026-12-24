/*
 * A sound output of the machine's, into QEMU's audio
 *
 * The frames come at the pace of virtual time (a SAI's frame clock) and go
 * at the PC's: a ring of 200 ms takes up the difference, and full, its
 * oldest go. The voice is open at the frames' rate, and again at another
 * when that changes. It is active while frames come, and for 200 ms after
 * the last: QEMU's wav backend writes only then. Two outputs with one
 * audiodev (the codec's, the HDMI monitor's) are mixed there.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "fo_voice.h"

#define IDLE_NS         200000000       /* the voice stays on, after */

/* QEMU's audio has room for @free_b bytes */
static void voice_out(void *opaque, int free_b)
{
    FoVoice *v = opaque;
    int frames = MIN(free_b / 4, v->count);

    while (frames > 0) {
        int chunk = MIN(frames, FO_VOICE_RING - v->head);
        int got = audio_be_write(v->be, v->out, &v->ring[2 * v->head],
                                 chunk * 4) / 4;

        v->head = (v->head + got) % FO_VOICE_RING;
        v->count -= got;
        frames -= got;
        if (got < chunk) {
            break;
        }
    }
    if (!v->count && v->active &&
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - v->last_ns > IDLE_NS) {
        v->active = false;              /* (nothing played for a while) */
        audio_be_set_active_out(v->be, v->out, false);
    }
}

void fo_voice_reset(FoVoice *v)
{
    if (v->out && v->active) {
        audio_be_set_active_out(v->be, v->out, false);
    }
    v->active = false;
    v->head = v->count = 0;
}

void fo_voice_put(FoVoice *v, const int16_t *lr, int frames, int hz)
{
    if (!v->be || hz <= 0) {
        return;
    }
    if (hz != v->hz) {
        struct audsettings as = {
            .freq = hz, .nchannels = 2, .fmt = AUDIO_FORMAT_S16,
            .big_endian = false,
        };

        fo_voice_reset(v);
        v->out = audio_be_open_out(v->be, v->out, v->name, v, voice_out, &as);
        v->hz = hz;
    }
    if (!v->out) {
        return;
    }
    for (int i = 0; i < frames; i++) {
        int at;

        if (v->count == FO_VOICE_RING) {    /* (no one takes them) */
            v->head = (v->head + 1) % FO_VOICE_RING;
            v->count--;
        }
        at = (v->head + v->count++) % FO_VOICE_RING;
        v->ring[2 * at] = lr[2 * i];
        v->ring[2 * at + 1] = lr[2 * i + 1];
    }
    v->last_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (!v->active) {
        v->active = true;
        audio_be_set_active_out(v->be, v->out, true);
    }
}

void fo_voice_init(FoVoice *v, const char *name)
{
    Error *err = NULL;

    v->name = name;
    if (!audio_be_check(&v->be, &err)) {
        warn_report_err(err);           /* (no sound, but it runs) */
        v->be = NULL;
    }
}
