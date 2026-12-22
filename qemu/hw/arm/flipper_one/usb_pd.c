/*
 * A USB Power Delivery charger, at the far end of the USB-C port's cable
 *
 * A wall charger: a source only (a DFP, no data), USB PD 3.0. Plugged in
 * (fo_pd_charger_plug()), it pulls CC1 up with its Rp (3 A: SinkTxOk), puts
 * 5 V on VBUS, and 150 ms later sends its Source_Capabilities: again every
 * 150 ms (tTypeCSendSourceCap) until one is acknowledged, and after 50 of
 * them (nCapsCount) it gives up, a charger of 5 V without PD until a hard
 * reset. What it offers (fo_pd_charger_offer()) is up to seven supplies,
 * fixed ones and programmable ones (PPS APDOs), as text: the default,
 * "5V3A 9V3A 15V3A 20V3A PPS3.3-11V3A PPS3.3-21V3A", is a 60 W charger's,
 * none above 3 A as its cable has no e-marker. Its 5 V supply is first,
 * the other fixed ones after it by their voltage, then the programmable
 * ones by theirs.
 *
 * A Request for what it offers (the object, and its operating current; a
 * programmable supply's voltage, in 20 mV steps within its range) gets an
 * Accept, then the supply moves (25 ms, and 10 ms a volt), then PS_RDY: the
 * contract holds. One for anything else gets a Reject. A programmable
 * supply gives the voltage asked for and limits its current to the current
 * asked for; a fixed one gives its voltage and up to its current. Under a
 * programmable supply's contract the sink must ask again within 15 s
 * (tPPSTimeout), or the charger hard resets. Get_Source_Cap gets the
 * capabilities again; Soft_Reset an Accept, then the capabilities;
 * Get_PPS_Status its PPS_Status (the voltage it gives; its current unknown);
 * a structured VDM request (Discover Identity) a NAK, as it tells nothing of
 * itself; anything else Not_Supported (Reject to a PD 2.0 sink, whose
 * revision it takes from its first Request). A hard reset either way: VBUS
 * off 30 ms after it (tPSHardReset), back at 5 V 760 ms later (tSrcRecover),
 * and it starts over. A new offer while a contract holds is sent at once,
 * the Rp at 1.5 A meanwhile (SinkTxNG) for tSinkTx (20 ms) before and until
 * the sink has a contract again; one that comes while a contract is being
 * made goes once it is.
 *
 * Its PHY sends a message again twice (nRetryCount for PD 3.0) tReceive
 * (1.1 ms) apart until it is acknowledged, after CC is free of the port's
 * own packets; one gone unacknowledged (but its capabilities, as above)
 * ends in a hard reset. A message takes its time on CC (300 kbit/s), and an
 * answer comes 2 ms after what it answers. While it waits for a Request
 * after its capabilities it gives the sink 250 ms: tSenderResponse's 24 to
 * 30 ms relaxed, as Linux's TCPM relaxes its own to 60 ms, for a kernel the
 * emulator may run slower than the clock it keeps. They count from when the
 * port's CPU has read the capabilities out of the port's chip, for up to
 * 5 s: on a PC with more to run than CPUs that alone can take longer.
 *
 * Its output goes to the board (@vbus: the voltage, and the most current it
 * gives), and what it does to @report as text: "offer TEXT", "contract
 * KIND MV MA" (KIND none: no contract, 5 V; fixed; pps), "event TEXT", or
 * "error TEXT" for an offer it cannot take.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/timer.h"
#include "hw/i2c/i2c.h"
#include "flipper_one.h"

#define MAX_PDOS        7
#define MS              1000000LL
#define T_FIRST_CAPS    (150 * MS)      /* VBUS up to the first capabilities */
#define T_SEND_CAPS     (150 * MS)      /* tTypeCSendSourceCap */
#define N_CAPS          50              /* nCapsCount */
#define T_SENDER_RESPONSE (250 * MS)    /* (relaxed: above) */
#define T_UNREAD        (5000 * MS)     /* (the capabilities, by the CPU) */
#define T_ANSWER        (2 * MS)
#define T_SRC_TRANSITION (25 * MS)
#define T_SLEW_PER_V    (10 * MS)
#define T_PPS_TIMEOUT   (15000 * MS)    /* tPPSTimeout */
#define T_PS_HARD_RESET (30 * MS)       /* tPSHardReset */
#define T_SRC_RECOVER   (760 * MS)      /* tSrcRecover */
#define T_SINK_TX       (20 * MS)       /* tSinkTx */
#define T_RECEIVE       1100000LL       /* tReceive */
#define T_CC_BUSY       200000LL        /* a look again at a busy CC */
#define N_RETRY         2               /* nRetryCount, PD 3.0 */
#define BIT_NS          3333            /* BMC, 300 kbit/s */
#define RP_SINK_TX_OK   3000
#define RP_SINK_TX_NG   1500

/* message types: control (no data objects), data, extended */
enum {
    C_GOODCRC = 1, C_ACCEPT = 3, C_REJECT = 4, C_PS_RDY = 6,
    C_GET_SOURCE_CAP = 7, C_SOFT_RESET = 13, C_NOT_SUPPORTED = 16,
    C_GET_PPS_STATUS = 20,
};
enum { D_SOURCE_CAP = 1, D_REQUEST = 2, D_VENDOR = 15 };
enum { E_PPS_STATUS = 12 };

/* the policy engine's state */
enum {
    PE_OFF, PE_STARTUP, PE_SEND_CAPS, PE_WAIT_REQUEST, PE_TRANSITION,
    PE_READY, PE_DISABLED, PE_HARD_RESET,
};
/* what pe_timer does next */
enum { NEXT_CAPS, NEXT_NO_REQUEST, NEXT_VBUS, NEXT_PS_RDY, NEXT_VBUS_OFF,
       NEXT_VBUS_ON };
/* what follows a message's GoodCRC */
enum { THEN_NONE, THEN_CAPS, THEN_ACCEPT, THEN_PS_RDY, THEN_SOFT_RESET };
enum { CONTRACT_NONE, CONTRACT_FIXED, CONTRACT_PPS };

typedef struct FoPdo {
    bool pps;
    int min_mv, mv, ma;             /* a fixed one's min_mv is its mv */
} FoPdo;

typedef struct PdOut {
    uint8_t b[2 + MAX_PDOS * 4];
    int len, then;
} PdOut;

struct FoPdCharger {
    I2CSlave *phy;                  /* the port's FUSB302 */
    void (*vbus)(void *opaque, int mv, int ma);
    void (*report)(void *opaque, const char *what);
    void *opaque;

    FoPdo pdo[MAX_PDOS];
    int npdo;
    char offer[160];

    int state;                      /* PE_... */
    int rev;                        /* in its headers: 2 (3.0), 1 (2.0) */
    int tx_id, rx_id;               /* MessageIDCounter; the last MessageID
                                       taken in, -1 none since a reset */
    int caps_count;
    bool caps_read;                 /* the port's CPU has the last ones, or
                                       has had its time for them: */
    int64_t caps_by;                /* ... until then */
    int kind, obj, mv, ma;          /* the contract: CONTRACT_..., its
                                       object (1 ...), voltage, current */
    int new_kind, new_obj, new_mv, new_ma;      /* accepted, coming */
    int out_mv;                     /* VBUS as it gives it */
    bool sink_tx_ng;                /* its Rp at 1.5 A */
    bool readvertise;               /* a new offer, to send once ready */

    uint8_t rx[2 + MAX_PDOS * 4];   /* a message to answer */
    int rx_len;
    bool rx_pending;
    PdOut out[4];                   /* the PHY's queue: out[0] goes */
    int nout, tries;
    int pe_next;
    QEMUTimer *pe_timer, *rx_timer, *phy_timer, *pps_timer;
};

static int64_t pd_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void pd_report(FoPdCharger *c, const char *fmt, ...)
    G_GNUC_PRINTF(2, 3);

static void pd_report(FoPdCharger *c, const char *fmt, ...)
{
    va_list ap;
    g_autofree char *text = NULL;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    if (c->report) {
        c->report(c->opaque, text);
    }
}

static void pd_contract_report(FoPdCharger *c)
{
    static const char *const kinds[] = { "none", "fixed", "pps" };

    pd_report(c, "contract %s %d %d", kinds[c->kind],
              c->kind ? c->mv : c->out_mv, c->kind ? c->ma : RP_SINK_TX_OK);
}

static void pd_output(FoPdCharger *c, int mv, int ma)
{
    c->out_mv = mv;
    c->vbus(c->opaque, mv, ma);
}

/* ------------------------------------------------------------ the offer */

/* "9V3A", "20V3.25A", "PPS3.3-21V3A" (any case) */
static bool pd_parse_one(const char *t, FoPdo *p)
{
    double lo, hi, a;
    int n = 0;

    memset(p, 0, sizeof(*p));
    if (!g_ascii_strncasecmp(t, "pps", 3)) {
        if (sscanf(t + 3, "%lf-%lf%*[vV]%lf%*[aA]%n", &lo, &hi, &a, &n) != 3 ||
            t[3 + n]) {
            return false;
        }
        p->pps = true;
    } else {
        if (sscanf(t, "%lf%*[vV]%lf%*[aA]%n", &hi, &a, &n) != 2 || t[n]) {
            return false;
        }
        lo = hi;
    }
    p->min_mv = lround(lo * 1000);
    p->mv = lround(hi * 1000);
    p->ma = lround(a * 1000);
    if (p->pps) {                   /* 100 mV and 50 mA steps */
        return p->min_mv % 100 == 0 && p->mv % 100 == 0 &&
               p->ma % 50 == 0 && p->min_mv >= 3300 &&
               p->min_mv < p->mv && p->mv <= 21000 &&
               p->ma > 0 && p->ma <= 5000;
    }
    return p->mv % 50 == 0 && p->ma % 10 == 0 && p->mv >= 5000 &&
           p->mv <= 20000 && p->ma > 0 && p->ma <= 5000;
}

static gint pd_order(gconstpointer a, gconstpointer b)
{
    const FoPdo *x = a, *y = b;

    if (x->pps != y->pps) {
        return x->pps ? 1 : -1;
    }
    return x->mv != y->mv ? x->mv - y->mv : x->min_mv - y->min_mv;
}

static void pd_send_caps(FoPdCharger *c);

/* a new offer to the sink: under SinkTxNG, tSinkTx after it, if there is a
 * contract; at once before one */
static void pd_readvertise(FoPdCharger *c)
{
    c->readvertise = false;
    if (c->kind == CONTRACT_NONE) {
        pd_send_caps(c);
        return;
    }
    c->sink_tx_ng = true;
    fusb302_attach(c->phy, RP_SINK_TX_NG);
    c->pe_next = NEXT_CAPS;
    timer_mod(c->pe_timer, pd_now() + T_SINK_TX);
}

bool fo_pd_charger_offer(FoPdCharger *c, const char *text)
{
    g_auto(GStrv) words = g_strsplit_set(text, " \t,", -1);
    FoPdo pdo[MAX_PDOS] = {};
    GString *norm = g_string_new(NULL);
    int n = 0;

    for (int i = 0; words[i]; i++) {
        if (!*words[i]) {
            continue;
        }
        if (n == MAX_PDOS || !pd_parse_one(words[i], &pdo[n])) {
            pd_report(c, "error %s: not an offer (up to seven of 5V3A, "
                      "9V2.22A, PPS3.3-11V3A ...; one of them 5 V)",
                      n == MAX_PDOS ? "more than seven" : words[i]);
            g_string_free(norm, true);
            return false;
        }
        n++;
    }
    qsort(pdo, n, sizeof(pdo[0]), pd_order);
    if (!n || pdo[0].pps || pdo[0].mv != 5000) {
        pd_report(c, "error %s: an offer starts with a 5 V supply", text);
        g_string_free(norm, true);
        return false;
    }
    memcpy(c->pdo, pdo, sizeof(pdo));
    c->npdo = n;
    for (int i = 0; i < n; i++) {
        const FoPdo *p = &pdo[i];

        if (p->pps) {
            g_string_append_printf(norm, " PPS%g-%gV%gA", p->min_mv / 1000.0,
                                   p->mv / 1000.0, p->ma / 1000.0);
        } else {
            g_string_append_printf(norm, " %gV%gA", p->mv / 1000.0,
                                   p->ma / 1000.0);
        }
    }
    pstrcpy(c->offer, sizeof(c->offer), norm->str + 1);
    g_string_free(norm, true);
    pd_report(c, "offer %s", c->offer);

    /* plugged in: the new offer now, or once a contract is made; before
     * the sink ever answered, it goes with the next capabilities */
    if (c->state == PE_READY) {
        pd_readvertise(c);
    } else if (c->state == PE_WAIT_REQUEST || c->state == PE_TRANSITION) {
        c->readvertise = true;
    }
    return true;
}

static uint32_t pd_pdo_word(const FoPdCharger *c, int i)
{
    const FoPdo *p = &c->pdo[i];

    if (p->pps) {
        return 3u << 30 | (p->mv / 100) << 17 | (p->min_mv / 100) << 8 |
               (p->ma / 50);
    }
    return (i ? 0 : 1u << 27) |     /* (the first: unconstrained power) */
           (p->mv / 50) << 10 | (p->ma / 10);
}

/* ------------------------------------------------------- the PHY's side */

static int64_t pd_packet_ns(int len)
{
    return (64 + 20 + 10 * (len + 4) + 5) * (int64_t)BIT_NS;
}

static void pd_sent(FoPdCharger *c, int then);
static void pd_failed(FoPdCharger *c, int then);

/* a message for the PHY: the header's MessageID goes in as it goes out */
static void pd_queue(FoPdCharger *c, int type, int ndo, bool ext,
                     const uint8_t *data, int len, int then)
{
    uint16_t h = (type & 0x1f) | 1 << 5 /* DFP */ | (c->rev & 3) << 6 |
                 1 << 8 /* a source */ | (ndo & 7) << 12 | (ext ? 1 << 15 : 0);
    PdOut *o;

    if (c->nout == ARRAY_SIZE(c->out)) {
        return;                     /* (never: one exchange at a time) */
    }
    o = &c->out[c->nout++];
    o->b[0] = h;
    o->b[1] = h >> 8;
    memcpy(o->b + 2, data, len);
    o->len = 2 + len;
    o->then = then;
    if (c->nout == 1) {
        c->tries = 0;
        timer_mod(c->phy_timer, pd_now() + pd_packet_ns(o->len));
    }
}

static void pd_control(FoPdCharger *c, int type, int then)
{
    pd_queue(c, type, 0, false, NULL, 0, then);
}

static void pd_data(FoPdCharger *c, int type, const uint32_t *dos, int ndo,
                    int then)
{
    uint8_t b[MAX_PDOS * 4];

    for (int i = 0; i < ndo; i++) {
        stl_le_p(b + 4 * i, dos[i]);
    }
    pd_queue(c, type, ndo, false, b, ndo * 4, then);
}

static void pd_phy_next(FoPdCharger *c)
{
    memmove(c->out, c->out + 1, --c->nout * sizeof(c->out[0]));
    c->tries = 0;
    if (c->nout) {
        timer_mod(c->phy_timer, pd_now() + pd_packet_ns(c->out[0].len));
    }
}

/* the message got its GoodCRC */
static void pd_phy_acked(FoPdCharger *c)
{
    int then = c->out[0].then;

    timer_del(c->phy_timer);
    c->tx_id = (c->tx_id + 1) & 7;
    pd_phy_next(c);
    pd_sent(c, then);
}

/* phy_timer: out[0] has been on CC; the port has it, or it goes again */
static void pd_phy(void *opaque)
{
    FoPdCharger *c = opaque;
    PdOut *o = &c->out[0];

    if (!c->nout) {
        return;
    }
    if (fusb302_cc_busy(c->phy)) {              /* after the port's packet */
        timer_mod(c->phy_timer, pd_now() + T_CC_BUSY);
        return;
    }
    o->b[1] = (o->b[1] & ~0x0e) | (c->tx_id & 7) << 1;
    if (fusb302_cc_message(c->phy, o->b, o->len)) {
        pd_phy_acked(c);
    } else if (c->tries++ < N_RETRY) {
        timer_mod(c->phy_timer, pd_now() + T_RECEIVE + pd_packet_ns(o->len));
    } else {
        int then = o->then;

        c->nout = 0;
        pd_failed(c, then);
    }
}

/* everything under way goes: a reset, unplugged */
static void pd_protocol_reset(FoPdCharger *c)
{
    timer_del(c->phy_timer);
    timer_del(c->rx_timer);
    timer_del(c->pe_timer);
    c->nout = 0;
    c->rx_pending = false;
    c->readvertise = false;
    c->tx_id = 0;
    c->rx_id = -1;
}

/* ---------------------------------------------------- the policy engine */

static void pd_no_contract(FoPdCharger *c)
{
    c->kind = CONTRACT_NONE;
    c->obj = 0;
    timer_del(c->pps_timer);
}

static void pd_sink_tx_ok(FoPdCharger *c)
{
    if (c->sink_tx_ng) {
        c->sink_tx_ng = false;
        fusb302_attach(c->phy, RP_SINK_TX_OK);
    }
}

static void pd_hard_reset(FoPdCharger *c, bool ours, const char *why)
{
    if (ours) {
        fusb302_cc_hard_reset(c->phy);          /* its signaling */
    }
    pd_protocol_reset(c);
    pd_no_contract(c);
    c->state = PE_HARD_RESET;
    c->pe_next = NEXT_VBUS_OFF;
    timer_mod(c->pe_timer, pd_now() + T_PS_HARD_RESET);
    pd_report(c, "event hard reset %s: %s", ours ? "by the charger" :
              "by the sink", why);
}

static void pd_send_caps(FoPdCharger *c)
{
    uint32_t dos[MAX_PDOS];

    for (int i = 0; i < c->npdo; i++) {
        dos[i] = pd_pdo_word(c, i);
    }
    if (c->kind == CONTRACT_NONE) {
        c->state = PE_SEND_CAPS;
    }
    pd_data(c, D_SOURCE_CAP, dos, c->npdo, THEN_CAPS);
}

static void pd_not_supported(FoPdCharger *c)
{
    pd_control(c, c->rev >= 2 ? C_NOT_SUPPORTED : C_REJECT, THEN_NONE);
}

/* a message went, and got its GoodCRC */
static void pd_sent(FoPdCharger *c, int then)
{
    switch (then) {
    case THEN_CAPS:                 /* SenderResponseTimer */
        c->state = PE_WAIT_REQUEST;
        c->caps_count = 0;
        c->caps_read = false;
        c->caps_by = pd_now() + T_UNREAD;
        c->pe_next = NEXT_NO_REQUEST;
        timer_mod(c->pe_timer, pd_now() + T_SENDER_RESPONSE);
        break;
    case THEN_ACCEPT:               /* the supply moves */
        c->state = PE_TRANSITION;
        c->pe_next = NEXT_VBUS;
        timer_mod(c->pe_timer, pd_now() + T_SRC_TRANSITION +
                  abs(c->new_mv - c->out_mv) * T_SLEW_PER_V / 1000);
        break;
    case THEN_PS_RDY:               /* the contract holds */
        c->state = PE_READY;
        c->kind = c->new_kind;
        c->obj = c->new_obj;
        c->mv = c->new_mv;
        c->ma = c->new_ma;
        if (c->kind == CONTRACT_PPS) {
            timer_mod(c->pps_timer, pd_now() + T_PPS_TIMEOUT);
        } else {
            timer_del(c->pps_timer);
        }
        pd_sink_tx_ok(c);
        pd_contract_report(c);
        if (c->readvertise) {
            pd_readvertise(c);
        }
        break;
    case THEN_SOFT_RESET:
        pd_send_caps(c);
        break;
    }
}

/* a message went unacknowledged */
static void pd_failed(FoPdCharger *c, int then)
{
    if (then == THEN_CAPS && c->kind == CONTRACT_NONE) {
        if (++c->caps_count >= N_CAPS) {
            c->state = PE_DISABLED;
            pd_report(c, "event no PD: %d capabilities unacknowledged, 5 V "
                      "until a hard reset", N_CAPS);
            return;
        }
        c->state = PE_SEND_CAPS;
        c->pe_next = NEXT_CAPS;
        timer_mod(c->pe_timer, pd_now() + T_SEND_CAPS);
        return;
    }
    pd_hard_reset(c, true, "a message unacknowledged");
}

/* the sink's Request: what it asks for, if it is offered */
static void pd_request(FoPdCharger *c, uint32_t rdo)
{
    int pos = rdo >> 28 & 7;
    const FoPdo *p = pos >= 1 && pos <= c->npdo ? &c->pdo[pos - 1] : NULL;
    int mv = 0, ma = 0;
    bool ok = false;

    if (c->state != PE_WAIT_REQUEST && c->state != PE_READY) {
        return;
    }
    timer_del(c->pe_timer);                     /* SenderResponseTimer */
    if (p && p->pps) {
        mv = (rdo >> 9 & 0x7ff) * 20;
        ma = (rdo & 0x7f) * 50;
        ok = mv >= p->min_mv && mv <= p->mv && ma <= p->ma;
    } else if (p) {
        mv = p->mv;
        ma = (rdo >> 10 & 0x3ff) * 10;          /* its operating current */
        ok = ma <= p->ma;
        ma = p->ma;                             /* (what the supply gives) */
    }
    if (!ok) {
        pd_report(c, "event reject: object %d, %d mV, %d mA", pos, mv, ma);
        c->state = PE_READY;
        pd_control(c, C_REJECT, THEN_NONE);
        pd_sink_tx_ok(c);
        if (c->readvertise) {
            pd_readvertise(c);
        }
        return;
    }
    c->new_kind = p->pps ? CONTRACT_PPS : CONTRACT_FIXED;
    c->new_obj = pos;
    c->new_mv = mv;
    c->new_ma = ma;
    if (c->new_kind == CONTRACT_PPS) {          /* (asked again: in time) */
        timer_mod(c->pps_timer, pd_now() + T_PPS_TIMEOUT);
    }
    pd_control(c, C_ACCEPT, THEN_ACCEPT);
}

/* a structured VDM's request gets a NAK; anything else, Not_Supported */
static void pd_vdm(FoPdCharger *c, uint32_t hdr)
{
    if ((hdr & 1 << 15) && !(hdr >> 6 & 3)) {
        uint32_t nak = (hdr & ~(3u << 6)) | 2u << 6;

        pd_data(c, D_VENDOR, &nak, 1, THEN_NONE);
    } else if (!(hdr & 1 << 15)) {
        pd_not_supported(c);
    }
}

static void pd_pps_status(FoPdCharger *c)
{
    uint8_t b[8] = { 0 };

    if (c->kind != CONTRACT_PPS) {
        pd_not_supported(c);
        return;
    }
    stw_le_p(b, 1 << 15 | 4);                   /* chunked, 4 bytes */
    stw_le_p(b + 2, c->out_mv / 20);            /* its output voltage */
    b[4] = 0xff;                                /* ... current: unknown */
    b[5] = 1 << 1;                              /* temperature: normal */
    pd_queue(c, E_PPS_STATUS, 2, true, b, sizeof(b), THEN_NONE);
}

/* rx_timer: the sink's message, answered */
static void pd_answer(void *opaque)
{
    FoPdCharger *c = opaque;
    uint16_t h = lduw_le_p(c->rx);
    int type = h & 0x1f, ndo = h >> 12 & 7, rev = h >> 6 & 3;

    if (!c->rx_pending) {
        return;
    }
    c->rx_pending = false;
    if (c->state == PE_TRANSITION) {
        return;                     /* (the supply moves: not now) */
    }
    if (rev && rev < c->rev) {
        c->rev = rev;               /* a PD 2.0 sink */
    }
    if (h & 1 << 15) {
        pd_not_supported(c);        /* no extended message is taken */
    } else if (!ndo) {
        switch (type) {
        case C_SOFT_RESET:
            c->tx_id = 0;
            pd_control(c, C_ACCEPT, THEN_SOFT_RESET);
            pd_report(c, "event soft reset by the sink");
            break;
        case C_GET_SOURCE_CAP:
            pd_send_caps(c);
            break;
        case C_GET_PPS_STATUS:
            pd_pps_status(c);
            break;
        case C_GOODCRC: case C_ACCEPT: case C_REJECT: case C_PS_RDY:
            break;                  /* (from a source: not here) */
        default:
            pd_not_supported(c);
            break;
        }
    } else if (type == D_REQUEST) {
        pd_request(c, ldl_le_p(c->rx + 2));
    } else if (type == D_VENDOR) {
        pd_vdm(c, ldl_le_p(c->rx + 2));
    } else {
        pd_not_supported(c);
    }
}

/* the port's message (SOP @sop): the GoodCRC's header, or -1 for none */
int fo_pd_charger_rx(FoPdCharger *c, int sop, const uint8_t *msg, int len)
{
    uint16_t h;
    int id, ndo, type;

    if (sop != FO_PD_SOP || len < 2 || c->state == PE_OFF ||
        c->state == PE_HARD_RESET || c->state == PE_DISABLED) {
        return -1;
    }
    h = lduw_le_p(msg);
    id = h >> 9 & 7;
    ndo = h >> 12 & 7;
    type = h & 0x1f;
    if (len < 2 + 4 * ndo) {
        return -1;                  /* cut short: its CRC fails */
    }
    if (!ndo && type == C_GOODCRC) {
        /* for a message the port's chip did not acknowledge itself */
        if (c->nout && c->tries && id == c->tx_id) {
            pd_phy_acked(c);
        }
        return -1;
    }
    if (!ndo && type == C_SOFT_RESET) {
        c->rx_id = -1;
    }
    if (id != c->rx_id) {           /* (a retry: acknowledged, not taken) */
        c->rx_id = id;
        memcpy(c->rx, msg, MIN(len, (int)sizeof(c->rx)));
        c->rx_len = len;
        c->rx_pending = true;
        timer_mod(c->rx_timer, pd_now() + T_ANSWER);
    }
    return C_GOODCRC | 1 << 5 | (c->rev & 3) << 6 | 1 << 8 | id << 9;
}

void fo_pd_charger_hard_reset(FoPdCharger *c)
{
    if (c->state != PE_OFF && c->state != PE_HARD_RESET) {
        pd_hard_reset(c, false, "Hard Reset signaling");
    }
}

/* pe_timer */
static void pd_step(void *opaque)
{
    FoPdCharger *c = opaque;

    switch (c->pe_next) {
    case NEXT_CAPS:
        pd_send_caps(c);
        break;
    case NEXT_NO_REQUEST:
        if (!c->caps_read) {        /* (its time from then on) */
            c->caps_read = !fusb302_unread(c->phy) || pd_now() >= c->caps_by;
            timer_mod(c->pe_timer, pd_now() + T_SENDER_RESPONSE);
            break;
        }
        pd_hard_reset(c, true, "no Request after the capabilities");
        break;
    case NEXT_VBUS:                 /* the supply at the new voltage */
        pd_output(c, c->new_mv, c->new_ma);
        c->pe_next = NEXT_PS_RDY;
        timer_mod(c->pe_timer, pd_now() + 5 * MS);
        break;
    case NEXT_PS_RDY:
        pd_control(c, C_PS_RDY, THEN_PS_RDY);
        break;
    case NEXT_VBUS_OFF:
        pd_output(c, 0, 0);
        pd_report(c, "contract none 0 0");
        c->pe_next = NEXT_VBUS_ON;
        timer_mod(c->pe_timer, pd_now() + T_SRC_RECOVER);
        break;
    case NEXT_VBUS_ON:              /* and it starts over */
        c->state = PE_STARTUP;
        c->rev = 2;
        c->caps_count = 0;
        pd_sink_tx_ok(c);
        pd_output(c, 5000, RP_SINK_TX_OK);
        pd_contract_report(c);
        c->pe_next = NEXT_CAPS;
        timer_mod(c->pe_timer, pd_now() + T_FIRST_CAPS);
        break;
    }
}

/* pps_timer: no Request in tPPSTimeout */
static void pd_pps_timeout(void *opaque)
{
    FoPdCharger *c = opaque;

    if (c->kind == CONTRACT_PPS && c->state != PE_HARD_RESET) {
        pd_hard_reset(c, true, "no Request for 15 s under PPS");
    }
}

void fo_pd_charger_plug(FoPdCharger *c, bool in)
{
    pd_protocol_reset(c);
    pd_no_contract(c);
    c->sink_tx_ng = false;
    if (!in) {
        bool was = c->state != PE_OFF;

        c->state = PE_OFF;
        fusb302_attach(c->phy, 0);
        pd_output(c, 0, 0);
        if (was) {
            pd_report(c, "contract none 0 0");
        }
        return;
    }
    c->state = PE_STARTUP;
    c->rev = 2;
    c->caps_count = 0;
    fusb302_attach(c->phy, RP_SINK_TX_OK);
    pd_output(c, 5000, RP_SINK_TX_OK);
    pd_contract_report(c);
    c->pe_next = NEXT_CAPS;
    timer_mod(c->pe_timer, pd_now() + T_FIRST_CAPS);
}

FoPdCharger *fo_pd_charger_new(I2CSlave *phy,
                               void (*vbus)(void *opaque, int mv, int ma),
                               void (*report)(void *opaque, const char *what),
                               void *opaque)
{
    FoPdCharger *c = g_new0(FoPdCharger, 1);

    c->phy = phy;
    c->vbus = vbus;
    c->report = report;
    c->opaque = opaque;
    c->rx_id = -1;
    c->pe_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pd_step, c);
    c->rx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pd_answer, c);
    c->phy_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pd_phy, c);
    c->pps_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, pd_pps_timeout, c);
    fo_pd_charger_offer(c, FO_PD_OFFER_DEFAULT);
    fusb302_partner(phy, c);
    return c;
}
