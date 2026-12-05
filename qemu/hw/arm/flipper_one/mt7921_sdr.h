/*
 * The MT7921 as BirriaSDR has it: a receiver (mt7921_sdr.c), the parts of
 * the chip's model (mt7921.c) it takes its traffic from
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef HW_ARM_FLIPPER_ONE_MT7921_SDR_H
#define HW_ARM_FLIPPER_ONE_MT7921_SDR_H

#include "hw/usb/usb.h"

typedef struct MT7921Sdr MT7921Sdr;

/* the receiver of @dev, whose registers are @regs (address → value) */
MT7921Sdr *mt7921_sdr_new(USBDevice *dev, GHashTable *regs);

/* its sample clock, real time's share (0 to 1: slower, for a slower
 * emulated CPU) */
void mt7921_sdr_set_speed(MT7921Sdr *s, double speed);

/* a Wi-Fi network in its scene: its channel's centre, MHz, and its level */
void mt7921_sdr_add_wifi(MT7921Sdr *s, unsigned mhz, double dbm);

/* a scene from a file, in place of the built-in one's emitters (before the
 * Wi-Fi networks are added) */
bool mt7921_sdr_scene(MT7921Sdr *s, const char *path, Error **errp);

/* a register it answers for (true), and every one written, once stored */
bool mt7921_sdr_read(MT7921Sdr *s, uint32_t a, uint32_t *v);
void mt7921_sdr_write(MT7921Sdr *s, uint32_t a, uint32_t v);

/* the boot ROM's download: TARGET_ADDRESS_LEN, then FW_SCATTER's data
 * (on OUT 0x04: a 4-byte length, the bytes); FW_START, true if it starts
 * a program the model knows (whose ACK is the caller's to send) */
void mt7921_sdr_target(MT7921Sdr *s, uint32_t addr, uint32_t len,
                       uint32_t mode);
void mt7921_sdr_download(MT7921Sdr *s, const uint8_t *b, int n);
bool mt7921_sdr_start(MT7921Sdr *s, uint32_t option, uint32_t addr);

/* IN 0x84 with nothing else queued: true if the program's events filled
 * @p, else NAK it (the endpoint is woken when there are some) */
bool mt7921_sdr_in(MT7921Sdr *s, USBPacket *p);

/* the WFSYS reset, a USB one (its program stopped), or the chip powered
 * off or on (its RF registers too) */
void mt7921_sdr_reset(MT7921Sdr *s, bool power);

#endif
