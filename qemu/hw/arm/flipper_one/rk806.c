/*
 * Rockchip RK806: the RK3576's PMIC, on its I2C1 at 0x23
 *
 * Registers are bytes, read and written from the address a transfer
 * starts at, onwards. As Linux's rk8xx driver has them:
 *   0x00-0x05  POWER_EN0-5: each regulator's enable in the low nibble,
 *              changed only where the high nibble says (a write mask); the
 *              high nibble reads as 1s, so an enabled regulator reads with
 *              both of its bits set, as the driver checks
 *   0x1a-0x23  BUCK1-10_ON_VSEL, 0x43-0x47 NLDO1-5_ON_VSEL, 0x4e-0x53
 *              PLDO1-6_ON_VSEL: each regulator's voltage, as the driver's
 *              ranges have it (a buck 500 mV and 6.25 mV a step up to code
 *              159, then 1.5 V and 25 mV a step up to 235, 3.4 V above; an
 *              LDO 500 mV and 12.5 mV a step up to 231, 3.4 V above)
 *   0x5a 0x5b  CHIP_NAME and CHIP_VER: 0x80, 0x61 (the ID 0x806x)
 *   0x77 0x79  INT_STS0/1, cleared by writing 1s (nothing raises them yet:
 *              its INT line, GPIO0_A6, stays high)
 * Everything else keeps what is written: the sleep settings, the PMIC's
 * GPIOs and options.
 * At power-on the regulators are as the PMIC's own sequence leaves them on
 * the Flipper One, before anything runs: on, every one its device tree has
 * on at boot (all but PLDO4, vcca_3v3_s0), at the voltage its tree fixes,
 * or that a real one's Linux reads where its tree sets none (the sbc-bench
 * run of a rev. F0B0C1, RESEARCH.md: vdd2_ddr_s3 and vddq_ddr_s0 750 mV,
 * vdd_ddr_s0 850 mV, vdd_npu_s0 750 mV); the CPU, GPU and logic rails at
 * 750 mV until Linux's cpufreq and devfreq set them. So Linux finds each
 * in its tree's range, as on the device (from the lowest voltage it had to
 * bring the NPU's and the GPU's up into theirs). The PMIC is powered by the
 * RK3576's rail, so it starts again with it (a reset of I2C1 is one of its
 * own). rk806_output_uv() is what a regulator puts out now, for the
 * board's power monitors.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "hw/i2c/i2c.h"
#include "rk3576.h"

#define TYPE_RK806 "rk806"
OBJECT_DECLARE_SIMPLE_TYPE(Rk806State, RK806)

#define R_POWER_EN0     0x00
#define R_POWER_EN5     0x05
#define R_CHIP_NAME     0x5a
#define R_CHIP_VER      0x5b
#define R_INT_STS0      0x77
#define R_INT_STS1      0x79

struct Rk806State {
    I2CSlave parent_obj;

    uint8_t r[256];
    uint8_t ptr;
    bool have_ptr;
};

static uint8_t rk806_byte(Rk806State *s, uint8_t a)
{
    switch (a) {
    case R_POWER_EN0 ... R_POWER_EN5:
        return 0xf0 | (s->r[a] & 0x0f);
    case R_CHIP_NAME:
        return 0x80;
    case R_CHIP_VER:
        return 0x61;
    }
    return s->r[a];
}

static void rk806_write(Rk806State *s, uint8_t a, uint8_t v)
{
    switch (a) {
    case R_POWER_EN0 ... R_POWER_EN5: {
        uint8_t mask = v >> 4;

        s->r[a] = (s->r[a] & ~mask) | (v & mask);
        break;
    }
    case R_CHIP_NAME: case R_CHIP_VER:
        break;
    case R_INT_STS0: case R_INT_STS1:
        s->r[a] &= ~v;
        break;
    default:
        s->r[a] = v;
    }
}

static int rk806_event(I2CSlave *i2c, enum i2c_event event)
{
    Rk806State *s = RK806(i2c);

    if (event == I2C_START_SEND) {
        s->have_ptr = false;
    }
    return 0;
}

static uint8_t rk806_recv(I2CSlave *i2c)
{
    Rk806State *s = RK806(i2c);

    return rk806_byte(s, s->ptr++);
}

static int rk806_send(I2CSlave *i2c, uint8_t data)
{
    Rk806State *s = RK806(i2c);

    if (!s->have_ptr) {
        s->ptr = data;
        s->have_ptr = true;
    } else {
        rk806_write(s, s->ptr++, data);
    }
    return 0;
}

/* each regulator's enable (POWER_EN<en>, bit <bit>) and voltage register,
 * by Linux's RK806_ID_*: DCDC1-10, NLDO1-5, PLDO1-6 */
static const struct {
    uint8_t en, bit, vsel;
    bool ldo;
} rk806_regs[RK806_NREG] = {
    { 0, 0, 0x1a }, { 0, 1, 0x1b }, { 0, 2, 0x1c }, { 0, 3, 0x1d },
    { 1, 0, 0x1e }, { 1, 1, 0x1f }, { 1, 2, 0x20 }, { 1, 3, 0x21 },
    { 2, 0, 0x22 }, { 2, 1, 0x23 },
    { 3, 0, 0x43, true }, { 3, 1, 0x44, true }, { 3, 2, 0x45, true },
    { 3, 3, 0x46, true }, { 5, 2, 0x47, true },
    { 4, 1, 0x4e, true }, { 4, 2, 0x4f, true }, { 4, 3, 0x50, true },
    { 5, 0, 0x51, true }, { 5, 1, 0x52, true }, { 4, 0, 0x53, true },
};

static uint32_t rk806_code_uv(bool ldo, uint8_t code)
{
    if (ldo) {
        return code < 232 ? 500000 + code * 12500 : 3400000;
    }
    return code < 160 ? 500000 + code * 6250 :
           code < 236 ? 1500000 + (code - 160) * 25000 : 3400000;
}

static uint8_t rk806_uv_code(bool ldo, uint32_t uv)
{
    if (ldo) {
        return (uv - 500000) / 12500;
    }
    return uv < 1500000 ? (uv - 500000) / 6250
                        : 160 + (uv - 1500000) / 25000;
}

int rk806_output_uv(I2CSlave *pmic, int id)
{
    Rk806State *s = RK806(pmic);

    if (id < 0 || id >= RK806_NREG ||
        !((s->r[rk806_regs[id].en] >> rk806_regs[id].bit) & 1)) {
        return 0;
    }
    return rk806_code_uv(rk806_regs[id].ldo, s->r[rk806_regs[id].vsel]);
}

/* the Flipper One's at power-on (see the top): each regulator's voltage,
 * and whether it is on */
static const struct {
    uint8_t id;
    uint32_t uv;
    bool on;
} rk806_power_on[RK806_NREG] = {
    { RK806_DCDC(1),   750000, true },      /* vdd_cpu_big_s0 */
    { RK806_DCDC(2),   750000, true },      /* vdd_npu_s0 */
    { RK806_DCDC(3),   750000, true },      /* vdd_cpu_lit_s0 */
    { RK806_DCDC(4),  3300000, true },      /* vcc_3v3_s3 */
    { RK806_DCDC(5),   750000, true },      /* vdd_gpu_s0 */
    { RK806_DCDC(6),   750000, true },      /* vddq_ddr_s0 */
    { RK806_DCDC(7),   750000, true },      /* vdd_logic_s0 */
    { RK806_DCDC(8),  1800000, true },      /* vcc_1v8_s3 */
    { RK806_DCDC(9),   750000, true },      /* vdd2_ddr_s3 */
    { RK806_DCDC(10),  850000, true },      /* vdd_ddr_s0 */
    { RK806_NLDO(1),   750000, true },      /* vdd_0v75_s3 */
    { RK806_NLDO(2),   850000, true },      /* vdda_ddr_pll_s0 */
    { RK806_NLDO(3),   837500, true },      /* vdda0v75_hdmi_s0 */
    { RK806_NLDO(4),   850000, true },      /* vdda_0v85_s0 */
    { RK806_NLDO(5),   750000, true },      /* vdda_0v75_s0 */
    { RK806_PLDO(1),  1800000, true },      /* vcca_1v8_s0 */
    { RK806_PLDO(2),  1800000, true },      /* vcca1v8_pldo2_s0 */
    { RK806_PLDO(3),  1200000, true },      /* vdda_1v2_s0 */
    { RK806_PLDO(4),  3300000, false },     /* vcca_3v3_s0 */
    { RK806_PLDO(5),  3300000, true },      /* vccio_3v3_sd_s0 */
    { RK806_PLDO(6),  1800000, true },      /* vcca1v8_pldo6_s3 */
};

static void rk806_reset(DeviceState *dev)
{
    Rk806State *s = RK806(dev);

    memset(s->r, 0, sizeof(s->r));
    for (int i = 0; i < RK806_NREG; i++) {
        int id = rk806_power_on[i].id;

        s->r[rk806_regs[id].vsel] = rk806_uv_code(rk806_regs[id].ldo,
                                                  rk806_power_on[i].uv);
        if (rk806_power_on[i].on) {
            s->r[rk806_regs[id].en] |= 1 << rk806_regs[id].bit;
        }
    }
    s->ptr = 0;
    s->have_ptr = false;
}

static void rk806_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(oc);

    k->event = rk806_event;
    k->recv = rk806_recv;
    k->send = rk806_send;
    device_class_set_legacy_reset(DEVICE_CLASS(oc), rk806_reset);
}

static const TypeInfo rk806_types[] = {
    {
        .name = TYPE_RK806,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(Rk806State),
        .class_init = rk806_class_init,
    },
};

DEFINE_TYPES(rk806_types)
