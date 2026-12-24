/*
 * A sound output of the machine's, into QEMU's audio (fo_voice.c)
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FO_VOICE_H
#define HW_ARM_FO_VOICE_H

#include "qemu/audio.h"

#define FO_VOICE_RING   9600            /* frames: 200 ms at 48 kHz */

typedef struct FoVoice {
    AudioBackend *be;                   /* (its owner's "audiodev") */
    const char *name;
    SWVoiceOut *out;
    int hz;                             /* its rate (0: not open yet) */
    bool active;
    int16_t ring[2 * FO_VOICE_RING];
    int head, count;
    int64_t last_ns;                    /* frames last came */
} FoVoice;

/* at its owner's realize: without a backend it stays silent */
void fo_voice_init(FoVoice *v, const char *name);
/* @frames of S16 stereo, @hz a second */
void fo_voice_put(FoVoice *v, const int16_t *lr, int frames, int hz);
void fo_voice_reset(FoVoice *v);

#endif
