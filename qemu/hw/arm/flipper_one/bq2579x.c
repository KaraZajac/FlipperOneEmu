/*
 * TI BQ25792 and BQ25798: the battery's charger, on I2C
 *
 * The Flipper One's main bus has it at 0x6B: a BQ25792 on the F0B0C1 board,
 * a BQ25798 on F0B1C2 (their device trees; "bq25798"), revision 1 (the
 * firmware's driver takes either, by its part number). Registers are a
 * byte map, read and written from the address a transfer starts at; the
 * 16-bit ones (the limits, the ADC) most significant byte first. The
 * settings start as the datasheet has them for two cells and keep what is
 * written; REG_RST puts them back, WD_RST clears itself. The status, flag
 * and ADC registers are read-only, the flags cleared by reading them. The
 * BQ25798 differs where its datasheet (SLUSDV2C) has it: at power-on its
 * VAC_OVP is 7 V (26 V after a REG_RST, the BQ25792's always), its
 * VBUS_BACKUP 80 % of VINDPM, EN_IBUS_OCP set (PWM_FREQ, which PROG
 * straps, 1.5 MHz as assumed); its MPPT and backup mode are kept as
 * written and not modelled.
 *
 * Its input is VBUS (VAC1 tied to it, no ACFET): a source plugged in
 * (bq2579x_input()) is present at once, good 30 ms later, when the chip
 * sets VINDPM from the VBUS it measures (0.7 V below it, 1.4 V from 7 V
 * up) and its D+/D- detection starts, and known 300 ms after that: a
 * dedicated charger (DCP, D+ and D- shorted), or a computer's port (SDP).
 * Unplugged, VINDPM is 3.6 V again. A USB PD contract moves the source's
 * voltage and current with nothing plugged in or out (bq2579x_vbus()): the
 * chip leaves VINDPM as it was. The input current limit is the register's,
 * as the firmware writes it, and the source's (the detection's own setting
 * is not modelled). Above VAC_OVP (26, 22, 12 or 7 V) the converter stops:
 * no power good, VAC1_OVP in FAULT_STATUS_0 and its flag.
 *
 * The power flow (the battery's "flow", battery.c): with no input, the
 * battery feeds the system. With one, the converter feeds the system from
 * it, and charges the battery with what is left, up to what the charge
 * cycle asks for: the precharge current below 71.4 % of VREG, then ICHG
 * (fast charge, CC), until the pack's resistance (0.15 Ω) at VREG holds the
 * current below that (taper, CV), then done, below ITERM or full; again
 * when the voltage falls VRECHG below VREG. The converter's efficiency is
 * assumed, in the shape of the datasheet's curves for two cells: 96.5 % as
 * a buck from 0.5 V above the battery, 0.15 % less a volt above that; 94 %
 * in buck-boost, within 0.5 V of it; 93 % as a boost from 0.5 V below it,
 * 0.8 % less a volt below that. The input comes through the source's
 * cable (its resistance, VBUS falling with the current). Not enough input
 * for the system and the battery: the input current is limited, by IINDPM
 * (and the source's current), or by VINDPM, which VBUS does not go below
 * (VINDPM_STAT), and the battery gets less, or makes up the difference.
 * EN_CHG off: no charge; EN_HIZ: no input.
 *
 * The status registers follow; each change of a status sets its flag, as
 * the datasheet has them (on any change, or on the rising edge), and a flag
 * set that its mask lets through pulses INT low for 256 µs (it goes to the
 * main board's expander, which latches it). The ADC reads the input (VBUS,
 * VAC1, IBUS), the battery's side (VBAT, IBAT + into it, VSYS), TS from the
 * 10 kΩ NTC at the battery's temperature through the board's divider (as
 * the firmware works it out: 5.23 kΩ and 31.6 kΩ), the die 5 °C warmer
 * than the battery (30 °C in a room).
 *
 * TS puts the battery in a temperature range by the JEITA comparators, at
 * the datasheet's thresholds (as parts of REGN) with their hysteresis:
 * cold above VT1 (0 °C with TI's network, which the board's follows), cool
 * above VT2 (TS_COOL's), warm below VT3 (TS_WARM's), hot below VT5 (60 °C).
 * STATUS4 shows the range, and a change of it sets its flag (none of it
 * with TS_IGNORE). Cold and hot stop the charge; cool and warm charge with
 * a part of ICHG (JEITA_ISETC, JEITA_ISETH: none, 20 %, 40 % or all of
 * it), warm to VREG less JEITA_VSET's offset, or not at all.
 *
 * The ship FET's control (SDRV_CTRL, REG 0x11 bits 2:1), at once or 10 s
 * after (SDRV_DLY): a system power reset opens it for 350 ms (the
 * converter stopped too, if there is an input), and everything on VSYS
 * starts again; shutdown and ship mode open it until a source is plugged
 * in (ship mode: or QON pulled low). Either is refused while there is an
 * input: the bits go back to 0. What it does to the board is the board's
 * (bq2579x_on_supply()).
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "hw/i2c/i2c.h"
#include "hw/core/qdev-properties.h"
#include "flipper_one.h"

#define TYPE_BQ2579X "bq2579x"
OBJECT_DECLARE_SIMPLE_TYPE(Bq2579xState, BQ2579X)

enum {
    R_VSYSMIN = 0x00, R_VREG = 0x01, R_ICHG = 0x03, R_VINDPM = 0x05,
    R_IINDPM = 0x06,
    R_PRECHG = 0x08, R_TERMINATION = 0x09, R_RECHG = 0x0a,
    R_CTRL0 = 0x0f, R_CTRL1 = 0x10, R_CTRL2 = 0x11, R_CTRL4 = 0x13,
    R_NTC0 = 0x17, R_NTC1 = 0x18, R_ICO_LIMIT = 0x19,
    R_STATUS0 = 0x1b, R_FAULT0 = 0x20, R_FLAG0 = 0x22, R_FLAG_END = 0x28,
    R_MASK0 = 0x28,
    R_IBUS = 0x31, R_IBAT = 0x33, R_VBUS = 0x35, R_VAC1 = 0x37, R_VAC2 = 0x39,
    R_VBAT = 0x3b, R_VSYS = 0x3d, R_TS = 0x3f, R_TDIE = 0x41,
    R_DPLUS = 0x43, R_DMINUS = 0x45, R_PART = 0x48, R_NUM
};

#define TERM_REG_RST    0x40
#define CTRL0_EN_CHG    0x20
#define CTRL0_EN_HIZ    0x04
#define CTRL1_WD_RST    0x08
#define CTRL2_SDRV      0x06            /* SDRV_CTRL: FO_SUPPLY_..., << 1 */
#define CTRL2_SDRV_DLY  0x01            /* ... at once, not 10 s after */
#define SDRV_DELAY_NS   10000000000LL

/* STATUS0 ... 4 (0x1b ... 0x1f) */
#define S0_VBUS_PRESENT 0x01
#define S0_AC1_PRESENT  0x02
#define S0_PG           0x08
#define S0_VINDPM       0x40
#define S0_IINDPM       0x80
#define S1_BC12_DONE    0x01
#define S1_VBUS_SDP     (1 << 1)
#define S1_VBUS_DCP     (3 << 1)
#define S2_VBAT_PRESENT 0x01
#define S2_DPDM         0x02
#define S3_VSYS         0x10
#define S4_TS_HOT       0x01            /* the battery's temperature range */
#define S4_TS_WARM      0x02
#define S4_TS_COOL      0x04
#define S4_TS_COLD      0x08
#define F0_VAC1_OVP     0x01            /* FAULT_STATUS_0 */

#define NTC1_TS_IGNORE  0x01
/* the JEITA comparators (Bq2579xState.ts_cmp) */
#define TS_T1           0x01            /* above VT1 */
#define TS_T2           0x02            /* above VT2 */
#define TS_T3           0x04            /* below VT3 */
#define TS_T5           0x08            /* below VT5 */

enum { CHG_NONE, CHG_TRICKLE, CHG_PRE, CHG_FAST, CHG_TAPER, CHG_DONE = 7 };
enum { IN_NONE, IN_PRESENT, IN_DETECTING, IN_DONE };

#define PG_NS           30000000                /* present to good */
#define DPDM_NS         300000000               /* D+/D- detection */
#define INT_NS          256000                  /* INT's pulse */

/* the settings as the chip starts, for two cells */
static const uint8_t bq_reset_values[R_NUM] = {
    [0x00] = 0x12,                  /* VSYSMIN 7.0 V */
    [0x01] = 0x03, [0x02] = 0x48,   /* VREG 8.40 V */
    [0x03] = 0x00, [0x04] = 0x64,   /* ICHG 1.00 A */
    [0x05] = 0x24,                  /* VINDPM 3.6 V */
    [0x06] = 0x01, [0x07] = 0x2c,   /* IINDPM 3.00 A */
    [0x08] = 0xc3, [0x09] = 0x05, [0x0a] = 0x63,
    [0x0b] = 0x00, [0x0c] = 0xdc,   /* VOTG 5.0 V */
    [0x0d] = 0x4b, [0x0e] = 0x3d, [0x0f] = 0xa2, [0x10] = 0x85,
    [0x11] = 0x40, [0x14] = 0x16, [0x15] = 0xaa, [0x16] = 0xc0,
    [0x17] = 0x7a, [0x18] = 0x54, [0x2e] = 0x30,
    [R_PART] = 0x09,                /* BQ25792, revision 1 */
};

struct Bq2579xState {
    I2CSlave parent_obj;

    FoBattery *bat;
    bool bq25798;                   /* (property): not a BQ25792 */
    uint8_t r[R_NUM];
    uint8_t ptr;
    bool have_ptr;

    int vbus_mv, src_ma;            /* the source on VBUS: none, 0 */
    int cable_mohm;                 /* ... through its cable */
    bool dcp;                       /* ... a dedicated charger, or a PC's */
    int vbus_now_mv;                /* VBUS at the chip, the cable's drop
                                       taken off */
    int input;                      /* IN_...: how far it is known */
    int chg;                        /* CHG_...: the charge cycle */
    bool iindpm;                    /* the input current is the limit */
    bool vindpm;                    /* ... VINDPM is */
    bool done;                      /* terminated, until a recharge */
    int ibus_ma;
    uint8_t ts_cmp;                 /* TS_T...: the JEITA comparators */
    uint8_t ts_range;               /* S4_TS_...: the battery's range */
    uint8_t seen[6];                /* the status as last flagged */
    QEMUTimer *input_timer, *int_timer;
    qemu_irq int_out;               /* 0: asserted */
    QEMUTimer *sdrv_timer;          /* SDRV_CTRL, after its delay */
    void (*supply)(void *opaque, int what);
    void *supply_opaque;
};

/* the settings as at power-on (@por), or after REG_RST */
static void bq_defaults(Bq2579xState *s, bool por)
{
    memcpy(s->r, bq_reset_values, sizeof(s->r));
    if (s->bq25798) {
        s->r[R_CTRL1] = por ? 0xb5 : 0x85;      /* VBUS_BACKUP 80 %, VAC_OVP
                                                   7 V (26 V), WATCHDOG 40 s */
        s->r[R_CTRL4] = 0x01;                   /* EN_IBUS_OCP */
        s->r[R_PART] = 0x19;                    /* BQ25798, revision 1 */
    }
}

static int bq_reg16(Bq2579xState *s, uint8_t a)
{
    return s->r[a] << 8 | s->r[a + 1];
}

/* TS: the NTC (10 kΩ at 25 °C, β 3380) with 31.6 kΩ across it, below
 * 5.23 kΩ from REGN: its part of REGN */
static double bq_ts(const FoBattery *b)
{
    double t = b->temp_dk / 10.0;
    double ntc = 10000.0 * exp(3380.0 * (1.0 / t - 1.0 / 298.15));
    double below = 1.0 / (1.0 / ntc + 1.0 / 31600.0);

    return below / (below + 5230.0);
}

/* a comparator with hysteresis: on once @v is above @rise, off again once
 * it is below @fall (@was: on until now) */
static bool bq_above(bool was, int v, int rise, int fall)
{
    return was ? v >= fall : v > rise;
}

/*
 * The battery's temperature range (S4_TS_..., 0 for normal), as TS sets
 * the JEITA comparators: their rising and falling thresholds in 0.1 % of
 * REGN (SLUSDV2C, 6.5): VT1 73.3 and 72.0; VT2 as TS_COOL has it (5, 10,
 * 15, 20 °C with TI's network), VT3 as TS_WARM has it (40, 45, 50, 55 °C);
 * VT5 35.5 and 34.2
 */
static uint8_t bq_ts_range(Bq2579xState *s)
{
    static const int16_t vt2[4][2] = { { 711, 698 }, { 684, 671 },
                                       { 655, 642 }, { 624, 611 } };
    static const int16_t vt3[4][2] = { { 497, 484 }, { 461, 448 },
                                       { 425, 412 }, { 390, 377 } };
    static const FoBattery none = { .temp_dk = 2982 };
    int ts = lround(bq_ts(s->bat ? s->bat : &none) * 1000.0);
    const int16_t *t2 = vt2[s->r[R_NTC1] >> 6];
    const int16_t *t3 = vt3[s->r[R_NTC1] >> 4 & 3];
    uint8_t c = s->ts_cmp;

    s->ts_cmp = (bq_above(c & TS_T1, ts, 733, 720) ? TS_T1 : 0) |
                (bq_above(c & TS_T2, ts, t2[0], t2[1]) ? TS_T2 : 0) |
                (bq_above(!(c & TS_T3), ts, t3[0], t3[1]) ? 0 : TS_T3) |
                (bq_above(!(c & TS_T5), ts, 355, 342) ? 0 : TS_T5);
    if (s->r[R_NTC1] & NTC1_TS_IGNORE) {
        return 0;
    }
    c = s->ts_cmp;
    return c & TS_T1 ? S4_TS_COLD : c & TS_T2 ? S4_TS_COOL :
           c & TS_T5 ? S4_TS_HOT : c & TS_T3 ? S4_TS_WARM : 0;
}

/* VBUS above VAC_OVP (26, 22, 12, 7 V) */
static bool bq_ovp(Bq2579xState *s)
{
    static const int ovp_mv[4] = { 26000, 22000, 12000, 7000 };

    return s->input != IN_NONE &&
           s->vbus_mv > ovp_mv[(s->r[R_CTRL1] >> 4) & 3];
}

static bool bq_powered(Bq2579xState *s)
{
    return s->input == IN_DONE && !(s->r[R_CTRL0] & CTRL0_EN_HIZ) &&
           !bq_ovp(s);
}

/* STATUS0 ... 4, FAULT_STATUS_0 */
static void bq_status(Bq2579xState *s, uint8_t st[6])
{
    bool present = s->input != IN_NONE;
    int vbat = s->bat ? fo_battery_mv(s->bat) : 0;

    st[0] = (present ? S0_VBUS_PRESENT | S0_AC1_PRESENT : 0) |
            (s->input >= IN_DETECTING && !bq_ovp(s) ? S0_PG : 0) |
            (s->iindpm ? S0_IINDPM : 0) | (s->vindpm ? S0_VINDPM : 0);
    st[1] = s->chg << 5 |
            (s->input == IN_DONE ? (s->dcp ? S1_VBUS_DCP : S1_VBUS_SDP) |
                                   S1_BC12_DONE : 0);
    st[2] = S2_VBAT_PRESENT | (s->input == IN_DETECTING ? S2_DPDM : 0);
    st[3] = present && vbat < (s->r[R_VSYSMIN] & 0x3f) * 250 + 2500 ?
            S3_VSYS : 0;
    st[4] = s->ts_range;
    st[5] = bq_ovp(s) ? F0_VAC1_OVP : 0;
}

static void bq_int_end(void *opaque)
{
    Bq2579xState *s = opaque;

    qemu_set_irq(s->int_out, 1);
}

/* the statuses' changes to their flags; a flag let through pulses INT */
static void bq_flag(Bq2579xState *s)
{
    uint8_t st[6], ch[6], fl[5];
    bool pulse = false;

    bq_status(s, st);
    for (int i = 0; i < 6; i++) {
        ch[i] = st[i] ^ s->seen[i];
    }
    fl[0] = (ch[0] & 0x0f) | (ch[0] & st[0] & 0xf0);     /* any; rising */
    fl[1] = (ch[1] & S1_BC12_DONE ? 0x01 : 0) |          /* BC1.2_DONE */
            (ch[2] & S2_VBAT_PRESENT ? 0x02 : 0) |       /* VBAT_PRESENT */
            (ch[1] & 0x1e ? 0x10 : 0) |                  /* VBUS_STAT */
            (ch[1] & 0xe0 ? 0x80 : 0);                   /* CHG_STAT */
    fl[2] = (ch[2] & s->seen[2] & S2_DPDM ? 0x40 : 0) |  /* DPDM done */
            (ch[3] & S3_VSYS ? 0x10 : 0);                /* VSYS */
    fl[3] = ch[4] & 0x0f;                                /* TS_... */
    fl[4] = ch[5] & st[5];                               /* faults: rising */
    memcpy(s->seen, st, sizeof(s->seen));
    for (int i = 0; i < 5; i++) {
        s->r[R_FLAG0 + i] |= fl[i];
        pulse |= fl[i] & ~s->r[R_MASK0 + i];
    }
    if (pulse) {
        qemu_set_irq(s->int_out, 0);
        timer_mod(s->int_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + INT_NS);
    }
}

/* the battery's range on the charge (JEITA): ICHG and VREG as it leaves
 * them; true if it stops the charge */
static bool bq_jeita(Bq2579xState *s, int *ichg, int *vreg)
{
    static const int part[4] = { 0, 20, 40, 100 };          /* % of ICHG */
    static const int less[8] = { 0, 800, 600, 400, 300, 200, 100, 0 };
    uint8_t ntc0 = s->r[R_NTC0];
    int p;

    if (s->ts_range & (S4_TS_COLD | S4_TS_HOT)) {
        return true;
    }
    if (s->ts_range & S4_TS_COOL) {
        p = part[ntc0 >> 1 & 3];                    /* JEITA_ISETC */
        *ichg = *ichg * p / 100;
        return !p;
    }
    if (s->ts_range & S4_TS_WARM) {
        p = part[ntc0 >> 3 & 3];                    /* JEITA_ISETH */
        *ichg = *ichg * p / 100;
        *vreg -= less[ntc0 >> 5];                   /* JEITA_VSET */
        return !p || !(ntc0 >> 5);
    }
    return false;
}

/* the converter's efficiency (assumed: above) */
static double bq_efficiency(int vbus_mv, int vbat_mv)
{
    int d = vbus_mv - vbat_mv;

    if (d >= 500) {
        return 0.965 - 0.0015 * (d - 500) / 1000.0;
    }
    if (d > -500) {
        return 0.94;
    }
    return 0.93 - 0.008 * (-d - 500) / 1000.0;
}

/* the battery's current (+ into it), as the charger has things now */
static int bq_flow(void *opaque, FoBattery *b)
{
    Bq2579xState *s = opaque;
    int ocv = fo_battery_ocv_mv(b);
    int vreg = (bq_reg16(s, R_VREG) & 0x7ff) * 10;
    int ibat = -b->load_ma, want = 0, chg = CHG_NONE;
    bool limited = false, by_vindpm = false;

    s->ts_range = bq_ts_range(s);
    s->ibus_ma = 0;
    s->vbus_now_mv = s->vbus_mv;
    if (bq_powered(s)) {
        double vs = s->vbus_mv / 1000.0, r = s->cable_mohm / 1000.0;
        double eff = bq_efficiency(s->vbus_mv, ocv);
        double iin = MIN((bq_reg16(s, R_IINDPM) & 0x1ff) * 10,
                         s->src_ma) / 1000.0;                   /* A */
        double vindpm = s->r[R_VINDPM] / 10.0;                  /* V */
        double ivin = vs <= vindpm ? 0 : r > 0 ? (vs - vindpm) / r : iin;
        double imax = MIN(iin, ivin), i;
        double pmax = (vs - imax * r) * imax * eff * 1000.0;    /* mW */
        double psys = ocv * b->load_ma / 1000.0, need;
        int ichg = (bq_reg16(s, R_ICHG) & 0x1ff) * 10;
        int iterm = (s->r[R_TERMINATION] & 0x1f) * 40;
        bool stop = bq_jeita(s, &ichg, &vreg);
        int cv = (vreg - ocv) * 1000 / 150;     /* what VREG lets in */

        if (s->done && ocv < vreg - ((s->r[R_RECHG] & 0x0f) * 50 + 50)) {
            s->done = false;                    /* recharge */
        }
        if (!(s->r[R_CTRL0] & CTRL0_EN_CHG) || stop) {
            chg = CHG_NONE;
        } else if (s->done) {
            chg = CHG_DONE;
        } else if (ocv < vreg * 714 / 1000) {
            chg = CHG_PRE;
            want = (s->r[R_PRECHG] & 0x3f) * 40;
        } else if (cv >= ichg) {
            chg = CHG_FAST;
            want = ichg;
        } else if (cv >= iterm && b->mah < b->design_mah) {
            chg = CHG_TAPER;
            want = cv;
        } else {
            s->done = true;
            chg = CHG_DONE;
        }
        need = psys + want * ocv / 1000.0;
        if (need <= pmax) {             /* (vs - i r) i eff = need */
            double p = need / 1000.0 / eff;

            i = r > 0 ? (vs - sqrt(MAX(vs * vs - 4 * r * p, 0))) / (2 * r) :
                p / vs;
            ibat = want;
        } else {                        /* short of input: less, or out */
            limited = true;
            by_vindpm = ivin < iin;
            i = imax;
            ibat = MIN(want, (int)lround((pmax - psys) * 1000.0 / ocv));
        }
        s->ibus_ma = lround(i * 1000);
        s->vbus_now_mv = lround((vs - i * r) * 1000);
    }
    s->chg = chg;
    s->iindpm = limited && !by_vindpm;
    s->vindpm = limited && by_vindpm;
    bq_flag(s);
    return ibat;
}

/* the input's next step: good, then known */
static void bq_input_step(void *opaque)
{
    Bq2579xState *s = opaque;

    if (s->input == IN_PRESENT) {
        int vindpm = s->vbus_mv - (s->vbus_mv >= 7000 ? 1400 : 700);

        s->r[R_VINDPM] = MIN(MAX(vindpm, 3600), 22000) / 100;
        s->input = IN_DETECTING;
        timer_mod(s->input_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + DPDM_NS);
    } else if (s->input == IN_DETECTING) {
        s->input = IN_DONE;
    }
    if (s->bat) {
        fo_battery_update(s->bat);              /* it flags the change */
    } else {
        bq_flag(s);
    }
}

void bq2579x_input(I2CSlave *dev, int mv, int ma, int mohm, bool dcp)
{
    Bq2579xState *s = BQ2579X(dev);

    if (s->bat) {
        fo_battery_update(s->bat);              /* the charge up to now */
    }
    s->vbus_mv = s->vbus_now_mv = mv;
    s->src_ma = ma;
    s->cable_mohm = mohm;
    s->dcp = dcp;
    timer_del(s->input_timer);
    if (mv > 0) {
        s->input = IN_PRESENT;
        timer_mod(s->input_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + PG_NS);
    } else {
        s->input = IN_NONE;
        s->r[R_VINDPM] = bq_reset_values[R_VINDPM];
    }
    s->done = false;
    if (s->bat) {
        fo_battery_update(s->bat);
    } else {
        bq_flag(s);
    }
}

void bq2579x_vbus(I2CSlave *dev, int mv, int ma)
{
    Bq2579xState *s = BQ2579X(dev);

    if (s->bat) {
        fo_battery_update(s->bat);              /* the charge up to now */
    }
    s->vbus_mv = s->vbus_now_mv = mv;
    s->src_ma = ma;
    if (s->bat) {
        fo_battery_update(s->bat);
    } else {
        bq_flag(s);
    }
}

/* a 16-bit ADC register (at its even address) */
static uint16_t bq_adc(Bq2579xState *s, uint8_t reg)
{
    static const FoBattery none = { .temp_dk = 2982 };
    const FoBattery *b = s->bat ? s->bat : &none;
    bool present = s->input != IN_NONE;
    int vbat = fo_battery_mv(b);
    int vsysmin = (s->r[R_VSYSMIN] & 0x3f) * 250 + 2500;

    switch (reg) {
    case R_IBUS: return s->ibus_ma;
    case R_IBAT: return b->ibat_ma;
    case R_VBUS: case R_VAC1: return present ? s->vbus_now_mv : 0;
    case R_VBAT: return vbat;
    case R_VSYS: return bq_powered(s) ? MAX(vbat, vsysmin) : vbat;
    case R_TS: return lround(bq_ts(b) * 1024.0);    /* in 1/1024 */
    case R_TDIE:                                /* 0.5 °C a step */
        return (b->temp_dk - 2732 + 50) / 5;
    default: return 0;                          /* VAC2, D+, D- */
    }
}

static uint8_t bq_byte(Bq2579xState *s, uint8_t a)
{
    uint8_t st[6];

    if (a >= R_IBUS && a < R_IBUS + 22) {
        uint16_t v = bq_adc(s, a - ((a - R_IBUS) & 1));

        return (a - R_IBUS) & 1 ? v & 0xff : v >> 8;
    }
    switch (a) {
    case R_ICO_LIMIT:                   /* ICO: the input current limit */
        return s->r[R_IINDPM];
    case R_ICO_LIMIT + 1:
        return s->r[R_IINDPM + 1];
    case R_STATUS0 ... R_STATUS0 + 4:
        bq_status(s, st);
        return st[a - R_STATUS0];
    case R_FAULT0:
        bq_status(s, st);
        return st[5];
    }
    return a < R_NUM ? s->r[a] : 0;
}

static void bq_write(Bq2579xState *s, uint8_t a, uint8_t v)
{
    if (a >= R_ICO_LIMIT && a < R_FLAG_END) {
        return;                                 /* status, flags */
    }
    if ((a >= R_IBUS && a < R_IBUS + 22) || a >= R_PART) {
        return;                                 /* ADC, part */
    }
    if (a == R_TERMINATION && (v & TERM_REG_RST)) {
        bq_defaults(s, false);
        timer_del(s->sdrv_timer);               /* SDRV_CTRL: 0 again */
        return;
    }
    if (a == R_CTRL1) {
        v &= ~CTRL1_WD_RST;
    }
    if (a == R_CTRL2) {
        int sdrv = (v & CTRL2_SDRV) >> 1;

        if (sdrv != FO_SUPPLY_RESET && s->input != IN_NONE) {
            v &= ~CTRL2_SDRV;                   /* not with an input */
        }
        if (v & CTRL2_SDRV) {
            timer_mod(s->sdrv_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (v & CTRL2_SDRV_DLY ? 0 : SDRV_DELAY_NS));
        } else {
            timer_del(s->sdrv_timer);
        }
    }
    s->r[a] = v;
}

/* SDRV_CTRL's time: the ship FET acts, and its bits are 0 again (a reset
 * is over by then; the other two have the board's supply gone) */
static void bq_sdrv(void *opaque)
{
    Bq2579xState *s = opaque;
    int sdrv = (s->r[R_CTRL2] & CTRL2_SDRV) >> 1;

    s->r[R_CTRL2] &= ~CTRL2_SDRV;
    if (sdrv != FO_SUPPLY_RESET && s->input != IN_NONE) {
        return;                                 /* an input came since */
    }
    if (s->supply) {
        s->supply(s->supply_opaque, sdrv);
    }
}

void bq2579x_on_supply(I2CSlave *dev, void (*fn)(void *opaque, int what),
                       void *opaque)
{
    Bq2579xState *s = BQ2579X(dev);

    s->supply = fn;
    s->supply_opaque = opaque;
}

static uint8_t bq_recv(I2CSlave *i2c)
{
    Bq2579xState *s = BQ2579X(i2c);
    uint8_t a = s->ptr++;
    uint8_t v = bq_byte(s, a);

    if (a >= R_FLAG0 && a < R_FLAG_END) {
        s->r[a] = 0;                            /* read: cleared */
    }
    return v;
}

static int bq_send(I2CSlave *i2c, uint8_t data)
{
    Bq2579xState *s = BQ2579X(i2c);

    if (!s->have_ptr) {
        s->ptr = data;
        s->have_ptr = true;
    } else {
        bq_write(s, s->ptr++, data);
    }
    return 0;
}

static int bq_event(I2CSlave *i2c, enum i2c_event event)
{
    Bq2579xState *s = BQ2579X(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->have_ptr = false;
        break;
    case I2C_START_RECV:
    case I2C_FINISH:                    /* as it is now; after a write, the
                                           settings it changed taken */
        if (s->bat) {
            fo_battery_update(s->bat);
        }
        break;
    default:
        break;
    }
    return 0;
}

void bq2579x_attach(I2CSlave *dev, FoBattery *bat)
{
    Bq2579xState *s = BQ2579X(dev);

    s->bat = bat;
    bat->flow = bq_flow;
    bat->flow_opaque = s;
}

static void bq_reset(DeviceState *dev)
{
    Bq2579xState *s = BQ2579X(dev);

    bq_defaults(s, true);
    s->ptr = 0;
    s->have_ptr = false;
    s->chg = CHG_NONE;
    s->iindpm = s->vindpm = s->done = false;
    s->ibus_ma = 0;
    s->ts_cmp = s->ts_range = 0;
    bq_status(s, s->seen);
    timer_del(s->int_timer);
    timer_del(s->sdrv_timer);
    qemu_set_irq(s->int_out, 1);
}

static void bq_init(Object *obj)
{
    Bq2579xState *s = BQ2579X(obj);

    qdev_init_gpio_out(DEVICE(obj), &s->int_out, 1);
    s->input_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bq_input_step, s);
    s->int_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bq_int_end, s);
    s->sdrv_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, bq_sdrv, s);
}

static const Property bq_properties[] = {
    DEFINE_PROP_BOOL("bq25798", Bq2579xState, bq25798, false),
};

static void bq_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    k->event = bq_event;
    k->recv = bq_recv;
    k->send = bq_send;
    device_class_set_legacy_reset(dc, bq_reset);
    device_class_set_props(dc, bq_properties);
}

static const TypeInfo bq_info = {
    .name = TYPE_BQ2579X,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(Bq2579xState),
    .instance_init = bq_init,
    .class_init = bq_class_init,
};

static void bq_register(void)
{
    type_register_static(&bq_info);
}

type_init(bq_register)
