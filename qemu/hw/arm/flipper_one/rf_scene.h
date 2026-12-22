/*
 * What is on the air around the Flipper One, as its receivers hear it
 * (rf_scene.c): the Wi-Fi chip's as an SDR (mt7921_sdr.c), a HackRF's
 * (usb_hackrf.c), each with a scene of its own of the same emitters
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_RF_SCENE_H
#define HW_ARM_FLIPPER_ONE_RF_SCENE_H

typedef struct RfScene RfScene;

/* a receiver, as it is set */
typedef struct RfRx {
    double centre;                      /* what it is tuned to, Hz */
    double rate;                        /* its samples a second */
    double width;                       /* its channel filter's width, Hz */
    double gain;                        /* dB; NAN: its AGC's, */
    double agc_max;                     /* ... this at the most, */
    double agc_peak;                    /* ... the strongest signal there
                                           (dBFS) */
    double full;                        /* its ADC's full scale */
    double level;                       /* dBFS = dBm + gain + this */
    double noise_figure;                /* dB */
    double adc_noise;                   /* its ADC's own, in its units (rms) */
    double leak;                        /* its LO's leak at DC, dBm */
} RfRx;

/* an empty scene; the built-in one's emitters; a Wi-Fi network on @hz */
RfScene *rf_scene_new(void);
void rf_scene_builtin(RfScene *s);
void rf_scene_wifi(RfScene *s, double hz, double dbm);
/* a scene from a file, in place of the emitters it has */
bool rf_scene_load(RfScene *s, const char *path, Error **errp);
/* a capture at @rate starts, at @ps of the emitters' time */
void rf_scene_start(RfScene *s, double rate, int64_t ps);
/* the @n samples from @ps on (I and Q in turn), in the ADC's units */
void rf_scene_read(RfScene *s, const RfRx *rx, int64_t ps, float *iq,
                   unsigned n);

#endif
