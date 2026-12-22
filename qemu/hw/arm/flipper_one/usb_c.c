/*
 * The USB-C ports' chips, on I2C
 *
 * The Flipper One's main bus has its USB-C port's power delivery PHY, an
 * onsemi FUSB302B, at 0x22, and USB-C2's port controller and mux, a TI
 * HD3SS3220, at 0x47 (USB-C2, the upper port: a host's, its SuperSpeed
 * lanes through the mux to the hub's port 3; the device trees'
 * typec_up_con). Both keep what is written to their settings, the FUSB302
 * as its datasheet starts them (SW_RES puts them back; its interrupts clear
 * when read; the FIFO address does not advance), the HD3SS3220 likewise
 * (I2C_SOFT_RESET; INTERRUPT_STATUS is cleared by writing 1).
 *
 * The FUSB302's partner is nothing, or a source on CC1 (fusb302_attach()):
 * a charger, its Rp offering 0.9, 1.5 or 3 A. VBUS is apart
 * (fusb302_vbus()), as a source takes it away in a hard reset and keeps its
 * Rp. STATUS0 has VBUSOK (VBUS above 4 V), the Rp's level on the CC it
 * measures (BC_LVL, CC1's) and COMP: with MEAS_VBUS, VBUS against MDAC's
 * (n + 1) x 420 mV; else the CC measured against (n + 1) x 42 mV (the Rp's
 * current into the chip's Rd). Its toggling, if it ran as a DRP or a sink,
 * ends as a sink on CC1 (TOGSS, I_TOGDONE); I_VBUSOK, I_BC_LVL and
 * I_COMP_CHNG come at each change. Its INT_N is low while an interrupt is
 * set that MASK, MASKA, MASKB and CONTROL0's INT_MASK let through.
 *
 * Power Delivery: writes to FIFOS fill the 48-byte TX FIFO with tokens and
 * bytes as the datasheet has them (SOP's K-codes, PACKSYM and the bytes it
 * counts, JAMCRC, EOP, TXOFF), but for TXON in a token's place, which starts
 * the transmitter (as CONTROL0's TX_START does): the packet up to TXOFF goes
 * out on CC1 if TXCC1_EN drives it, at 300 kbit/s after its preamble. A
 * partner that hears it (fusb302_partner(): the charger, usb_pd.c) answers
 * with a GoodCRC, which lands in the RX FIFO, and I_TXSENT; without one,
 * AUTO_RETRY sends it again N_RETRIES times, tReceive (1.1 ms) apart, then
 * I_RETRYFAIL. A GoodCRC it is given to send goes once, as the chip wants
 * none back (it takes a control message whose type is 1 in its low four
 * bits for a GoodCRC). CONTROL3's SEND_HARD_RESET sends Hard Reset
 * signaling: I_HARDSENT.
 *
 * What the partner sends lands in the 80-byte RX FIFO while the receiver is
 * powered (POWER's PWR1) and listens on CC1 (TXCC1_EN, as assumed): a token
 * (0xe0 for SOP), the header and data objects, and the CRC as received;
 * reading FIFOS takes the bytes in turn, and 0 once it is empty. A packet
 * that does not fit is lost, and not acknowledged. With AUTO_GCRC the chip
 * acknowledges a packet, but one it takes for a GoodCRC: I_GCRCSENT. Each
 * packet raises I_CRC_CHK; Hard Reset signaling from the partner, I_HARDRST.
 * TX_FLUSH and RX_FLUSH empty their FIFO, PD_RESET both and stops the
 * transmitter. CC is never busy where the driver can see it (ACTIVITY stays
 * 0): what the partner sends lands at once, between the chip's own
 * transmissions.
 *
 * The HD3SS3220's partner is what is plugged into USB-C2 (hd3ss3220_sink()):
 * a device, a sink (its Rd on CC1). It attaches as a DFP to it unless it is
 * set to be a sink only, raising INTERRUPT_STATUS at each change, its INT_N
 * low while that is set and its ID low while attached as a DFP (which the
 * board's switch takes for VBUS). It works while VDD5 is up
 * (hd3ss3220_power(): the board's VCC5V0_DEVICE_S0): without it the chip
 * does not answer on the bus and starts again as from reset. Its
 * identification registers are assumed: its name in ASCII from the top
 * address down.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "hw/i2c/i2c.h"
#include "flipper_one.h"

/* ---------------------------------------------------------- FUSB302B */

#define TYPE_FUSB302 "fusb302"
OBJECT_DECLARE_SIMPLE_TYPE(Fusb302State, FUSB302)

enum {
    F_DEVICE_ID = 0x01, F_SWITCHES0 = 0x02, F_SWITCHES1 = 0x03,
    F_MEASURE = 0x04, F_CONTROL0 = 0x06, F_CONTROL1 = 0x07,
    F_CONTROL2 = 0x08, F_CONTROL3 = 0x09, F_MASK = 0x0a, F_POWER = 0x0b,
    F_RESET = 0x0c, F_MASKA = 0x0e, F_MASKB = 0x0f, F_SETTINGS_END = 0x11,
    F_STATUS0A = 0x3c, F_STATUS1A, F_INTERRUPTA, F_INTERRUPTB,
    F_STATUS0, F_STATUS1, F_INTERRUPT, F_FIFOS, F_NUM
};

#define F_CC1_PD_EN     0x01            /* SWITCHES0 */
#define F_MEAS_CC1      0x04
#define F_TXCC1_EN      0x01            /* SWITCHES1 */
#define F_AUTO_GCRC     0x04
#define F_MEAS_VBUS     0x40            /* MEASURE; MDAC below it */
#define F_TX_START      0x01            /* CONTROL0 */
#define F_INT_MASK      0x20            /* ... every interrupt off */
#define F_TX_FLUSH      0x40
#define F_RX_FLUSH      0x04            /* CONTROL1 */
#define F_TOGGLE        0x01            /* CONTROL2; MODE (2:1): 1 DRP, 2 a
                                           sink, 3 a source */
#define F_AUTO_RETRY    0x01            /* CONTROL3 */
#define F_SEND_HARD_RESET 0x40
#define F_PWR_RX        0x02            /* POWER: the receiver */
#define F_SW_RES        0x01            /* RESET */
#define F_PD_RESET      0x02
#define F_VBUSOK        0x80            /* STATUS0, and its interrupts */
#define F_COMP          0x20
#define F_CRC_CHK       0x10
#define F_I_BC_LVL      0x01
#define F_RX_EMPTY      0x20            /* STATUS1 */
#define F_RX_FULL       0x10
#define F_TX_EMPTY      0x08
#define F_TX_FULL       0x04
#define F_HARDRST       0x01            /* STATUS0A and INTERRUPTA */
#define F_TXSENT        0x04            /* INTERRUPTA */
#define F_HARDSENT      0x08
#define F_RETRYFAIL     0x10
#define F_I_TOGDONE     0x40
#define F_GCRCSENT      0x01            /* INTERRUPTB */
#define F_TOGSS_SNK1    (5 << 3)        /* STATUS1A: toggling found a source
                                           on CC1, as a sink */

/* the TX FIFO's tokens */
enum {
    TK_SYNC1 = 0x12, TK_SYNC2 = 0x13, TK_SYNC3 = 0x1b, TK_RST1 = 0x15,
    TK_RST2 = 0x16, TK_EOP = 0x14, TK_TXOFF = 0xfe, TK_TXON = 0xa1,
    TK_JAMCRC = 0xff, TK_PACKSYM = 0x80,        /* | the bytes that follow */
};

#define F_TX_FIFO       48
#define F_RX_FIFO       80
#define F_PKT_MAX       31              /* PACKSYM's most: header, data */
#define F_VBUSOK_MV     4000
#define BIT_NS          3333            /* BMC, 300 kbit/s */
#define T_RECEIVE_NS    1100000         /* tReceive: a GoodCRC's wait */
#define T_TRANSMIT_NS   195000          /* tTransmit: ... and its start */
#define T_HARD_RESET_NS ((64 + 20) * BIT_NS)    /* preamble, the ordered set */

static const uint8_t fusb_reset_values[F_SETTINGS_END] = {
    [0x01] = 0x91, [0x02] = 0x03, [0x03] = 0x20, [0x04] = 0x31, [0x05] = 0x60,
    [0x06] = 0x24, [0x08] = 0x02, [0x09] = 0x06, [0x0b] = 0x01, [0x0d] = 0x0f,
};

struct Fusb302State {
    I2CSlave parent_obj;
    uint8_t r[F_SETTINGS_END];
    uint8_t ptr;
    bool have_ptr;
    int rp_ma;                      /* the partner's Rp: none, 0 */
    int vbus_mv;                    /* VBUS at the connector */
    bool toggled;                   /* toggling ended on it */
    uint8_t status0;                /* VBUSOK, COMP, BC_LVL as last seen */
    uint8_t interrupt, interrupta, interruptb;  /* set until read */
    uint8_t status0a;               /* RETRYFAIL, HARDRST */
    bool crc_chk;                   /* the last packet's CRC was good */
    qemu_irq int_n;                 /* 0: asserted */

    uint8_t tx[F_TX_FIFO];          /* the TX FIFO */
    int tx_len;
    int tx_data;                    /* PACKSYM's bytes still to come */
    uint8_t rx[F_RX_FIFO];          /* the RX FIFO, from rx_head */
    int rx_head, rx_len;
    /* the transmitter: a packet on CC, then the GoodCRC coming back */
    bool tx_busy, tx_acking, tx_hard;
    uint8_t pkt[F_PKT_MAX];
    int pkt_len, pkt_sop, tries;
    uint16_t ack;                   /* ... the GoodCRC's header */
    QEMUTimer *tx_timer;
    FoPdCharger *partner;           /* who hears it on CC1 */
};

/* USB PD's CRC (CRC-32, as Ethernet's) of a packet's header and data */
static uint32_t fusb_crc32(const uint8_t *p, int len)
{
    uint32_t crc = 0xffffffff;

    for (int i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
    }
    return ~crc;
}

/* a packet's time on CC: preamble, SOP, its bytes and CRC (4b5b: 10 bits
 * to a byte), EOP */
static int64_t fusb_packet_ns(int len)
{
    return (64 + 20 + 10 * (len + 4) + 5) * (int64_t)BIT_NS;
}

static bool fusb_mode_sink(Fusb302State *s)
{
    int mode = (s->r[F_CONTROL2] >> 1) & 3;

    return mode == 1 || mode == 2;      /* a DRP, or a sink */
}

/* the measure block's comparator: VBUS, or the CC measured, above MDAC */
static bool fusb_comp(Fusb302State *s)
{
    int mdac = (s->r[F_MEASURE] & 0x3f) + 1;
    int cc_mv = 0;

    if (s->r[F_MEASURE] & F_MEAS_VBUS) {
        return s->vbus_mv > mdac * 420;
    }
    if ((s->r[F_SWITCHES0] & F_MEAS_CC1) && s->rp_ma) {
        /* the Rp's 80, 180 or 330 µA into Rd (5.1 kΩ), or up to its rail */
        cc_mv = !(s->r[F_SWITCHES0] & F_CC1_PD_EN) ? 3300 :
                s->rp_ma >= 3000 ? 1680 : s->rp_ma >= 1500 ? 920 : 410;
    }
    return cc_mv > mdac * 42;
}

/* STATUS0: VBUS, COMP, the last packet's CRC, the Rp's level on the CC
 * measured (CC1's) */
static uint8_t fusb_status0(Fusb302State *s)
{
    int bc_lvl = !s->rp_ma ? 0 : s->rp_ma >= 3000 ? 3 :
                 s->rp_ma >= 1500 ? 2 : 1;

    if (!(s->r[F_SWITCHES0] & F_MEAS_CC1)) {
        bc_lvl = 0;                 /* CC2: open */
    }
    return (s->vbus_mv > F_VBUSOK_MV ? F_VBUSOK : 0) |
           (fusb_comp(s) ? F_COMP : 0) | (s->crc_chk ? F_CRC_CHK : 0) |
           bc_lvl;
}

static void fusb_int(Fusb302State *s)
{
    bool on = !(s->r[F_CONTROL0] & F_INT_MASK) &&
              ((s->interrupt & ~s->r[F_MASK]) ||
               (s->interrupta & ~s->r[F_MASKA]) ||
               (s->interruptb & ~s->r[F_MASKB] & F_GCRCSENT));

    qemu_set_irq(s->int_n, !on);
}

/* the partner changed, or what is measured: the interrupts of it */
static void fusb_look(Fusb302State *s)
{
    uint8_t st = fusb_status0(s), ch = st ^ s->status0;

    s->interrupt |= (ch & (F_VBUSOK | F_COMP)) | (ch & 3 ? F_I_BC_LVL : 0);
    s->status0 = st;
    if (s->rp_ma && !s->toggled && (s->r[F_CONTROL2] & F_TOGGLE) &&
        fusb_mode_sink(s)) {
        s->toggled = true;
        s->interrupta |= F_I_TOGDONE;
    }
    fusb_int(s);
}

void fusb302_attach(I2CSlave *dev, int rp_ma)
{
    Fusb302State *s = FUSB302(dev);

    if (!rp_ma || !s->rp_ma) {
        s->toggled = false;         /* attached anew, or gone */
    }
    s->rp_ma = rp_ma;               /* (else its Rp's level alone) */
    fusb_look(s);
}

void fusb302_vbus(I2CSlave *dev, int mv)
{
    Fusb302State *s = FUSB302(dev);

    s->vbus_mv = mv;
    fusb_look(s);
}

void fusb302_partner(I2CSlave *dev, FoPdCharger *pd)
{
    FUSB302(dev)->partner = pd;
}

/* the receiver hears CC1 */
static bool fusb_hears(Fusb302State *s)
{
    return s->rp_ma && (s->r[F_POWER] & F_PWR_RX) &&
           (s->r[F_SWITCHES1] & F_TXCC1_EN);
}

/* ... and the partner hears the transmitter */
static bool fusb_heard(Fusb302State *s)
{
    return s->partner && s->rp_ma && (s->r[F_SWITCHES1] & F_TXCC1_EN);
}

static void fusb_rx_push(Fusb302State *s, uint8_t v)
{
    s->rx[(s->rx_head + s->rx_len++) % F_RX_FIFO] = v;
}

/* a packet into the RX FIFO: its token, header and data, its CRC; false if
 * it does not fit */
static bool fusb_rx_packet(Fusb302State *s, const uint8_t *msg, int len)
{
    uint32_t crc = fusb_crc32(msg, len);

    if (F_RX_FIFO - s->rx_len < 1 + len + 4) {
        return false;
    }
    fusb_rx_push(s, 0xe0);                      /* SOP */
    for (int i = 0; i < len; i++) {
        fusb_rx_push(s, msg[i]);
    }
    for (int i = 0; i < 4; i++) {
        fusb_rx_push(s, crc >> (8 * i));
    }
    s->crc_chk = true;
    s->interrupt |= F_CRC_CHK;
    return true;
}

static uint8_t fusb_rx_pop(Fusb302State *s)
{
    uint8_t v;

    if (!s->rx_len) {
        return 0;
    }
    v = s->rx[s->rx_head];
    s->rx_head = (s->rx_head + 1) % F_RX_FIFO;
    s->rx_len--;
    return v;
}

/* a GoodCRC, as the chip takes one: a control message, its type 1 in its
 * low four bits */
static bool fusb_goodcrc_like(const uint8_t *msg)
{
    return !(msg[1] & 0x70) && (msg[0] & 0x0f) == 1;
}

/* the partner's packet lands: whether the chip acknowledged it */
bool fusb302_cc_message(I2CSlave *dev, const uint8_t *msg, int len)
{
    Fusb302State *s = FUSB302(dev);
    bool acked;

    if (len < 2 || !fusb_hears(s) || !fusb_rx_packet(s, msg, len)) {
        fusb_int(s);
        return false;
    }
    acked = (s->r[F_SWITCHES1] & F_AUTO_GCRC) && !fusb_goodcrc_like(msg);
    if (acked) {
        s->interruptb |= F_GCRCSENT;
    }
    fusb_int(s);
    return acked;
}

void fusb302_cc_hard_reset(I2CSlave *dev)
{
    Fusb302State *s = FUSB302(dev);

    if (fusb_hears(s)) {
        s->status0a |= F_HARDRST;
        s->interrupta |= F_HARDRST;
        fusb_int(s);
    }
}

bool fusb302_cc_busy(I2CSlave *dev)
{
    return FUSB302(dev)->tx_busy;
}

bool fusb302_unread(I2CSlave *dev)
{
    return FUSB302(dev)->rx_len > 0;
}

static void fusb_tx_stop(Fusb302State *s)
{
    timer_del(s->tx_timer);
    s->tx_busy = s->tx_acking = s->tx_hard = false;
}

/* the transmitter starts on what the TX FIFO holds, up to TXOFF */
static void fusb_txon(Fusb302State *s)
{
    static const uint8_t sops[3][4] = {
        { TK_SYNC1, TK_SYNC1, TK_SYNC1, TK_SYNC2 },     /* SOP */
        { TK_SYNC1, TK_SYNC1, TK_SYNC3, TK_SYNC3 },     /* SOP' */
        { TK_SYNC1, TK_SYNC3, TK_SYNC1, TK_SYNC3 },     /* SOP'' */
    };
    static const uint8_t hard[4] = { TK_RST1, TK_RST1, TK_RST1, TK_RST2 };
    uint8_t kc[4];
    int nk = 0, i = 0, len = 0;

    if (s->tx_busy) {
        return;                     /* (it goes on with what it sends) */
    }
    while (i < s->tx_len) {
        uint8_t t = s->tx[i++];

        if ((t & 0xe0) == TK_PACKSYM) {
            for (int n = t & 0x1f; n > 0 && i < s->tx_len; n--, i++) {
                if (len < F_PKT_MAX) {
                    s->pkt[len++] = s->tx[i];
                }
            }
        } else if (t == TK_TXOFF) {
            break;
        } else if (t != TK_EOP && t != TK_JAMCRC && nk < 4) {
            kc[nk++] = t;           /* K-codes */
        }
    }
    memmove(s->tx, s->tx + i, s->tx_len - i);   /* what is left waits */
    s->tx_len -= i;
    s->status0a &= ~F_RETRYFAIL;
    if (nk < 4) {
        return;                     /* nothing that goes out */
    }
    s->pkt_sop = -1;
    for (int k = 0; k < 3; k++) {
        if (!memcmp(kc, sops[k], 4)) {
            s->pkt_sop = k;
        }
    }
    s->tx_hard = !memcmp(kc, hard, 4);
    s->pkt_len = len;
    s->tries = 0;
    s->tx_busy = true;
    s->tx_acking = false;
    timer_mod(s->tx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (s->tx_hard ? T_HARD_RESET_NS : fusb_packet_ns(len)));
}

/* the transmitter's packet, or the GoodCRC to it, is over */
static void fusb_tx_done(void *opaque)
{
    Fusb302State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int ack;

    if (s->tx_acking) {                         /* the GoodCRC is in */
        uint8_t h[2] = { s->ack, s->ack >> 8 };

        fusb_tx_stop(s);
        fusb_rx_packet(s, h, 2);
        s->interrupta |= F_TXSENT;
        fusb_int(s);
        return;
    }
    if (s->tx_hard) {
        fusb_tx_stop(s);
        s->interrupta |= F_HARDSENT;
        fusb_int(s);
        if (fusb_heard(s)) {
            fo_pd_charger_hard_reset(s->partner);
        }
        return;
    }
    if (s->pkt_len < 2 || s->pkt_sop < 0) {
        fusb_tx_stop(s);                        /* nothing anyone takes */
        return;
    }
    if (fusb_goodcrc_like(s->pkt)) {            /* once, wanting none back */
        fusb_tx_stop(s);
        if (fusb_heard(s)) {
            fo_pd_charger_rx(s->partner, s->pkt_sop, s->pkt, s->pkt_len);
        }
        return;
    }
    ack = fusb_heard(s) ? fo_pd_charger_rx(s->partner, s->pkt_sop, s->pkt,
                                           s->pkt_len) : -1;
    if (ack >= 0) {
        s->ack = ack;
        s->tx_acking = true;
        timer_mod(s->tx_timer, now + T_TRANSMIT_NS + fusb_packet_ns(2));
    } else if ((s->r[F_CONTROL3] & F_AUTO_RETRY) &&
               s->tries < ((s->r[F_CONTROL3] >> 1) & 3)) {
        s->tries++;
        timer_mod(s->tx_timer, now + T_RECEIVE_NS +
                  fusb_packet_ns(s->pkt_len));
    } else {
        fusb_tx_stop(s);
        s->status0a |= F_RETRYFAIL;
        s->interrupta |= F_RETRYFAIL;
        fusb_int(s);
    }
}

/* SW_RES's, and the chip's at power-on */
static void fusb_reset_all(Fusb302State *s)
{
    memcpy(s->r, fusb_reset_values, sizeof(s->r));
    s->toggled = false;
    s->interrupt = s->interrupta = s->interruptb = 0;
    s->status0a = 0;
    s->crc_chk = false;
    s->tx_len = s->tx_data = 0;
    s->rx_head = s->rx_len = 0;
    fusb_tx_stop(s);
}

static uint8_t fusb_read(Fusb302State *s, uint8_t a)
{
    uint8_t v;

    if (a < F_SETTINGS_END) {
        return a == F_RESET ? 0 : s->r[a];
    }
    switch (a) {
    case F_STATUS0A:
        return s->status0a;
    case F_STATUS1A:
        return s->toggled ? F_TOGSS_SNK1 : 0;
    case F_INTERRUPTA:
        v = s->interrupta;
        s->interrupta = 0;
        fusb_int(s);
        return v;
    case F_INTERRUPTB:
        v = s->interruptb;
        s->interruptb = 0;
        fusb_int(s);
        return v;
    case F_STATUS0:
        return fusb_status0(s);
    case F_STATUS1:
        return (!s->rx_len ? F_RX_EMPTY : 0) |
               (s->rx_len == F_RX_FIFO ? F_RX_FULL : 0) |
               (!s->tx_len ? F_TX_EMPTY : 0) |
               (s->tx_len == F_TX_FIFO ? F_TX_FULL : 0);
    case F_INTERRUPT:
        v = s->interrupt;
        s->interrupt = 0;
        fusb_int(s);
        return v;
    case F_FIFOS:
        return fusb_rx_pop(s);
    }
    return 0;
}

/* a byte for the TX FIFO: queued, or TXON in a token's place */
static void fusb_fifo_write(Fusb302State *s, uint8_t v)
{
    if (!s->tx_data && v == TK_TXON) {
        fusb_txon(s);
        return;
    }
    if (s->tx_data) {
        s->tx_data--;
    } else if ((v & 0xe0) == TK_PACKSYM) {
        s->tx_data = v & 0x1f;
    }
    if (s->tx_len < F_TX_FIFO) {
        s->tx[s->tx_len++] = v;
    }
}

static void fusb_write(Fusb302State *s, uint8_t a, uint8_t v)
{
    if (a == F_FIFOS) {
        fusb_fifo_write(s, v);
        return;
    }
    if (a == F_RESET) {
        if (v & F_SW_RES) {
            fusb_reset_all(s);
        } else if (v & F_PD_RESET) {            /* the PD logic: both FIFOs
                                                   empty, no transmission */
            s->tx_len = s->tx_data = 0;
            s->rx_head = s->rx_len = 0;
            s->status0a = 0;
            fusb_tx_stop(s);
        }
    } else if (a > F_DEVICE_ID && a < F_SETTINGS_END) {
        if (a == F_CONTROL2 && !(v & F_TOGGLE)) {
            s->toggled = false;     /* toggling stopped: it starts again */
        }
        if (a == F_CONTROL0) {
            if (v & F_TX_FLUSH) {
                s->tx_len = s->tx_data = 0;
            }
            v &= ~F_TX_FLUSH;
        }
        if (a == F_CONTROL1) {
            if (v & F_RX_FLUSH) {
                s->rx_head = s->rx_len = 0;
            }
            v &= ~F_RX_FLUSH;
        }
        s->r[a] = v & (a == F_CONTROL0 ? ~F_TX_START : 0xff) &
                  (a == F_CONTROL3 ? ~F_SEND_HARD_RESET : 0xff);
        if (a == F_CONTROL0 && (v & F_TX_START)) {
            fusb_txon(s);
        }
        if (a == F_CONTROL3 && (v & F_SEND_HARD_RESET)) {
            fusb_tx_stop(s);                    /* (it cuts a packet off) */
            s->tx_hard = s->tx_busy = true;
            timer_mod(s->tx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      T_HARD_RESET_NS);
        }
    } else {
        return;
    }
    fusb_look(s);                   /* what it measures, how it toggles */
}

static uint8_t fusb_recv(I2CSlave *i2c)
{
    Fusb302State *s = FUSB302(i2c);
    uint8_t v = fusb_read(s, s->ptr);

    if (s->ptr != F_FIFOS) {
        s->ptr++;
    }
    return v;
}

static int fusb_send(I2CSlave *i2c, uint8_t data)
{
    Fusb302State *s = FUSB302(i2c);

    if (!s->have_ptr) {
        s->ptr = data;
        s->have_ptr = true;
        return 0;
    }
    fusb_write(s, s->ptr, data);
    if (s->ptr != F_FIFOS) {
        s->ptr++;
    }
    return 0;
}

static int fusb_event(I2CSlave *i2c, enum i2c_event event)
{
    if (event == I2C_START_SEND) {
        FUSB302(i2c)->have_ptr = false;
    }
    return 0;
}

static void fusb_reset(DeviceState *dev)
{
    Fusb302State *s = FUSB302(dev);

    fusb_reset_all(s);
    s->ptr = 0;
    s->have_ptr = false;
    s->status0 = fusb_status0(s);
    fusb_int(s);
}

static void fusb_init(Object *obj)
{
    Fusb302State *s = FUSB302(obj);

    qdev_init_gpio_out(DEVICE(obj), &s->int_n, 1);
    s->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fusb_tx_done, s);
}

static void fusb_class_init(ObjectClass *klass, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    k->event = fusb_event;
    k->recv = fusb_recv;
    k->send = fusb_send;
    device_class_set_legacy_reset(DEVICE_CLASS(klass), fusb_reset);
}

/* -------------------------------------------------------- HD3SS3220 */

#define TYPE_HD3SS3220 "hd3ss3220"
OBJECT_DECLARE_SIMPLE_TYPE(Hd3ss3220State, HD3SS3220)

enum { H_STATUS = 0x08, H_CONTROL = 0x09, H_GENERAL = 0x0a,
       H_REVISION = 0xa0 };

#define H_INTERRUPT_STATUS  0x10
#define H_SOFT_RESET        0x08
#define H_ATTACHED          0xc0        /* CONTROL: ATTACHED_STATE */
#define H_ATTACHED_DFP      (1 << 6)    /* ... as a DFP: a sink there */
#define H_MODE              0x30        /* GENERAL: MODE_SELECT */
#define H_MODE_UFP          (1 << 4)    /* ... a sink only */

static const uint8_t hd_id[8] = "0223BSU";      /* "USB3220", reversed */

struct Hd3ss3220State {
    I2CSlave parent_obj;
    uint8_t status, control, general;
    uint8_t ptr;
    bool have_ptr;
    bool sink;                      /* a sink at the cable's end (its Rd) */
    bool powered;                   /* VDD5 up */
    qemu_irq int_out;               /* INT_N: 0 asserted */
    qemu_irq id_out;                /* ID: 0 while attached as a DFP */
};

static void hd_pins(Hd3ss3220State *s)
{
    qemu_set_irq(s->int_out,
                 !(s->powered && (s->control & H_INTERRUPT_STATUS)));
    qemu_set_irq(s->id_out, !(s->powered &&
                              (s->control & H_ATTACHED) == H_ATTACHED_DFP));
}

/* attached or not, as the partner and its mode have it */
static void hd_look(Hd3ss3220State *s)
{
    bool attached = s->powered && s->sink &&
                    (s->general & H_MODE) != H_MODE_UFP;

    if (attached != ((s->control & H_ATTACHED) == H_ATTACHED_DFP)) {
        s->control = (s->control & ~0xe0) | H_INTERRUPT_STATUS |
                     (attached ? H_ATTACHED_DFP : 0);   /* CC1: CABLE_DIR 0 */
    }
    hd_pins(s);
}

void hd3ss3220_sink(I2CSlave *dev, bool sink)
{
    Hd3ss3220State *s = HD3SS3220(dev);

    s->sink = sink;
    hd_look(s);
}

static void hd_reset(DeviceState *dev);

void hd3ss3220_power(I2CSlave *dev, bool on)
{
    Hd3ss3220State *s = HD3SS3220(dev);

    if (on == s->powered) {
        return;
    }
    s->powered = on;
    hd_reset(DEVICE(s));                        /* (as it starts) */
}

static uint8_t hd_read(Hd3ss3220State *s, uint8_t a)
{
    if (a < 8) {
        return hd_id[a];
    }
    switch (a) {
    case H_STATUS: return s->status;
    case H_CONTROL: return s->control;
    case H_GENERAL: return s->general;
    case H_REVISION: return 0x02;
    }
    return 0;
}

static void hd_write(Hd3ss3220State *s, uint8_t a, uint8_t v)
{
    switch (a) {
    case H_STATUS:
        s->status = (s->status & 0x3f) | (v & 0xc0);    /* the advertised */
        break;
    case H_CONTROL:
        s->control = (s->control & ~(0x06 | (v & H_INTERRUPT_STATUS))) |
                     (v & 0x06);                        /* DRP duty cycle */
        hd_pins(s);
        break;
    case H_GENERAL:
        if (v & H_SOFT_RESET) {
            hd_reset(DEVICE(s));
        } else {
            s->general = v & ~H_SOFT_RESET;
            hd_look(s);
        }
        break;
    }
}

static uint8_t hd_recv(I2CSlave *i2c)
{
    Hd3ss3220State *s = HD3SS3220(i2c);

    return hd_read(s, s->ptr++);
}

static int hd_send(I2CSlave *i2c, uint8_t data)
{
    Hd3ss3220State *s = HD3SS3220(i2c);

    if (!s->have_ptr) {
        s->ptr = data;
        s->have_ptr = true;
    } else {
        hd_write(s, s->ptr++, data);
    }
    return 0;
}

static int hd_event(I2CSlave *i2c, enum i2c_event event)
{
    Hd3ss3220State *s = HD3SS3220(i2c);

    if (event == I2C_START_SEND || event == I2C_START_RECV) {
        if (!s->powered) {
            return -1;                          /* no ACK */
        }
        if (event == I2C_START_SEND) {
            s->have_ptr = false;
        }
    }
    return 0;
}

static void hd_reset(DeviceState *dev)
{
    Hd3ss3220State *s = HD3SS3220(dev);

    s->status = s->control = s->general = 0;
    hd_look(s);
}

static void hd_init(Object *obj)
{
    Hd3ss3220State *s = HD3SS3220(obj);

    s->powered = true;                          /* (until the board says) */
    qdev_init_gpio_out_named(DEVICE(obj), &s->int_out, "int", 1);
    qdev_init_gpio_out_named(DEVICE(obj), &s->id_out, "id", 1);
}

static void hd_class_init(ObjectClass *klass, const void *data)
{
    I2CSlaveClass *k = I2C_SLAVE_CLASS(klass);

    k->event = hd_event;
    k->recv = hd_recv;
    k->send = hd_send;
    device_class_set_legacy_reset(DEVICE_CLASS(klass), hd_reset);
}

static const TypeInfo usb_c_types[] = {
    {
        .name = TYPE_FUSB302,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(Fusb302State),
        .instance_init = fusb_init,
        .class_init = fusb_class_init,
    }, {
        .name = TYPE_HD3SS3220,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(Hd3ss3220State),
        .instance_init = hd_init,
        .class_init = hd_class_init,
    },
};
DEFINE_TYPES(usb_c_types)
