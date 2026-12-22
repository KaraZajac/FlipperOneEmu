/*
 * TI INA3221: three channels of current and voltage, on I2C
 *
 * A GPIO module's (gpio_module.c), on its supply and its ports'. 16-bit
 * registers, most significant byte first; a write's first byte points at
 * one, which a read repeats. As the datasheet has them (SBOS576):
 *   0x00        configuration: the channels on (bits 14-12), the averaging,
 *               the conversion times, the mode; bit 15 resets
 *   0x01, 0x02  channel 1's shunt voltage, 40 uV a step in bits 15-3, and
 *               its bus voltage, 8 mV a step there; 0x03 to 0x06 the others'
 *   0x07-0x0c   the limits; 0x0e, 0x0f, 0x10, 0x11: as written (the alerts
 *               are not modelled)
 *   0x0d        the shunt voltages of the channels chosen in 0x0f, summed
 *   0xfe, 0xff  "TI", 0x3220
 * A channel measures as it is read; one that is off keeps what it had.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/module.h"
#include "hw/i2c/i2c.h"
#include "gpio_module.h"

#define TYPE_INA3221 "ina3221"
OBJECT_DECLARE_SIMPLE_TYPE(Ina3221State, INA3221)

#define NCH             3
#define R_CONFIG        0x00
#define R_SUM           0x0d
#define R_MASK          0x0f
#define NREGS           0x12
#define CONFIG_RESET    0x7127

struct Ina3221State {
    I2CSlave parent_obj;

    void (*fn)(void *opaque, int port, int *mv, int *ma);
    void *opaque;
    int port[NCH];
    uint32_t shunt_uohm[NCH];

    uint16_t regs[NREGS];
    uint8_t ptr, msb;
    int got;                            /* bytes of this write */
    bool low;                           /* a read's second byte is next */
    uint16_t out;
};

static void ina_defaults(Ina3221State *s)
{
    static const uint16_t limits[] = {
        0x7ff8, 0x7ff8, 0x7ff8, 0x7ff8, 0x7ff8, 0x7ff8, 0, 0x7ffe, 0x0002,
        0x2710, 0x2328,
    };

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[R_CONFIG] = CONFIG_RESET;
    memcpy(&s->regs[0x07], limits, sizeof(limits));
}

static void ina_measure(Ina3221State *s, int n)
{
    int mv = 0, ma = 0;
    int64_t steps;

    if (!((s->regs[R_CONFIG] >> (14 - n)) & 1) || !(s->regs[R_CONFIG] & 7)) {
        return;
    }
    if (s->fn) {
        s->fn(s->opaque, s->port[n], &mv, &ma);
    }
    steps = ((int64_t)ma * s->shunt_uohm[n] / 1000 + 20) / 40;     /* 40 uV */
    s->regs[1 + 2 * n] = MIN(MAX(steps, -4096), 4095) * 8;
    s->regs[2 + 2 * n] = MIN(mv / 8, 4095) * 8;
}

static uint16_t ina_read(Ina3221State *s, uint8_t r)
{
    if (r >= 0x01 && r <= 0x06) {
        ina_measure(s, (r - 1) / 2);
    } else if (r == R_SUM) {
        int sum = 0;

        for (int n = 0; n < NCH; n++) {
            if ((s->regs[R_MASK] >> (14 - n)) & 1) {
                ina_measure(s, n);
                sum += (int16_t)s->regs[1 + 2 * n] >> 3;
            }
        }
        s->regs[R_SUM] = sum * 2;
    }
    return r < NREGS ? s->regs[r] : r == 0xfe ? 0x5449 : r == 0xff ? 0x3220 :
           0;
}

static void ina_write(Ina3221State *s, uint8_t r, uint16_t v)
{
    if (r == R_CONFIG && (v & 0x8000)) {
        ina_defaults(s);
    } else if (r == R_CONFIG || (r >= 0x07 && r < NREGS && r != R_SUM)) {
        s->regs[r] = v;
    }
}

static int ina_event(I2CSlave *i2c, enum i2c_event event)
{
    Ina3221State *s = INA3221(i2c);

    s->got = 0;
    s->low = false;
    return 0;
}

static uint8_t ina_recv(I2CSlave *i2c)
{
    Ina3221State *s = INA3221(i2c);

    s->low = !s->low;
    if (s->low) {
        s->out = ina_read(s, s->ptr);
        return s->out >> 8;
    }
    return s->out & 0xff;
}

static int ina_send(I2CSlave *i2c, uint8_t data)
{
    Ina3221State *s = INA3221(i2c);

    switch (s->got++) {
    case 0:
        s->ptr = data;
        break;
    case 1:
        s->msb = data;
        break;
    case 2:
        ina_write(s, s->ptr, s->msb << 8 | data);
        break;
    }
    return 0;
}

void ina3221_attach(I2CSlave *dev,
                    void (*fn)(void *opaque, int port, int *mv, int *ma),
                    void *opaque, const int port[3],
                    const uint32_t shunt_uohm[3])
{
    Ina3221State *s = INA3221(dev);

    s->fn = fn;
    s->opaque = opaque;
    memcpy(s->port, port, sizeof(s->port));
    memcpy(s->shunt_uohm, shunt_uohm, sizeof(s->shunt_uohm));
}

static void ina3221_reset(DeviceState *dev)
{
    ina_defaults(INA3221(dev));
}

static void ina3221_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    dc->desc = "TI INA3221 power monitor";
    device_class_set_legacy_reset(dc, ina3221_reset);
    sc->event = ina_event;
    sc->recv = ina_recv;
    sc->send = ina_send;
}

static const TypeInfo ina3221_info = {
    .name = TYPE_INA3221,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(Ina3221State),
    .class_init = ina3221_class_init,
};

static void ina3221_register_types(void)
{
    type_register_static(&ina3221_info);
}

type_init(ina3221_register_types)
