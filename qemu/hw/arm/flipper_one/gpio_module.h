/*
 * A module on the Flipper One's GPIO port (gpio_module.c): Flipper's LoRa
 * module, or one of its builder's own, as a file describes it
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_GPIO_MODULE_H
#define HW_ARM_FLIPPER_ONE_GPIO_MODULE_H

#include "rp2350.h"

#define FO_MODULE_PORTS 4               /* its hub's */

struct FoModule;
struct USBDevice;

typedef struct FoModulePort {
    struct FoModule *m;
    int n;                              /* 1 ... 4, as its hub counts */
    struct USBDevice *dev;              /* what is on it, or NULL */
    int power, reset;                   /* the RP2350's GPIOs that switch its
                                           supply (high: on) and hold it in
                                           reset (low); -1: none */
    bool on;                            /* it has its supply, and runs */
    int draw_ma;                        /* ... and draws */
    int start_ms;                       /* ... on USB so long after */
    QEMUTimer *start;
} FoModulePort;

typedef struct FoModule {
    Object *owner;
    struct USBBus *usb;                 /* the port's: USB1, "1.1" on it */
    const char *bootrom;
    Clock *sysclk;
    RP2350State mcu;                    /* its RP2350, if it has one */
    bool has_mcu;
    DeviceState *mcu_usb;               /* ... on USB */
    DeviceState *radio;                 /* the LoRa module's SX1262 */
    struct USBDevice *hub;              /* a USB2514B, if it has one */
    FoModulePort port[FO_MODULE_PORTS];
    int draw_ma;                        /* what it draws besides its ports */
} FoModule;

/* the LoRa module: its RP2350's flash and OTP images, its air's chardev */
void fo_module_lora(FoModule *m, const char *flash, const char *otp,
                    const char *air);
/* one of its builder's own, from a file */
void fo_module_custom(FoModule *m, const char *path);

/* ina3221.c: a power monitor's three channels: what each measures (@fn: the
 * module's supply, 0, or a port's), with its shunt */
struct I2CSlave;
void ina3221_attach(struct I2CSlave *dev,
                    void (*fn)(void *opaque, int port, int *mv, int *ma),
                    void *opaque, const int port[3],
                    const uint32_t shunt_uohm[3]);

#endif
