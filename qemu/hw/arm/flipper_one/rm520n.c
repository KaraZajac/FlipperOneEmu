/*
 * A 5G modem in the Flipper One's M.2 slot: a Quectel RM520N-GL as Linux
 * sees one, on USB 3 (the board's hub, SuperSpeed port 4: 2-1.4)
 *
 * Its interfaces are the RM520N's (its configuration DIAG_SER_RMNET, all
 * vendor-specific): 0, DIAG; 1, the GNSS receiver's NMEA; 2 and 3, AT
 * commands, which Linux's option driver makes ttyUSB0-3; 4, QMI (ff/ff/ff),
 * which qmi_wwan takes (2c7c:0801): an interrupt endpoint for CDC-WDM's
 * notifications, and bulk endpoints for its data. Its serial ports are
 * below.
 *
 * QMI, as CDC-WDM carries it: a message comes as SEND_ENCAPSULATED_COMMAND
 * (a QMUX frame: its service and client, then the message: a transaction,
 * its ID, TLVs); each answer, and each indication, is queued, announced
 * with a RESPONSE_AVAILABLE notification, and taken with
 * GET_ENCAPSULATED_RESPONSE. A message it does not know is answered with
 * failure, "invalid QMI command", as a modem's firmware does.
 *
 * Its data: WDS's network interface, raw IP on its bulk endpoints (WDA's
 * data format), through its netdev (a -nic of model rm520n: passt) as
 * Ethernet frames. Its addresses are the netdev's: the modem asks passt's
 * DHCP for them as it powers on (from a MAC of its own), and gives them as
 * WDS's current settings; it answers passt's ARP for that address. Without
 * a netdev, or before passt has answered, a call fails. IPv4 only: an IPv6
 * call is refused, as on a network without IPv6.
 *
 * SMS: QMI's WMS (below) and AT's (TS 27.005), its messages kept in a
 * file of the device's ("sms-file": rm520n_sms.c).
 *
 * The M.2 slot's power and reset are the board's (FULL_CARD_POWER_OFF#
 * and RESET#, which Linux's tree holds released): the modem is on USB
 * while both are. So are W_DISABLE1#, airplane mode while low (Linux's
 * rfkill "M.2 WWAN"), and W_DISABLE2#, its GNSS off while low.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qnum.h"
#include "qobject/qobject.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"
#include "chardev/char-fe.h"
#include "net/net.h"
#include "net/eth.h"
#include "flipper_one.h"
#include "rm520n_sms.h"

OBJECT_DECLARE_SIMPLE_TYPE(RM520NState, RM520N)

/* its interfaces, as the RM520N's (DIAG_SER_RMNET): 0 DIAG, 1 NMEA, 2 and 3
 * AT, 4 QMI; and their endpoints */
#define QMI_IFACE       4
#define EP_DIAG         1               /* bulk, both ways */
#define EP_NMEA_INT     3               /* (in) */
#define EP_NMEA         2               /* bulk, both ways */
#define EP_AT1_INT      5
#define EP_AT1_IN       4
#define EP_AT1_OUT      3
#define EP_AT2_INT      7
#define EP_AT2_IN       6
#define EP_AT2_OUT      4
#define EP_QMI_INT      8
#define EP_QMI_IN       14
#define EP_QMI_OUT      15
#define INTR_MPS        8
#define TTY_INTR_MPS    10
#define RESP_MAX        64              /* answers waiting, at most */

/* its services */
enum {
    SVC_CTL = 0x00, SVC_WDS = 0x01, SVC_DMS = 0x02, SVC_NAS = 0x03,
    SVC_WMS = 0x05, SVC_UIM = 0x0b, SVC_WDA = 0x1a,
};

/* QMI's errors (libqmi's QmiProtocolError) */
#define QMI_ERR_NONE            0x0000
#define QMI_ERR_INVALID_ARG     0x0030
#define QMI_ERR_NOT_PROVISIONED 0x0010
#define QMI_ERR_INVALID_CMD     0x0047
#define QMI_ERR_SIM_FILE_NOT_FOUND 0x0050
#define QMI_ERR_CALL_FAILED     0x000e
#define QMI_ERR_OUT_OF_CALL     0x000f
#define QMI_ERR_HW_RESTRICTED   0x0053
#define QMI_ERR_MISSING_ARG     0x0011
#define QMI_ERR_INVALID_TID     0x0016
#define QMI_ERR_INVALID_INDEX   0x0031
#define QMI_ERR_NO_ENTRY        0x0032
#define QMI_ERR_STORAGE_FULL    0x0033
#define QMI_ERR_DELIVERY_FAILURE 0x0038
#define QMI_ERR_ENCODING        0x003a
#define QMI_ERR_SMSC_ADDR       0x0049
#define DOWN_MAX        256             /* packets for the host, at most */
#define CALL_MTU        1500

/* a call's rates, as WDS gives them (bit/s): LTE with NR (EN-DC), and the
 * RM520N's most in that */
#define RATE_TX         75000000u
#define RATE_RX         600000000u
#define RATE_TX_MAX     550000000u
#define RATE_RX_MAX     3400000000u

/* its SIM: a USIM, ready, its PIN disabled; on MCC 001, MNC 01 (the ITU's
 * test network) */
#define SIM_ICCID       "8900101234567890123"
#define SIM_IMSI        "001010123456789"
#define SIM_SPN         "FlipperOneEmu"
#define SIM_SMSC        "+99900000100"      /* (its EF_SMSP's: the home
                                               network's, cell_air.py's) */

/* its network, as it starts: LTE on band 3 with an NR cell beside it
 * (EN-DC: 5G NSA); the cell's air may move it (s->cell) */
#define NET_MCC         1
#define NET_MNC         1
#define NET_NAME        "FlipperOneEmu"
#define NET_TAC         10783
#define NET_ECI         0x01a2b03u          /* (eNB 6699, cell 3) */
#define NET_EARFCN      1850                /* (band 3, 1800 MHz) */
#define NET_PCI         101
#define NET_NR_ARFCN    636666              /* (band n78) */
#define SIG_RSSI        (-65)               /* dBm */
#define SIG_RSRQ        (-9)                /* dB */
#define SIG_RSRP        (-78)               /* dBm */
#define SIG_SNR         18                  /* dB */
#define SIG_NR_RSRP     (-82)
#define SIG_NR_SNR      15
#define SIG_NR_RSRQ     (-10)

/* DIAG's: a frame's most (as the host sends it), its log masks' items (each
 * equipment ID's), frames waiting for the host, at most; the air's line */
#define DIAG_FRAME_MAX  8192
#define LOG_EQUIP       16
#define LOG_ITEMS_MAX   4096
#define DIAG_QUEUE_MAX  1024
#define AIR_LINE_MAX    16384

/* the cell it is on: LTE's (an NR cell beside it, if any: EN-DC, 5G NSA),
 * or NR's alone (5G SA: its PCI, TAC, NCI, NR-ARFCN and signal, nr_*) */
enum { RAT_LTE, RAT_NR };

typedef struct {
    uint8_t rat;                        /* RAT_* */
    uint16_t mcc, mnc;
    uint8_t mnc_digits;                 /* (2 or 3) */
    uint32_t tac;                       /* (16 bits on LTE, 24 on NR) */
    uint32_t eci;                       /* (28 bits: the eNB's, its cell's) */
    uint64_t nci;                       /* (36 bits: the gNB's, its cell's) */
    uint32_t earfcn;
    uint16_t pci;                       /* (the serving cell's) */
    uint32_t nr_arfcn;                  /* the NR cell's (on LTE: beside it;
                                           0, none) */
    int rssi, rsrq, rsrp, snr;          /* dBm, dB: LTE's */
    int nr_rsrp, nr_rsrq, nr_snr;       /* NR's */
    char name[32];                      /* its network's */
} RM520NCell;

/* the NAS indications a client registered for (Register Indications) */
#define NAS_IND_SERVING 1               /* Serving System */
#define NAS_IND_SYSINFO 2               /* System Info */
#define NAS_IND_SIGNAL  4               /* Signal Info */

struct RM520NState {
    USBDevice parent_obj;

    USBEndpoint *intr;
    GQueue resp;                        /* QMUX frames for the host */
    int notify;                         /* RESPONSE_AVAILABLE owed */
    uint8_t next_cid[256];              /* each service's last client ID */
    uint8_t nas_ind[256];               /* each NAS client's NAS_IND_* */
    bool dms_mode_ind[256];             /* each DMS client told its mode */
    uint8_t opmode;                     /* DMS's operating mode */
    bool w_disable1;                    /* W_DISABLE1# active (low) */
    uint8_t airplane_ctl;               /* AT+QCFG="airplanecontrol" */
    uint32_t link_layer;                /* WDA's: 1 802.3, 2 raw IP */

    /* SMS: its memories and settings (kept: sms_file), each WMS client's
     * Set Event Report, the last transfer's transaction, if unacknowledged */
    RmSmsStore sms;
    char *sms_file;
    bool wms_ind[256];
    uint32_t wms_tid, wms_unacked;
    /* ... AT's: its modes, the command's +CMS error, a +CMT to
     * acknowledge; each AT port's prompt, and what it is for */
    uint8_t cmgf, csdh, csms, cscs, cmms;
    uint8_t csmp[4];                    /* fo, vp, pid, dcs */
    int at_cms;
    bool cnma;
    uint8_t at_prompt[2];
    int at_pdu_len[2], at_stat[2], at_toda[2];
    char at_da[2][48];
    char at_text[2][1024];
    int at_text_len[2];

    /* its data */
    NICConf conf;
    NICState *nic;
    USBEndpoint *bulk_in;
    GQueue down;                        /* IP packets for the host */
    bool connected;                     /* WDS's call up */
    uint8_t call_cid;                   /* (the client that made it) */
    uint8_t family[256];                /* each WDS client's IP family */
    uint32_t tx_pkts, rx_pkts, rx_dropped;  /* the call's */
    uint64_t tx_bytes, rx_bytes;
    bool dhcp_done;                     /* passt's addresses known */
    uint32_t dhcp_xid;
    uint8_t peer[6];                    /* passt's MAC */
    uint32_t ip, gw, mask, dns[2];      /* (network order) */

    /* its serial ports: NMEA, AT, AT (TTY_*) */
    GByteArray *tty[3];                 /* bytes for the host */
    char at_line[2][512];               /* each AT port's line, typed */
    int at_len[2];
    bool at_echo[2];                    /* E1 */
    uint8_t cmee;                       /* +CMEE */
    /* its GNSS receiver */
    char *gnss_prop;                    /* "gnss": "LAT,LON[,ALT]" */
    double lat, lon, alt;
    bool gnss;                          /* started (+QGPS=1) */
    bool gnss_blocked;                  /* W_DISABLE2# low */
    int64_t gnss_since;                 /* (its start, ns) */
    QEMUTimer *nmea;

    /* its network's cell */
    RM520NCell cell;

    /* DIAG: the host's frame being read, the frames for it (the first
     * partly sent), each equipment ID's log mask; events, F3 messages */
    uint8_t diag_in[DIAG_FRAME_MAX];
    int diag_in_len;
    bool diag_esc, diag_long;
    GQueue diag_q;
    int diag_off;
    uint8_t log_mask[LOG_EQUIP][LOG_ITEMS_MAX / 8];
    bool events;
    uint32_t diag_requests, diag_logs;  /* (counts, for its log) */

    /* the cell's air (a chardev: scripts/cell_air.py), its line read */
    CharFrontend air;
    char air_line[AIR_LINE_MAX];
    int air_len;
};

/* ------------------------------------------------------------ USB side */

enum { STR_MANUFACTURER = 1, STR_PRODUCT, STR_SERIAL, STR_CONFIG };

static const USBDescStrings rm520n_strings = {
    [STR_MANUFACTURER]  = "Quectel",
    [STR_PRODUCT]       = "RM520N-GL",
    [STR_SERIAL]        = "f1e00001",
    [STR_CONFIG]        = "DIAG_SER_RMNET",
};

/* an endpoint: interrupt (@mps), or bulk (its packet @bulk, its burst at
 * SuperSpeed @burst) */
#define EP_INT(n, mps, ival) {                                          \
        .bEndpointAddress = USB_DIR_IN | (n),                           \
        .bmAttributes = USB_ENDPOINT_XFER_INT, .wMaxPacketSize = (mps), \
        .bInterval = (ival), .wBytesPerInterval = (mps) }
#define EP_BULK(dir, n, bulk, burst) {                                  \
        .bEndpointAddress = (dir) | (n),                                \
        .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = (bulk), \
        .bMaxBurst = (burst) }
#define IFACE(n, sub, proto, neps, epsv) {                              \
        .bInterfaceNumber = (n), .bNumEndpoints = (neps),               \
        .bInterfaceClass = 0xff, .bInterfaceSubClass = (sub),           \
        .bInterfaceProtocol = (proto), .eps = (epsv) }

/* the interfaces, as the RM520N's (its lsusb -v): DIAG (ff/ff/30), NMEA
 * (ff/00/40), AT, AT (ff/00/00), QMI (ff/ff/ff); at SuperSpeed QMI's bulk
 * endpoints burst 6 in, 2 out */
#define IFACES(bulk, ss) {                                              \
    IFACE(0, 0xff, 0x30, 2, ((USBDescEndpoint[]) {                      \
        EP_BULK(USB_DIR_OUT, EP_DIAG, bulk, 0),                         \
        EP_BULK(USB_DIR_IN, EP_DIAG, bulk, 0) })),                      \
    IFACE(1, 0x00, 0x40, 3, ((USBDescEndpoint[]) {                      \
        EP_INT(EP_NMEA_INT, TTY_INTR_MPS, 9),                           \
        EP_BULK(USB_DIR_IN, EP_NMEA, bulk, 0),                          \
        EP_BULK(USB_DIR_OUT, EP_NMEA, bulk, 0) })),                     \
    IFACE(2, 0x00, 0x00, 3, ((USBDescEndpoint[]) {                      \
        EP_INT(EP_AT1_INT, TTY_INTR_MPS, 9),                            \
        EP_BULK(USB_DIR_IN, EP_AT1_IN, bulk, 0),                        \
        EP_BULK(USB_DIR_OUT, EP_AT1_OUT, bulk, 0) })),                  \
    IFACE(3, 0x00, 0x00, 3, ((USBDescEndpoint[]) {                      \
        EP_INT(EP_AT2_INT, TTY_INTR_MPS, 9),                            \
        EP_BULK(USB_DIR_IN, EP_AT2_IN, bulk, 0),                        \
        EP_BULK(USB_DIR_OUT, EP_AT2_OUT, bulk, 0) })),                  \
    IFACE(QMI_IFACE, 0xff, 0xff, 3, ((USBDescEndpoint[]) {              \
        EP_INT(EP_QMI_INT, INTR_MPS, 9),                                \
        EP_BULK(USB_DIR_IN, EP_QMI_IN, bulk, (ss) ? 6 : 0),             \
        EP_BULK(USB_DIR_OUT, EP_QMI_OUT, bulk, (ss) ? 2 : 0) })) }

static const USBDescIface rm520n_ifaces_hs[5] = IFACES(512, 0);
static const USBDescIface rm520n_ifaces_ss[5] = IFACES(1024, 1);

/* (bus powered, remote wakeup; 896 mA at SuperSpeed, 500 mA at high) */
static const USBDescDevice rm520n_dev_hs = {
    .bcdUSB = 0x0210, .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 5, .bConfigurationValue = 1,
        .iConfiguration = STR_CONFIG,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_WAKEUP,
        .bMaxPower = 250,
        .nif = 5, .ifs = rm520n_ifaces_hs,
    } },
};
/* (USB 3: on the board, the hub's SuperSpeed port 4) */
static const USBDescDevice rm520n_dev_ss = {
    .bcdUSB = 0x0320, .bMaxPacketSize0 = 9, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 5, .bConfigurationValue = 1,
        .iConfiguration = STR_CONFIG,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_WAKEUP,
        .bMaxPower = 112,
        .nif = 5, .ifs = rm520n_ifaces_ss,
    } },
};

static const USBDesc rm520n_desc = {
    .id = {
        .idVendor = 0x2c7c, .idProduct = 0x0801, .bcdDevice = 0x0504,
        .iManufacturer = STR_MANUFACTURER, .iProduct = STR_PRODUCT,
        .iSerialNumber = STR_SERIAL,
    },
    .high = &rm520n_dev_hs,
    .super = &rm520n_dev_ss,
    .str = rm520n_strings,
};

/* ------------------------------------------------------------ QMI's TLVs */

typedef struct {
    uint8_t b[2048];
    int n;
} QBuf;

static void tlv(QBuf *q, uint8_t type, const void *v, int len)
{
    if (q->n + 3 + len > (int)sizeof(q->b)) {
        return;
    }
    q->b[q->n] = type;
    stw_le_p(q->b + q->n + 1, len);
    memcpy(q->b + q->n + 3, v, len);
    q->n += 3 + len;
}

static void tlv_u8(QBuf *q, uint8_t type, uint8_t v)
{
    tlv(q, type, &v, 1);
}

static void tlv_u16(QBuf *q, uint8_t type, uint16_t v)
{
    uint8_t b[2];

    stw_le_p(b, v);
    tlv(q, type, b, 2);
}

static void tlv_u32(QBuf *q, uint8_t type, uint32_t v)
{
    uint8_t b[4];

    stl_le_p(b, v);
    tlv(q, type, b, 4);
}

static void tlv_str(QBuf *q, uint8_t type, const char *s)
{
    tlv(q, type, s, strlen(s));
}

/* the result TLV (0x02): success, or failure with @err */
static void tlv_result(QBuf *q, uint16_t err)
{
    uint8_t b[4];

    stw_le_p(b, err ? 1 : 0);
    stw_le_p(b + 2, err);
    tlv(q, 0x02, b, 4);
}

/* a TLV of the request's, or NULL; its length in *len */
static const uint8_t *tlv_find(const uint8_t *t, int n, uint8_t type,
                               int *len)
{
    while (n >= 3) {
        int l = lduw_le_p(t + 1);

        if (3 + l > n) {
            break;
        }
        if (t[0] == type) {
            *len = l;
            return t + 3;
        }
        t += 3 + l;
        n -= 3 + l;
    }
    return NULL;
}

/* ------------------------------------------------- QMUX, and CDC-WDM's */

/* a QMUX frame for the host: a response (or an indication) of @svc's to
 * client @cid, transaction @tid, message @msg, with @q's TLVs */
static void qmi_send(RM520NState *s, uint8_t svc, uint8_t cid, uint16_t tid,
                     uint16_t msg, bool ind, const QBuf *q)
{
    int hdr = svc == SVC_CTL ? 6 : 7;
    GByteArray *f;
    uint8_t *b;

    if (g_queue_get_length(&s->resp) >= RESP_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "rm520n: QMI answers not taken\n");
        return;
    }
    f = g_byte_array_sized_new(6 + hdr + q->n);
    g_byte_array_set_size(f, 6 + hdr + q->n);
    b = f->data;
    b[0] = 0x01;                                /* (QMUX) */
    stw_le_p(b + 1, 5 + hdr + q->n);
    b[3] = 0x80;                                /* (from the service) */
    b[4] = svc;
    b[5] = cid;
    if (svc == SVC_CTL) {
        b[6] = ind ? 0x02 : 0x01;
        b[7] = tid;
        stw_le_p(b + 8, msg);
        stw_le_p(b + 10, q->n);
    } else {
        b[6] = ind ? 0x04 : 0x02;
        stw_le_p(b + 7, tid);
        stw_le_p(b + 9, msg);
        stw_le_p(b + 11, q->n);
    }
    memcpy(b + 6 + hdr, q->b, q->n);
    g_queue_push_tail(&s->resp, f);
    s->notify++;
    usb_wakeup(s->intr, 0);
}

/* a request's answer: its result, then @q's TLVs (a failure's too: why) */
static void qmi_answer(RM520NState *s, uint8_t svc, uint8_t cid, uint16_t tid,
                       uint16_t msg, uint16_t err, const QBuf *q)
{
    QBuf a = { .n = 0 };

    if (err == QMI_ERR_INVALID_CMD) {
        qemu_log_mask(LOG_UNIMP | LOG_GUEST_ERROR, "rm520n: QMI service "
                      "0x%02x message 0x%04x: not supported\n", svc, msg);
    }
    tlv_result(&a, err);
    if (q) {
        memcpy(a.b + a.n, q->b, q->n);
        a.n += q->n;
    }
    qmi_send(s, svc, cid, tid, msg, false, &a);
}

/* ------------------------------------------------------------- services */

/* CTL: its services' versions, client IDs, sync */
static void qmi_ctl(RM520NState *s, uint8_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    static const struct {
        uint8_t svc;
        uint16_t major, minor;
    } versions[] = {
        { SVC_CTL, 1, 5 }, { SVC_WDS, 1, 67 }, { SVC_DMS, 1, 14 },
        { SVC_NAS, 1, 25 }, { SVC_WMS, 1, 10 }, { SVC_UIM, 1, 46 },
        { SVC_WDA, 1, 16 },
    };
    QBuf q = { .n = 0 };
    const uint8_t *v;
    uint8_t b[64];
    int len, k;

    switch (msg) {
    case 0x0021:                                /* Get Version Info */
        b[0] = ARRAY_SIZE(versions);
        k = 1;
        for (int i = 0; i < ARRAY_SIZE(versions); i++) {
            b[k] = versions[i].svc;
            stw_le_p(b + k + 1, versions[i].major);
            stw_le_p(b + k + 3, versions[i].minor);
            k += 5;
        }
        tlv(&q, 0x01, b, k);
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_NONE, &q);
        break;
    case 0x0022:                                /* Allocate CID */
        v = tlv_find(t, n, 0x01, &len);
        if (!v || len < 1) {
            qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_INVALID_ARG, NULL);
            break;
        }
        b[0] = v[0];
        b[1] = ++s->next_cid[v[0]];
        if (!b[1]) {                            /* (0 is no client) */
            b[1] = s->next_cid[v[0]] = 1;
        }
        if (v[0] == SVC_WDS) {
            s->family[b[1]] = 0;
        }
        if (v[0] == SVC_NAS) {
            s->nas_ind[b[1]] = 0;
        }
        if (v[0] == SVC_DMS) {
            s->dms_mode_ind[b[1]] = false;
        }
        if (v[0] == SVC_WMS) {
            s->wms_ind[b[1]] = false;
        }
        tlv(&q, 0x01, b, 2);
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_NONE, &q);
        break;
    case 0x0023:                                /* Release CID */
        v = tlv_find(t, n, 0x01, &len);
        if (!v || len < 2) {
            qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_INVALID_ARG, NULL);
            break;
        }
        if (v[0] == SVC_WDS && v[1] == s->call_cid) {
            s->connected = false;               /* (its call goes with it) */
        }
        if (v[0] == SVC_NAS) {
            s->nas_ind[v[1]] = 0;
        }
        if (v[0] == SVC_DMS) {
            s->dms_mode_ind[v[1]] = false;
        }
        if (v[0] == SVC_WMS) {
            s->wms_ind[v[1]] = false;
        }
        tlv(&q, 0x01, v, 2);
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_NONE, &q);
        break;
    case 0x0020:                                /* Set Instance ID */
        tlv_u16(&q, 0x01, 0x0000);
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_NONE, &q);
        break;
    case 0x0026:                                /* Set Data Format */
    case 0x0027:                                /* Sync */
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_NONE, NULL);
        break;
    default:
        qmi_answer(s, SVC_CTL, 0, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        break;
    }
}

/* the call ended by the modem (@why: WDS's call end reason): WDS's Packet
 * Service Status indication, to the client that made it */
static void wds_drop(RM520NState *s, uint16_t why)
{
    QBuf q = { .n = 0 };
    uint8_t st[2] = { 1, 0 };                   /* disconnected */

    if (!s->connected) {
        return;
    }
    s->connected = false;
    tlv(&q, 0x01, st, 2);
    tlv_u16(&q, 0x10, why);
    qmi_send(s, SVC_WDS, s->call_cid, 0, 0x0022, true, &q);
}

/*
 * Airplane mode by W_DISABLE1# (the M.2 slot's pin 8, active low: the
 * RM520N-GL's hardware design has it take the module into airplane mode as
 * AT+CFUN=4 does), as Quectel's AT+QCFG="airplanecontrol" has it: with that
 * on (1 or 2; 1 here unless told, as the RM520N's design has the pin work
 * without a word of it, where the LTE modules' manual starts them at 0),
 * the pin going active enters airplane mode and its going inactive leaves
 * it, a "+QIND: airplanestatus" URC before each; while it is active
 * AT+CFUN=1 cannot leave it, nor (with 2) QMI's Set Operating Mode. At
 * each change of the operating mode, whatever made it: a call ends, NAS's
 * clients that asked hear of the service gone or back, DMS's of the mode
 * (its Event Report), after the answer to what changed it.
 */
static void nas_indicate(RM520NState *s);

static bool rm_pin_held(RM520NState *s)
{
    return s->w_disable1 && s->airplane_ctl;
}

static void rm_mode_changed(RM520NState *s, uint8_t was)
{
    if (s->opmode == was) {
        return;
    }
    if (s->opmode != 0) {                       /* (no service: no call) */
        wds_drop(s, 3);
    }
    for (int cid = 1; cid < ARRAY_SIZE(s->dms_mode_ind); cid++) {
        if (s->dms_mode_ind[cid]) {
            QBuf q = { .n = 0 };

            tlv_u8(&q, 0x14, s->opmode);        /* Operating Mode */
            qmi_send(s, SVC_DMS, cid, 0, 0x0001, true, &q);
        }
    }
    nas_indicate(s);
}

static void at_urc(RM520NState *s, const char *urc);

/* W_DISABLE1#'s level (the board's: Linux's rfkill "M.2 WWAN") */
void rm520n_w_disable1(USBDevice *dev, bool active)
{
    RM520NState *s = RM520N(dev);
    uint8_t was = s->opmode;

    if (s->w_disable1 == active) {
        return;
    }
    s->w_disable1 = active;
    if (!s->airplane_ctl || !dev->attached) {
        return;
    }
    at_urc(s, active ? "+QIND: airplanestatus,1" : "+QIND: airplanestatus,0");
    s->opmode = active ? 1 : 0;                 /* low power (CFUN 4), on */
    rm_mode_changed(s, was);
}

/* DMS: the device */
static void qmi_dms(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    QBuf q = { .n = 0 };
    const uint8_t *v;
    uint8_t b[32];
    int len;

    switch (msg) {
    case 0x0020:                                /* Get Capabilities */
        stl_le_p(b, 2500000);                   /* (kbit/s: up, down) */
        stl_le_p(b + 4, 5000000);
        b[8] = 3;                               /* simultaneous CS and PS */
        b[9] = 2;                               /* a SIM supported */
        b[10] = 3;                              /* UMTS, LTE, 5G NR */
        b[11] = 5;
        b[12] = 8;
        b[13] = 10;
        tlv(&q, 0x01, b, 14);
        break;
    case 0x0021:                                /* Get Manufacturer */
        tlv_str(&q, 0x01, "Quectel");
        break;
    case 0x0022:                                /* Get Model */
        tlv_str(&q, 0x01, "RM520N-GL");
        break;
    case 0x0023:                                /* Get Revision */
        tlv_str(&q, 0x01, "RM520NGLAAR03A07M4G");
        break;
    case 0x002c:                                /* Get Hardware Revision */
        tlv_str(&q, 0x01, "10000");
        break;
    case 0x0051:                                /* Get Software Version */
        tlv_str(&q, 0x01, "RM520NGLAAR03A07M4G_01.200.01.200");
        break;
    case 0x0025:                                /* Get IDs: the IMEI */
        tlv_str(&q, 0x11, "866758040612340");
        tlv_str(&q, 0x13, "01");
        break;
    case 0x0001:                                /* Set Event Report: its
                                                   operating mode's, kept;
                                                   the rest taken */
        v = tlv_find(t, n, 0x14, &len);
        if (v && len >= 1) {
            s->dms_mode_ind[cid] = v[0];
        }
        break;
    case 0x002d:                                /* Get Operating Mode */
        tlv_u8(&q, 0x01, s->opmode);
        tlv_u8(&q, 0x11, rm_pin_held(s) && s->opmode != 0);    /* (the
                                                   pin's: hardware's) */
        break;
    case 0x002e: {                              /* Set Operating Mode */
        uint8_t was = s->opmode;

        v = tlv_find(t, n, 0x01, &len);
        if (!v || len < 1) {
            qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_INVALID_ARG, NULL);
            return;
        }
        if (v[0] == 0 && rm_pin_held(s) && s->airplane_ctl == 2) {
            qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_HW_RESTRICTED,
                       NULL);
            return;
        }
        s->opmode = v[0];
        qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_NONE, NULL);
        rm_mode_changed(s, was);                /* (its answer first) */
        return;
    }
    case 0x0040:                                /* UIM Get CK Status */
        b[0] = 0;                               /* (no lock on the SIM) */
        b[1] = 0;
        b[2] = 0;
        tlv(&q, 0x01, b, 3);
        break;
    case 0x003c:                                /* UIM Get ICCID */
        tlv_str(&q, 0x01, SIM_ICCID);
        break;
    case 0x0043:                                /* UIM Get IMSI */
        tlv_str(&q, 0x01, SIM_IMSI);
        break;
    case 0x002b:                                /* UIM Get PIN Status */
        b[0] = 3;                               /* PIN1 disabled */
        b[1] = 3;
        b[2] = 10;
        tlv(&q, 0x11, b, 3);
        tlv(&q, 0x12, b, 3);
        break;
    case 0x0044:                                /* UIM Get State: ready */
        tlv_u8(&q, 0x01, 0);
        break;
    case 0x0024:                                /* Get MSISDN: none yet */
        qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_NOT_PROVISIONED, NULL);
        return;
    default:
        qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        return;
    }
    qmi_answer(s, SVC_DMS, cid, tid, msg, QMI_ERR_NONE, &q);
}

/* the SIM's files (EF_ICCID, EF_IMSI, EF_SPN, EF_AD), as a card has them */
static const uint8_t ef_iccid[] = { 0x98, 0x00, 0x01, 0x21, 0x43, 0x65,
                                    0x87, 0x09, 0x21, 0xf3 };
static const uint8_t ef_imsi[] = { 0x08, 0x09, 0x10, 0x10, 0x10, 0x32, 0x54,
                                   0x76, 0x98 };
static const uint8_t ef_ad[] = { 0x00, 0x00, 0x00, 0x02 };

/* UIM: the SIM card, its USIM application ready, its PIN disabled */
static void qmi_uim(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    static const uint8_t aid[16] = { 0xa0, 0x00, 0x00, 0x00, 0x87, 0x10,
                                     0x02, 0xff, 0x33, 0xff, 0x01, 0x89,
                                     0x06, 0x01, 0x00, 0xff };
    QBuf q = { .n = 0 };
    const uint8_t *v;
    uint8_t b[64];
    int len, k;

    switch (msg) {
    case 0x002f:                                /* Get Card Status */
        stw_le_p(b, 0x0000);                    /* GW primary: card 0, app 0 */
        stw_le_p(b + 2, 0xffff);                /* (no 1x, no secondaries) */
        stw_le_p(b + 4, 0xffff);
        stw_le_p(b + 6, 0xffff);
        b[8] = 1;                               /* one card: present, */
        b[9] = 1;
        b[10] = 0;                              /* no UPIN */
        b[11] = 0;
        b[12] = 0;
        b[13] = 0;
        b[14] = 1;                              /* one application: */
        b[15] = 2;                              /* a USIM, ready, */
        b[16] = 7;
        b[17] = 2;                              /* (personalization ready) */
        b[18] = 0;
        b[19] = 0;
        b[20] = 0;
        b[21] = sizeof(aid);
        memcpy(b + 22, aid, sizeof(aid));
        k = 22 + sizeof(aid);
        b[k++] = 0;                             /* (UPIN not PIN1's) */
        b[k++] = 3;                             /* PIN1 disabled, */
        b[k++] = 3;                             /* its retries 3, PUK 10 */
        b[k++] = 10;
        b[k++] = 3;                             /* PIN2 disabled */
        b[k++] = 3;
        b[k++] = 10;
        tlv(&q, 0x10, b, k);
        break;
    case 0x0020:                                /* Read Transparent */
        v = tlv_find(t, n, 0x02, &len);
        if (!v || len < 2) {
            qmi_answer(s, SVC_UIM, cid, tid, msg, QMI_ERR_INVALID_ARG, NULL);
            return;
        }
        switch (lduw_le_p(v)) {
        case 0x2fe2:
            v = ef_iccid, len = sizeof(ef_iccid);
            break;
        case 0x6f07:
            v = ef_imsi, len = sizeof(ef_imsi);
            break;
        case 0x6f46:                            /* (the name, padded) */
            memset(b, 0xff, 17);
            b[0] = 0x01;
            memcpy(b + 1, SIM_SPN, strlen(SIM_SPN));
            v = b, len = 17;
            break;
        case 0x6fad:
            v = ef_ad, len = sizeof(ef_ad);
            break;
        default:
            qmi_answer(s, SVC_UIM, cid, tid, msg, QMI_ERR_SIM_FILE_NOT_FOUND,
                       NULL);
            return;
        }
        {
            uint8_t sw[2] = { 0x90, 0x00 }, r[64];

            tlv(&q, 0x10, sw, 2);
            stw_le_p(r, len);
            memcpy(r + 2, v, len);
            tlv(&q, 0x11, r, 2 + len);
        }
        break;
    case 0x002e:                                /* Register Events */
        v = tlv_find(t, n, 0x01, &len);
        tlv_u32(&q, 0x10, v && len >= 4 ? ldl_le_p(v) : 0);
        break;
    default:
        qmi_answer(s, SVC_UIM, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        return;
    }
    qmi_answer(s, SVC_UIM, cid, tid, msg, QMI_ERR_NONE, &q);
}

/* NAS: registered (while online) on its network: LTE with an NR cell, or
 * (the air's) an NR cell alone; its indications (Serving System, System
 * Info, Signal Info) to the clients that registered for them, as the cell
 * moves */
/* a PLMN as 3GPP's BCD (TS 24.008, 10.5.1.3: MCC 2 | MCC 1, MNC 3 | MCC 3,
 * MNC 2 | MNC 1; a two-digit MNC's third F) */
static void plmn_bcd(const RM520NCell *c, uint8_t *b)
{
    bool three = c->mnc_digits == 3;
    int n1 = three ? c->mnc / 100 : c->mnc / 10;
    int n2 = three ? c->mnc / 10 % 10 : c->mnc % 10;
    int n3 = three ? c->mnc % 10 : 0xf;

    b[0] = (c->mcc / 10 % 10) << 4 | c->mcc / 100;
    b[1] = n3 << 4 | c->mcc % 10;
    b[2] = n2 << 4 | n1;
}

/* an LTE channel's band (TS 36.101's downlink EARFCNs; the common ones) */
static int lte_band(uint32_t earfcn)
{
    static const struct { uint32_t lo, hi; int band; } t[] = {
        { 0, 599, 1 }, { 600, 1199, 2 }, { 1200, 1949, 3 },
        { 1950, 2399, 4 }, { 2400, 2649, 5 }, { 2750, 3449, 7 },
        { 3450, 3799, 8 }, { 5010, 5179, 12 }, { 5180, 5279, 13 },
        { 5280, 5379, 14 }, { 5730, 5849, 17 }, { 6150, 6449, 20 },
        { 8040, 8689, 25 }, { 8690, 9039, 26 }, { 9210, 9659, 28 },
        { 37750, 38249, 38 }, { 38650, 39649, 40 }, { 39650, 41589, 41 },
        { 66436, 67335, 66 }, { 68586, 68935, 71 },
    };

    for (int i = 0; i < ARRAY_SIZE(t); i++) {
        if (earfcn >= t[i].lo && earfcn <= t[i].hi) {
            return t[i].band;
        }
    }
    return 0;
}

/* an NR channel's band (TS 38.104's NR-ARFCNs; the common ones, n78 before
 * n77, which takes its range in), and whether it is TDD */
static int nr_band(uint32_t arfcn)
{
    static const struct {
        uint32_t lo, hi;
        int band;
    } bands[] = {
        { 620000, 653333, 78 }, { 620000, 680000, 77 },
        { 693334, 733333, 79 }, { 499200, 537999, 41 },
        { 422000, 434000, 1 }, { 361000, 376000, 3 },
        { 151600, 160600, 28 }, { 123400, 130400, 71 },
    };

    for (int i = 0; i < ARRAY_SIZE(bands); i++) {
        if (arfcn >= bands[i].lo && arfcn <= bands[i].hi) {
            return bands[i].band;
        }
    }
    return 78;
}

static bool nr_tdd(int band)
{
    return band == 41 || band == 77 || band == 78 || band == 79;
}

/* a 3GPP RAT's system info (LTE's v2, NR5G's: their 29 octets): its domain
 * (2 PS, 3 CS and PS), roaming off, not forbidden, no LAC, its cell (an
 * NCI's 32 LSBs on NR), no reject, its network, its TAC (16 bits) */
static void nas_rat_info(const RM520NCell *c, uint8_t *b, uint8_t domain)
{
    char plmn[8];

    memset(b, 0, 29);
    b[0] = 1;                                   /* domain */
    b[1] = domain;
    b[2] = 1;                                   /* (its capability, the same) */
    b[3] = domain;
    b[4] = 1;                                   /* roaming off */
    b[6] = 1;                                   /* not forbidden */
    b[11] = 1;                                  /* its cell */
    stl_le_p(b + 12, c->rat == RAT_NR ? (uint32_t)c->nci : c->eci);
    b[19] = 1;                                  /* its network: MCC, MNC */
    snprintf(plmn, sizeof(plmn), c->mnc_digits == 3 ? "%03u%03u" :
             "%03u%02u\xff", c->mcc % 1000, c->mnc % 1000);
    memcpy(b + 20, plmn, 6);
    b[26] = 1;                                  /* its TAC */
    stw_le_p(b + 27, c->tac);
}

/* NAS's serving system: Get Serving System's answer, its indication's */
static void nas_serving_system(RM520NState *s, QBuf *q)
{
    const RM520NCell *c = &s->cell;
    bool online = s->opmode == 0, nr = c->rat == RAT_NR;
    uint8_t b[48];

    b[0] = online ? 1 : 0;                      /* registered, or not */
    b[1] = online && !nr ? 1 : 2;               /* CS (LTE's, combined), PS: */
    b[2] = online ? 1 : 2;                      /* attached */
    b[3] = 2;                                   /* 3GPP */
    b[4] = online ? 1 : 0;                      /* its radio: NR5G, or LTE */
    b[5] = nr ? 0x0c : 8;
    tlv(q, 0x01, b, online ? 6 : 5);
    if (!online) {
        return;
    }
    tlv_u8(q, 0x10, 1);                         /* (roaming off) */
    if (!nr) {
        b[0] = 1;
        b[1] = 0x0b;                            /* (data: LTE; NR has no
                                                   number of its own) */
        tlv(q, 0x11, b, 2);
    }
    stw_le_p(b, c->mcc);
    stw_le_p(b + 2, c->mnc);
    b[4] = strlen(c->name);
    memcpy(b + 5, c->name, b[4]);
    tlv(q, 0x12, b, 5 + b[4]);
    tlv_u32(q, 0x1d, nr ? (uint32_t)c->nci : c->eci);
    tlv_u16(q, 0x24, c->tac);
}

/* NAS's system info: Get System Info's answer, or (@ind) its indication's,
 * which numbers NR5G's TLVs apart: LTE's service (and EN-DC's NR cell), or
 * NR5G's (5G SA: PS alone; its 24-bit TAC besides) */
static void nas_system_info(RM520NState *s, QBuf *q, bool ind)
{
    const RM520NCell *c = &s->cell;
    bool online = s->opmode == 0;
    bool lte = online && c->rat == RAT_LTE, nr = online && c->rat == RAT_NR;
    uint8_t b[32];

    b[0] = lte ? 2 : 0;                         /* LTE: available, or none */
    b[1] = b[0];
    b[2] = lte;                                 /* (the preferred data path) */
    tlv(q, 0x14, b, 3);
    if (lte) {
        nas_rat_info(c, b, 3);                  /* (CS and PS) */
        tlv(q, 0x19, b, 29);
        tlv_u8(q, ind ? 0x50 : 0x4e, c->nr_arfcn != 0);  /* EN-DC: an NR
                                                   cell */
    }
    if (nr) {
        b[0] = 2;                               /* NR5G: available */
        b[1] = 2;
        b[2] = 1;
        tlv(q, ind ? 0x4c : 0x4a, b, 3);
        nas_rat_info(c, b, 2);                  /* (PS alone) */
        tlv(q, ind ? 0x4d : 0x4b, b, 29);
        b[0] = c->tac >> 16;
        b[1] = c->tac >> 8;
        b[2] = c->tac;
        tlv(q, ind ? 0x52 : 0x50, b, 3);
    }
}

/* NAS's signal info: Get Signal Info's answer, its indication's (the same
 * TLVs): LTE's, NR5G's (EN-DC's NR cell, or NR alone) */
static void nas_signal_info(RM520NState *s, QBuf *q)
{
    const RM520NCell *c = &s->cell;
    uint8_t b[8];

    if (s->opmode != 0) {
        return;
    }
    if (c->rat == RAT_LTE) {
        b[0] = (uint8_t)c->rssi;                /* LTE */
        b[1] = (uint8_t)c->rsrq;
        stw_le_p(b + 2, c->rsrp);
        stw_le_p(b + 4, c->snr * 10);
        tlv(q, 0x14, b, 6);
    }
    if (c->rat == RAT_NR || c->nr_arfcn) {
        stw_le_p(b, c->nr_rsrp);                /* NR */
        stw_le_p(b + 2, c->nr_snr * 10);
        tlv(q, 0x17, b, 4);
        tlv_u16(q, 0x18, c->nr_rsrq);
    }
}

/* the cell moved: NAS's indications, to each client that asked for them */
static void nas_indicate(RM520NState *s)
{
    for (int cid = 1; cid < ARRAY_SIZE(s->nas_ind); cid++) {
        QBuf q = { .n = 0 };

        if (s->nas_ind[cid] & NAS_IND_SYSINFO) {
            nas_system_info(s, &q, true);
            qmi_send(s, SVC_NAS, cid, 0, 0x004e, true, &q);
            q.n = 0;
        }
        if (s->nas_ind[cid] & NAS_IND_SERVING) {
            nas_serving_system(s, &q);
            qmi_send(s, SVC_NAS, cid, 0, 0x0024, true, &q);
            q.n = 0;
        }
        if (s->nas_ind[cid] & NAS_IND_SIGNAL) {
            nas_signal_info(s, &q);
            qmi_send(s, SVC_NAS, cid, 0, 0x0051, true, &q);
        }
    }
}

static void qmi_nas(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    bool online = s->opmode == 0;
    const RM520NCell *c = &s->cell;
    QBuf q = { .n = 0 };
    uint8_t b[64];
    int k, len;

    switch (msg) {
    case 0x0002:                                /* Set Event Report */
    case 0x0033:                                /* Set System Selection
                                                   Preference */
    case 0x0050:                                /* Config Signal Info */
    case 0x006c:                                /* ... v2 */
        break;
    case 0x0003: {                              /* Register Indications: the
                                                   ones it sends */
        static const struct {
            uint8_t type, flag;
        } ind[] = {
            { 0x13, NAS_IND_SERVING },          /* Serving System Events */
            { 0x18, NAS_IND_SYSINFO },          /* System Info */
            { 0x19, NAS_IND_SIGNAL },           /* Signal Info */
        };

        for (k = 0; k < ARRAY_SIZE(ind); k++) {
            const uint8_t *v = tlv_find(t, n, ind[k].type, &len);

            if (v && len >= 1) {
                s->nas_ind[cid] = v[0] ? s->nas_ind[cid] | ind[k].flag :
                                  s->nas_ind[cid] & ~ind[k].flag;
            }
        }
        break;
    }
    case 0x0024:                                /* Get Serving System */
        nas_serving_system(s, &q);
        break;
    case 0x004d:                                /* Get System Info */
        nas_system_info(s, &q, false);
        break;
    case 0x004f:                                /* Get Signal Info */
        nas_signal_info(s, &q);
        break;
    case 0x0020:                                /* Get Signal Strength */
        if (!online) {
            qmi_answer(s, SVC_NAS, cid, tid, msg, 0x001d, NULL);  /* (no
                                                   service) */
            return;
        }
        b[0] = (uint8_t)(c->rat == RAT_NR ? c->nr_rsrp : c->rssi);
        b[1] = c->rat == RAT_NR ? 0x0c : 8;     /* NR5G, LTE */
        tlv(&q, 0x01, b, 2);
        if (c->rat == RAT_NR) {
            break;
        }
        b[0] = (uint8_t)c->rsrq;
        tlv(&q, 0x16, b, 2);
        tlv_u16(&q, 0x17, c->snr * 10);
        tlv_u16(&q, 0x18, c->rsrp);
        break;
    case 0x0043:                                /* Get Cell Location Info */
        if (!online) {
            break;
        }
        if (c->rat == RAT_NR) {                 /* NR5G's cell: its PLMN, */
            plmn_bcd(c, b);                     /* TAC (24 bits, big-endian), */
            b[3] = c->tac >> 16;                /* NCI, PCI; RSRQ, RSRP, SNR */
            b[4] = c->tac >> 8;                 /* (tenths of a dB) */
            b[5] = c->tac;
            stq_le_p(b + 6, c->nci);
            stw_le_p(b + 14, c->pci);
            stw_le_p(b + 16, c->nr_rsrq * 10);
            stw_le_p(b + 18, c->nr_rsrp * 10);
            stw_le_p(b + 20, c->nr_snr * 10);
            tlv(&q, 0x2f, b, 22);
            tlv_u32(&q, 0x2e, c->nr_arfcn);
            break;
        }
        b[0] = 0;                               /* (connected) */
        plmn_bcd(c, b + 1);                     /* its PLMN, as BCD */
        stw_le_p(b + 4, c->tac);
        stl_le_p(b + 6, c->eci);
        stw_le_p(b + 10, c->earfcn);            /* (16 bits, as QMI has it) */
        stw_le_p(b + 12, c->pci);
        b[14] = 5;                              /* (reselection: priority, */
        b[15] = 10;                             /* thresholds) */
        b[16] = 4;
        b[17] = 30;
        b[18] = 1;                              /* the cell, measured */
        k = 19;
        stw_le_p(b + k, c->pci);
        stw_le_p(b + k + 2, c->rsrq * 10);
        stw_le_p(b + k + 4, c->rsrp * 10);
        stw_le_p(b + k + 6, c->rssi * 10);
        stw_le_p(b + k + 8, 40);
        tlv(&q, 0x13, b, k + 10);
        if (c->nr_arfcn) {
            tlv_u32(&q, 0x2e, c->nr_arfcn);
        }
        break;
    case 0x0025:                                /* Get Home Network: the
                                                   SIM's */
        stw_le_p(b, NET_MCC);
        stw_le_p(b + 2, NET_MNC);
        b[4] = strlen(NET_NAME);
        memcpy(b + 5, NET_NAME, b[4]);
        tlv(&q, 0x01, b, 5 + b[4]);
        break;
    case 0x0044:                                /* Get PLMN Name: its */
        k = 0;                                  /* (in ASCII) */
        b[k++] = 1;
        b[k++] = strlen(NET_NAME);
        memcpy(b + k, NET_NAME, strlen(NET_NAME));
        k += strlen(NET_NAME);
        for (int i = 0; i < 2; i++) {           /* short, long */
            b[k++] = 1;
            b[k++] = 0;
            b[k++] = 0;
            b[k++] = strlen(NET_NAME);
            memcpy(b + k, NET_NAME, strlen(NET_NAME));
            k += strlen(NET_NAME);
        }
        tlv(&q, 0x10, b, k);
        break;
    case 0x0034:                                /* Get System Selection
                                                   Preference: UMTS, LTE,
                                                   5G NR */
        tlv_u16(&q, 0x11, 1 << 3 | 1 << 4 | 1 << 6);
        break;
    default:
        qmi_answer(s, SVC_NAS, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        return;
    }
    qmi_answer(s, SVC_NAS, cid, tid, msg, QMI_ERR_NONE, &q);
}

static void dhcp_start(RM520NState *s);

/* WDS: one call (its packet data handle 1), on the addresses passt gave;
 * IPv4 */
static void qmi_wds(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    QBuf q = { .n = 0 };
    const uint8_t *v;
    uint32_t mask = 0x3ff;
    uint8_t b[16];
    int len;

    switch (msg) {
    case 0x0001:                                /* Set Event Report */
    case 0x0003:                                /* Indication Register */
        break;
    case 0x004d:                                /* Set IP Family */
        v = tlv_find(t, n, 0x01, &len);
        if (!v || len < 1) {
            qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_INVALID_ARG, NULL);
            return;
        }
        s->family[cid] = v[0];
        break;
    case 0x0020:                                /* Start Network */
        v = tlv_find(t, n, 0x19, &len);         /* (its IP family) */
        if ((v && len >= 1 && v[0] == 6) ||
            (!(v && len >= 1) && s->family[cid] == 6)) {
            /* IPv4 only: an IPv6 call is refused, as by a network that
             * has none (ESM cause 50: "PDN type IPv4 only allowed") */
            tlv_u16(&q, 0x10, 1);
            stw_le_p(b, 6);                     /* (3GPP's) */
            stw_le_p(b + 2, 50);
            tlv(&q, 0x11, b, 4);
            qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_CALL_FAILED, &q);
            return;
        }
        if (s->opmode != 0 || !s->dhcp_done) {  /* (no service, no uplink) */
            if (!s->dhcp_done) {
                dhcp_start(s);                  /* (asked again) */
            }
            qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_CALL_FAILED, NULL);
            return;
        }
        s->connected = true;
        s->call_cid = cid;
        s->tx_pkts = s->rx_pkts = s->rx_dropped = 0;
        s->tx_bytes = s->rx_bytes = 0;
        tlv_u32(&q, 0x01, 1);
        break;
    case 0x0021:                                /* Stop Network */
        s->connected = false;
        break;
    case 0x0022:                                /* Get Packet Service Status */
        tlv_u8(&q, 0x01, s->connected ? 2 : 1);
        break;
    case 0x0023:                                /* Get Channel Rates */
    case 0x0024:                                /* Get Packet Statistics */
    case 0x002d:                                /* Get Current Settings */
        if (!s->connected) {
            qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_OUT_OF_CALL, NULL);
            return;
        }
        if (msg == 0x0023) {
            stl_le_p(b, RATE_TX);
            stl_le_p(b + 4, RATE_RX);
            stl_le_p(b + 8, RATE_TX_MAX);
            stl_le_p(b + 12, RATE_RX_MAX);
            tlv(&q, 0x01, b, 16);
        } else if (msg == 0x0024) {             /* (what the mask asks) */
            v = tlv_find(t, n, 0x01, &len);
            if (v && len >= 4) {
                mask = ldl_le_p(v);
            }
            for (int i = 0; i < 10; i++) {
                static const uint8_t type[10] = {
                    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x19, 0x1a, 0x1d, 0x1e,
                };
                uint64_t val[10] = {
                    s->tx_pkts, s->rx_pkts, 0, 0, 0, 0,
                    s->tx_bytes, s->rx_bytes, 0, s->rx_dropped,
                };

                if (!(mask & (1u << i))) {
                    continue;
                }
                if (i == 6 || i == 7) {
                    stq_le_p(b, val[i]);
                    tlv(&q, type[i], b, 8);
                } else {
                    tlv_u32(&q, type[i], val[i]);
                }
            }
        } else {
            tlv_u32(&q, 0x1e, be32_to_cpu(s->ip));
            tlv_u32(&q, 0x20, be32_to_cpu(s->gw));
            tlv_u32(&q, 0x21, be32_to_cpu(s->mask));
            tlv_u32(&q, 0x15, be32_to_cpu(s->dns[0]));
            if (s->dns[1]) {
                tlv_u32(&q, 0x16, be32_to_cpu(s->dns[1]));
            }
            tlv_u32(&q, 0x29, CALL_MTU);
            tlv_u8(&q, 0x2b, 4);
        }
        break;
    default:
        qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        return;
    }
    qmi_answer(s, SVC_WDS, cid, tid, msg, QMI_ERR_NONE, &q);
}

/* ------------------------------------------------- its data, and passt */

/* an Ethernet frame for passt: @type's payload, from its own MAC */
static void eth_out(RM520NState *s, const uint8_t *dst, uint16_t type,
                    const uint8_t *pl, int n)
{
    uint8_t f[1600];

    if (!s->nic || n > (int)sizeof(f) - 14) {
        return;
    }
    memcpy(f, dst, 6);
    memcpy(f + 6, s->conf.macaddr.a, 6);
    stw_be_p(f + 12, type);
    memcpy(f + 14, pl, n);
    qemu_send_packet(qemu_get_queue(s->nic), f, 14 + n);
}

static uint16_t ip_csum(const uint8_t *h, int n)
{
    uint32_t sum = 0;

    for (int i = 0; i < n; i += 2) {
        sum += lduw_be_p(h + i);
    }
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return ~sum;
}

/* DHCP to passt, for its addresses: DISCOVER, then REQUEST of what it
 * offered */
static void dhcp_send(RM520NState *s, uint8_t type, uint32_t want,
                      uint32_t server)
{
    static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint8_t b[20 + 8 + 300] = { 0 }, *u = b + 20, *d = b + 28;
    int k = 240;

    d[0] = 1;                                   /* BOOTREQUEST, Ethernet */
    d[1] = 1;
    d[2] = 6;
    stl_be_p(d + 4, s->dhcp_xid);
    stw_be_p(d + 10, 0x8000);                   /* (answer by broadcast) */
    memcpy(d + 28, s->conf.macaddr.a, 6);
    stl_be_p(d + 236, 0x63825363);              /* (the magic cookie) */
    d[k++] = 53;
    d[k++] = 1;
    d[k++] = type;
    if (type == 3) {
        d[k++] = 50;                            /* the address offered */
        d[k++] = 4;
        memcpy(d + k, &want, 4);
        k += 4;
        d[k++] = 54;                            /* by whom */
        d[k++] = 4;
        memcpy(d + k, &server, 4);
        k += 4;
    }
    d[k++] = 55;                                /* mask, router, DNS */
    d[k++] = 3;
    d[k++] = 1;
    d[k++] = 3;
    d[k++] = 6;
    d[k++] = 255;
    k = 300;
    stw_be_p(u, 68);
    stw_be_p(u + 2, 67);
    stw_be_p(u + 4, 8 + k);
    b[0] = 0x45;                                /* IPv4: 0.0.0.0 to all */
    stw_be_p(b + 2, 20 + 8 + k);
    b[8] = 64;
    b[9] = 17;
    memset(b + 16, 0xff, 4);
    stw_be_p(b + 10, ip_csum(b, 20));
    eth_out(s, bcast, ETH_P_IP, b, 20 + 8 + k);
}

static void dhcp_start(RM520NState *s)
{
    s->dhcp_done = false;
    s->dhcp_xid = g_random_int();
    if (s->nic && qemu_get_queue(s->nic)->peer) {
        dhcp_send(s, 1, 0, 0);
    }
}

/* passt's answer: an OFFER (then the REQUEST), or the ACK, its addresses */
static void dhcp_rx(RM520NState *s, const uint8_t *eth, const uint8_t *d,
                    int n)
{
    uint8_t type = 0;
    uint32_t server = 0, mask = 0, gw = 0, dns[2] = { 0, 0 };

    if (n < 240 || d[0] != 2 || ldl_be_p(d + 4) != s->dhcp_xid ||
        ldl_be_p(d + 236) != 0x63825363) {
        return;
    }
    for (int k = 240; k + 1 < n && d[k] != 255; ) {
        uint8_t o = d[k], l;

        if (o == 0) {
            k++;
            continue;
        }
        l = d[k + 1];
        if (k + 2 + l > n) {
            break;
        }
        if (o == 53 && l >= 1) {
            type = d[k + 2];
        } else if (o == 54 && l >= 4) {
            memcpy(&server, d + k + 2, 4);
        } else if (o == 1 && l >= 4) {
            memcpy(&mask, d + k + 2, 4);
        } else if (o == 3 && l >= 4) {
            memcpy(&gw, d + k + 2, 4);
        } else if (o == 6 && l >= 4) {
            memcpy(&dns[0], d + k + 2, 4);
            if (l >= 8) {
                memcpy(&dns[1], d + k + 6, 4);
            }
        }
        k += 2 + l;
    }
    if (type == 2) {                            /* OFFER */
        uint32_t yi;

        memcpy(&yi, d + 16, 4);
        dhcp_send(s, 3, yi, server);
    } else if (type == 5) {                     /* ACK */
        memcpy(&s->ip, d + 16, 4);
        s->gw = gw ? gw : server;
        s->mask = mask ? mask : cpu_to_be32(0xffffff00);
        s->dns[0] = dns[0] ? dns[0] : s->gw;
        s->dns[1] = dns[1];
        memcpy(s->peer, eth + 6, 6);
        s->dhcp_done = true;
    }
}

static bool rm520n_can_receive(NetClientState *nc)
{
    return true;
}

/* passt's frame: DHCP's answer, ARP for its address, or the call's IP */
static ssize_t rm520n_receive(NetClientState *nc, const uint8_t *buf,
                              size_t size)
{
    RM520NState *s = qemu_get_nic_opaque(nc);
    uint16_t type;

    if (size < 14) {
        return size;
    }
    type = lduw_be_p(buf + 12);
    if (type == ETH_P_ARP && size >= 42 && lduw_be_p(buf + 20) == 1 &&
        s->dhcp_done && !memcmp(buf + 38, &s->ip, 4)) {
        uint8_t a[28];                          /* (it is here) */

        memcpy(a, buf + 14, 8);
        stw_be_p(a + 6, 2);
        memcpy(a + 8, s->conf.macaddr.a, 6);
        memcpy(a + 14, &s->ip, 4);
        memcpy(a + 18, buf + 22, 10);
        eth_out(s, buf + 6, ETH_P_ARP, a, 28);
        return size;
    }
    if (type != ETH_P_IP && type != ETH_P_IPV6) {
        return size;
    }
    if (type == ETH_P_IP && size >= 14 + 20) {  /* DHCP's, to the modem */
        int ihl = (buf[14] & 0x0f) * 4;

        if (ihl >= 20 && size >= 14 + ihl + 8 + 240 && buf[14 + 9] == 17 &&
            lduw_be_p(buf + 14 + ihl + 2) == 68) {
            dhcp_rx(s, buf, buf + 14 + ihl + 8, size - 14 - ihl - 8);
            return size;
        }
    }
    if (!s->connected) {
        return size;                            /* (no call: dropped) */
    }
    if (size - 14 > CALL_MTU ||                 /* (passt's MTU is more) */
        g_queue_get_length(&s->down) >= DOWN_MAX) {
        s->rx_dropped++;
        return size;
    }
    g_queue_push_tail(&s->down, g_byte_array_append(g_byte_array_new(),
                                                    buf + 14, size - 14));
    usb_wakeup(s->bulk_in, 0);
    return size;
}

static NetClientInfo rm520n_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = rm520n_can_receive,
    .receive = rm520n_receive,
};

/* WDA: the data format, raw IP or 802.3, no aggregation */
static void qmi_wda(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    QBuf q = { .n = 0 };
    const uint8_t *v;
    int len;

    switch (msg) {
    case 0x0020:                                /* Set Data Format */
        v = tlv_find(t, n, 0x11, &len);
        if (v && len >= 4 && (ldl_le_p(v) == 1 || ldl_le_p(v) == 2)) {
            s->link_layer = ldl_le_p(v);
        }
        /* fall through: the format as it now is */
    case 0x0021:                                /* Get Data Format */
        tlv_u8(&q, 0x10, 0);                    /* (no QoS header) */
        tlv_u32(&q, 0x11, s->link_layer);
        tlv_u32(&q, 0x12, 0);                   /* (no aggregation) */
        tlv_u32(&q, 0x13, 0);
        break;
    default:
        qmi_answer(s, SVC_WDA, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        return;
    }
    qmi_answer(s, SVC_WDA, cid, tid, msg, QMI_ERR_NONE, &q);
}

/*
 * WMS: SMS, as ModemManager uses it (its messaging over QMI). A message for
 * the modem (the cell's air's) is first what a phone makes of it: a Type 0
 * (TP-PID 0x40, TS 23.040 9.2.3.9) acknowledged and thrown away; (U)SIM
 * data download (0x7F, class 2) the SIM's, not the host's; a message
 * waiting indication's "discard message" thrown away. The rest go where
 * their class's route says (Set Routes; Get Routes): stored in the SIM's
 * memory (UIM) or the module's (NV), unread, over the one a "Replace Short
 * Message Type" 1-7 replaces, and told to each client that asked (Set
 * Event Report: an Event Report indication, the memory and index); or
 * given to them (a transfer route: the TPDU itself, for them to
 * acknowledge with Send Ack, or acknowledged); or thrown away. Memories
 * are listed (by status: List Messages), read as stored (Raw Read: the
 * SMSC's address, the TPDU), retagged (Modify Tag), written (Raw Write)
 * and emptied (Delete); messages are sent (Raw Send, Send From Memory
 * Storage) to the cell's air, each its TP-MR the module's next, which the
 * network takes while the modem is on it. GSM/WCDMA's (format 6, point to
 * point) alone: a CDMA mode's lists are empty.
 */
#define WMS_FORMAT_GW_PP        0x06
#define WMS_MODE_CDMA           0x00
#define WMS_MODE_GW             0x01

static void air_write(RM520NState *s, const char *line);
static bool at_to_te(RM520NState *s, const uint8_t *pdu, int len,
                     const SmsTpdu *p);
static void at_stored(RM520NState *s, int mem, int index, const SmsTpdu *p);

static const char *const sms_mem_name[SMS_MEMS] = { "SM", "ME" };
static const char *const sms_class_name[SMS_CLASSES] = {
    "class 0", "class 1", "class 2", "class 3", "no class",
};

/* @mem's message @index, new: to each client that asked (an Event Report) */
static void wms_told(RM520NState *s, int mem, int index)
{
    for (int cid = 1; cid < ARRAY_SIZE(s->wms_ind); cid++) {
        if (s->wms_ind[cid]) {
            QBuf q = { .n = 0 };
            uint8_t b[5];

            b[0] = mem;
            stl_le_p(b + 1, index);
            tlv(&q, 0x10, b, 5);                /* MT Message */
            tlv_u8(&q, 0x12, WMS_MODE_GW);      /* Message Mode */
            qmi_send(s, SVC_WMS, cid, 0, 0x0001, true, &q);
        }
    }
}

/* ... or the TPDU itself (a transfer route's), for them to acknowledge
 * unless @acked */
static void wms_transfer(RM520NState *s, const uint8_t *tpdu, int n,
                         bool acked)
{
    s->wms_tid++;
    for (int cid = 1; cid < ARRAY_SIZE(s->wms_ind); cid++) {
        if (s->wms_ind[cid]) {
            QBuf q = { .n = 0 };
            uint8_t b[8 + SMS_PDU_MAX];

            b[0] = acked;                       /* (0: acknowledge it) */
            stl_le_p(b + 1, s->wms_tid);
            b[5] = WMS_FORMAT_GW_PP;
            stw_le_p(b + 6, n);
            memcpy(b + 8, tpdu, n);
            tlv(&q, 0x11, b, 8 + n);            /* Transfer Route MT Message */
            tlv_u8(&q, 0x12, WMS_MODE_GW);
            qmi_send(s, SVC_WMS, cid, 0, 0x0001, true, &q);
        }
    }
    s->wms_unacked = acked ? 0 : s->wms_tid;
}

/* an SMS for the modem (the cell's air's: the SMSC that sends it, its
 * TPDU), as the module takes it */
static void wms_receive(RM520NState *s, const char *smsc,
                        const uint8_t *tpdu, int n)
{
    RmSmsStore *st = &s->sms;
    uint8_t pdu[SMS_PDU_MAX];
    SmsTpdu p;
    int k, mem, index, act, cls;

    if (!sms_parse(tpdu, n, false, &p)) {
        qemu_log("rm520n: SMS: not an SMS-DELIVER or STATUS-REPORT (%d "
                 "bytes): refused\n", n);
        return;
    }
    if (p.mti == 0 && p.pid == 0x40) {
        qemu_log("rm520n: SMS: Type 0 from %s: acknowledged, thrown away\n",
                 p.addr);
        return;
    }
    if (p.mti == 0 && p.pid == 0x7f && p.cls == 2) {
        qemu_log("rm520n: SMS: (U)SIM data download from %s: the SIM's\n",
                 p.addr);
        return;
    }
    if (p.mwi_discard) {
        qemu_log("rm520n: SMS: a message waiting indication from %s: "
                 "thrown away (\"discard message\")\n", p.addr);
        return;
    }
    k = sms_addr_bcd(smsc, true, pdu);
    if (k < 0) {
        k = sms_addr_bcd("", true, pdu);
    }
    if (k + n > SMS_PDU_MAX) {
        qemu_log("rm520n: SMS: from %s, too long: refused\n", p.addr);
        return;
    }
    memcpy(pdu + k, tpdu, n);
    if (at_to_te(s, pdu, k + n, &p)) {          /* (AT+CNMI's: not stored) */
        qemu_log("rm520n: SMS: from %s: given to the TE (+%s)\n", p.addr,
                 p.mti == 0 ? "CMT" : "CDS");
        return;
    }
    cls = p.mti == 0 ? p.cls : SMS_CLASS_NONE;  /* (a status report's) */
    act = st->route_action[cls];
    mem = st->route_storage[cls];
    if (act == SMS_TRANSFER || act == SMS_TRANSFER_ACK) {
        wms_transfer(s, tpdu, n, act == SMS_TRANSFER_ACK);
        qemu_log("rm520n: SMS: from %s: given to the host (a transfer "
                 "route)\n", p.addr);
        return;
    }
    if (act != SMS_STORE || mem >= SMS_MEMS) {
        qemu_log("rm520n: SMS: from %s: thrown away (its route's)\n",
                 p.addr);
        return;
    }
    index = sms_put(st, mem, sms_replaces(st, mem, &p), SMS_MT_UNREAD, pdu,
                    k + n);
    if (index < 0) {
        qemu_log("rm520n: SMS: from %s: the %s memory full, refused "
                 "(memory capacity exceeded)\n", p.addr, sms_mem_name[mem]);
        return;
    }
    sms_save(st);
    qemu_log("rm520n: SMS: from %s (%s), stored: %s %d\n", p.addr,
             p.mti == 2 ? "a status report" : sms_class_name[cls],
             sms_mem_name[mem], index);
    wms_told(s, mem, index);
    at_stored(s, mem, index, &p);
}

/* @raw (an SMSC's address, an SMS-SUBMIT or SMS-COMMAND) sent: to the
 * cell's air, its TP-MR in *mr. A QMI error if not */
static uint16_t wms_send(RM520NState *s, const uint8_t *raw, int n,
                         uint16_t *mr)
{
    g_autoptr(QDict) d = NULL;
    QDict *x;
    uint8_t out[SMS_PDU_MAX];
    char smsc[48], hex[2 * SMS_PDU_MAX + 1];
    GString *json;
    SmsTpdu p;
    int len, off;

    if (s->opmode != 0) {
        return QMI_ERR_DELIVERY_FAILURE;        /* (no network) */
    }
    len = sms_submit(&s->sms, raw, n, out, &p);
    if (len < 0) {
        return len == -2 ? QMI_ERR_SMSC_ADDR : QMI_ERR_ENCODING;
    }
    sms_save(&s->sms);                          /* (its TP-MR) */
    d = qdict_new();
    x = qdict_new();
    off = sms_tpdu_off(out, len);
    sms_addr_text(out, len, true, smsc, sizeof(smsc));
    for (int i = off; i < len; i++) {
        snprintf(hex + 2 * (i - off), 3, "%02X", out[i]);
    }
    qdict_put_str(x, "smsc", smsc);
    qdict_put_str(x, "tpdu", hex);
    qdict_put_str(x, "rat", s->cell.rat == RAT_NR ? "nr" : "lte");
    qdict_put(d, "sms", x);
    json = qobject_to_json(QOBJECT(d));
    g_string_append_c(json, '\n');
    air_write(s, json->str);
    g_string_free(json, true);
    qemu_log("rm520n: SMS: to %s (TP-MR %d), sent\n", p.addr, p.mr);
    *mr = p.mr;
    return QMI_ERR_NONE;
}

/* a message's place (@v, @len: its storage, its index): its memory and
 * index; a QMI error if it is none (with @held: or holds nothing) */
static uint16_t wms_slot(RM520NState *s, const uint8_t *v, int len,
                         int *mem, int *index, bool held)
{
    if (!v || len < 5) {
        return QMI_ERR_MISSING_ARG;
    }
    if (v[0] >= SMS_MEMS) {
        return QMI_ERR_INVALID_ARG;
    }
    if (ldl_le_p(v + 1) >= sms_slots(v[0])) {
        return QMI_ERR_INVALID_INDEX;
    }
    *mem = v[0];
    *index = ldl_le_p(v + 1);
    return held && !s->sms.mem[*mem][*index].len ? QMI_ERR_NO_ENTRY :
           QMI_ERR_NONE;
}

/* Raw Write: a message into @mem as the host gives it, one of the modem's
 * own (unsent) or one received (read) */
static uint16_t wms_write(RM520NState *s, int mem, const uint8_t *pdu,
                          int n, int *index)
{
    int off = sms_tpdu_off(pdu, n);
    SmsTpdu p;
    uint8_t tag;

    if (off > 0 && sms_parse(pdu + off, n - off, true, &p)) {
        tag = SMS_MO_UNSENT;
    } else if (off > 0 && sms_parse(pdu + off, n - off, false, &p)) {
        tag = SMS_MT_READ;
    } else {
        return QMI_ERR_ENCODING;
    }
    *index = sms_put(&s->sms, mem, -1, tag, pdu, n);
    if (*index < 0) {
        return QMI_ERR_STORAGE_FULL;
    }
    sms_save(&s->sms);
    qemu_log("rm520n: SMS: written: %s %d\n", sms_mem_name[mem], *index);
    return QMI_ERR_NONE;
}

static void qmi_wms(RM520NState *s, uint8_t cid, uint16_t tid, uint16_t msg,
                    const uint8_t *t, int n)
{
    static const uint8_t supported[] = {
        0x00, 0x01, 0x1e, 0x20, 0x21, 0x22, 0x23, 0x24, 0x30, 0x31, 0x32,
        0x33, 0x37, 0x42, 0x47, 0x4a,
    };
    RmSmsStore *st = &s->sms;
    QBuf q = { .n = 0 };
    uint16_t err = QMI_ERR_NONE, mr;
    const uint8_t *v, *m, *x;
    uint8_t b[4 + 5 * SMS_ME_SLOTS];
    int len, mlen, xlen, mem, index, count;

    switch (msg) {
    case 0x0000:                                /* Reset */
        s->wms_ind[cid] = false;
        break;
    case 0x0001:                                /* Set Event Report */
        v = tlv_find(t, n, 0x10, &len);         /* New MT Message Indicator */
        if (v && len >= 1) {
            s->wms_ind[cid] = v[0];
        }
        break;
    case 0x001e:                                /* Get Supported Messages */
        memset(b, 0, 12);
        stw_le_p(b, 10);
        for (int i = 0; i < ARRAY_SIZE(supported); i++) {
            b[2 + supported[i] / 8] |= 1 << supported[i] % 8;
        }
        tlv(&q, 0x10, b, 12);
        break;
    case 0x0020:                                /* Raw Send */
        v = tlv_find(t, n, 0x01, &len);         /* format, length, data */
        if (!v || len < 3 || lduw_le_p(v + 1) > len - 3) {
            err = QMI_ERR_MISSING_ARG;
        } else if (v[0] != WMS_FORMAT_GW_PP) {
            err = QMI_ERR_ENCODING;
        } else {
            err = wms_send(s, v + 3, lduw_le_p(v + 1), &mr);
            if (!err) {
                tlv_u16(&q, 0x01, mr);          /* Message ID */
            } else if (err == QMI_ERR_DELIVERY_FAILURE) {
                tlv_u8(&q, 0x13, 0);            /* (temporary) */
            }
        }
        break;
    case 0x0021:                                /* Raw Write */
        v = tlv_find(t, n, 0x01, &len);         /* storage, format, data */
        if (!v || len < 4 || lduw_le_p(v + 2) > len - 4) {
            err = QMI_ERR_MISSING_ARG;
        } else if (v[0] >= SMS_MEMS) {
            err = QMI_ERR_INVALID_ARG;
        } else if (v[1] != WMS_FORMAT_GW_PP) {
            err = QMI_ERR_ENCODING;
        } else if (!(err = wms_write(s, v[0], v + 4, lduw_le_p(v + 2),
                                     &index))) {
            tlv_u32(&q, 0x01, index);           /* Memory Index */
        }
        break;
    case 0x0022:                                /* Raw Read */
        v = tlv_find(t, n, 0x01, &len);         /* storage, index */
        m = tlv_find(t, n, 0x10, &mlen);        /* Message Mode */
        err = wms_slot(s, v, len, &mem, &index, true);
        if (!err && m && mlen >= 1 && m[0] == WMS_MODE_CDMA) {
            err = QMI_ERR_NO_ENTRY;             /* (no CDMA's here) */
        }
        if (!err) {
            RmSms *sm = &st->mem[mem][index];

            b[0] = sm->tag;
            b[1] = WMS_FORMAT_GW_PP;
            stw_le_p(b + 2, sm->len);
            memcpy(b + 4, sm->pdu, sm->len);
            tlv(&q, 0x01, b, 4 + sm->len);      /* Raw Message Data */
        }
        break;
    case 0x0023:                                /* Modify Tag */
        v = tlv_find(t, n, 0x01, &len);         /* storage, index, tag */
        err = wms_slot(s, v, v && len >= 6 ? len : 0, &mem, &index, true);
        if (!err && v[5] > SMS_MO_UNSENT) {
            err = QMI_ERR_INVALID_ARG;
        }
        if (!err) {
            st->mem[mem][index].tag = v[5];
            sms_save(st);
        }
        break;
    case 0x0024:                                /* Delete */
        v = tlv_find(t, n, 0x01, &len);         /* Memory Storage */
        x = tlv_find(t, n, 0x10, &xlen);        /* Memory Index */
        m = tlv_find(t, n, 0x11, &mlen);        /* Message Tag */
        if (!v || len < 1) {
            err = QMI_ERR_MISSING_ARG;
            break;
        }
        if (v[0] >= SMS_MEMS) {
            err = QMI_ERR_INVALID_ARG;
            break;
        }
        mem = v[0];
        v = tlv_find(t, n, 0x12, &len);         /* Message Mode */
        if (v && len >= 1 && v[0] == WMS_MODE_CDMA) {
            break;                              /* (no CDMA's here) */
        }
        if (x && xlen >= 4 && ldl_le_p(x) >= sms_slots(mem)) {
            err = QMI_ERR_INVALID_INDEX;
            break;
        }
        count = 0;
        for (int i = 0; i < sms_slots(mem); i++) {
            RmSms *sm = &st->mem[mem][i];

            if (sm->len && (!x || xlen < 4 || ldl_le_p(x) == i) &&
                (!m || mlen < 1 || sm->tag == m[0])) {
                sms_drop(st, mem, i);
                count++;
            }
        }
        sms_save(st);
        qemu_log("rm520n: SMS: %d deleted from %s\n", count,
                 sms_mem_name[mem]);
        break;
    case 0x0030:                                /* Get Message Protocol */
        tlv_u8(&q, 0x01, 1);                    /* (3GPP's: WCDMA) */
        break;
    case 0x0031:                                /* List Messages */
        v = tlv_find(t, n, 0x01, &len);         /* Storage Type */
        x = tlv_find(t, n, 0x11, &xlen);        /* Message Tag */
        m = tlv_find(t, n, 0x12, &mlen);        /* Message Mode */
        if (!v || len < 1) {
            err = QMI_ERR_MISSING_ARG;
            break;
        }
        if (v[0] >= SMS_MEMS) {
            err = QMI_ERR_INVALID_ARG;
            break;
        }
        count = 0;
        for (int i = 0; i < sms_slots(v[0]) &&
             !(m && mlen >= 1 && m[0] == WMS_MODE_CDMA); i++) {
            RmSms *sm = &st->mem[v[0]][i];

            if (sm->len && (!x || xlen < 1 || sm->tag == x[0])) {
                stl_le_p(b + 4 + 5 * count, i);
                b[4 + 5 * count + 4] = sm->tag;
                count++;
            }
        }
        stl_le_p(b, count);
        tlv(&q, 0x01, b, 4 + 5 * count);        /* Message List */
        break;
    case 0x0032:                                /* Set Routes */
        v = tlv_find(t, n, 0x01, &len);         /* Route List */
        if (!v || len < 2 || len < 2 + 4 * lduw_le_p(v)) {
            err = QMI_ERR_MISSING_ARG;
            break;
        }
        count = lduw_le_p(v);
        for (int i = 0; i < count; i++) {
            const uint8_t *r = v + 2 + 4 * i;   /* type, class, where, what */

            if (r[0] || r[1] >= SMS_CLASSES || r[3] > SMS_TRANSFER_ACK ||
                (r[3] == SMS_STORE && r[2] >= SMS_MEMS)) {
                err = QMI_ERR_INVALID_ARG;
            }
        }
        if (err) {
            break;
        }
        index = mem = 0;                        /* (class 1's, none's set) */
        for (int i = 0; i < count; i++) {
            const uint8_t *r = v + 2 + 4 * i;

            st->route_storage[r[1]] = r[3] == SMS_STORE ? r[2] :
                                      SMS_STORAGE_NONE;
            st->route_action[r[1]] = r[3];
            index |= r[1] == 1;
            mem |= r[1] == SMS_CLASS_NONE;
        }
        if (index && !mem) {                    /* (no class's as class 1's,
                                                   unless told: assumed) */
            st->route_storage[SMS_CLASS_NONE] = st->route_storage[1];
            st->route_action[SMS_CLASS_NONE] = st->route_action[1];
        }
        x = tlv_find(t, n, 0x10, &xlen);        /* Transfer Status Report */
        st->report_to_client = x && xlen >= 1 && x[0] == 1;
        sms_save(st);
        break;
    case 0x0033:                                /* Get Routes */
        stw_le_p(b, SMS_CLASSES);
        for (int c = 0; c < SMS_CLASSES; c++) {
            b[2 + 4 * c] = 0;                   /* point to point */
            b[3 + 4 * c] = c;
            b[4 + 4 * c] = st->route_storage[c];
            b[5 + 4 * c] = st->route_action[c];
        }
        tlv(&q, 0x01, b, 2 + 4 * SMS_CLASSES);
        if (st->report_to_client) {
            tlv_u8(&q, 0x10, 1);
        }
        break;
    case 0x0037:                                /* Send Ack */
        v = tlv_find(t, n, 0x01, &len);         /* transaction, protocol,
                                                   success */
        if (!v || len < 6) {
            err = QMI_ERR_MISSING_ARG;
        } else if (!s->wms_unacked || ldl_le_p(v) != s->wms_unacked) {
            err = QMI_ERR_INVALID_TID;
        } else {
            s->wms_unacked = 0;
            qemu_log("rm520n: SMS: the host's acknowledgement: %s\n",
                     v[5] ? "RP-ACK" : "RP-ERROR");
        }
        break;
    case 0x0042:                                /* Send From Memory Storage */
        v = tlv_find(t, n, 0x01, &len);         /* storage, index, mode */
        err = wms_slot(s, v, v && len >= 6 ? len : 0, &mem, &index, true);
        if (!err && (v[5] == WMS_MODE_CDMA ||
                     st->mem[mem][index].tag < SMS_MO_SENT)) {
            err = QMI_ERR_INVALID_ARG;          /* (not one to send) */
        }
        if (!err) {
            RmSms *sm = &st->mem[mem][index];

            err = wms_send(s, sm->pdu, sm->len, &mr);
            if (!err) {
                sm->tag = SMS_MO_SENT;
                sms_save(st);
                tlv_u16(&q, 0x10, mr);          /* Message ID */
            } else if (err == QMI_ERR_DELIVERY_FAILURE) {
                tlv_u8(&q, 0x14, 0);            /* (temporary) */
            }
        }
        break;
    case 0x0047:                                /* Indication Register */
        break;
    case 0x004a:                /* Get Transport Network Registration Status */
        tlv_u8(&q, 0x10, s->opmode == 0 ? 4 : 0);   /* full service, none */
        break;
    default:
        err = QMI_ERR_INVALID_CMD;
        break;
    }
    qmi_answer(s, SVC_WMS, cid, tid, msg, err, &q);
}

/* a QMUX frame from the host */
static void qmi_rx(RM520NState *s, const uint8_t *b, int n)
{
    uint8_t svc, cid;
    uint16_t tid, msg;
    int len, tn;

    if (n < 6 || b[0] != 0x01) {
        return;
    }
    len = MIN(lduw_le_p(b + 1) + 1, n);
    svc = b[4];
    cid = b[5];
    if (svc == SVC_CTL) {
        if (len < 12) {
            return;
        }
        tid = b[7];
        msg = lduw_le_p(b + 8);
        tn = MIN(lduw_le_p(b + 10), len - 12);
        qmi_ctl(s, tid, msg, b + 12, tn);
        return;
    }
    if (len < 13) {
        return;
    }
    tid = lduw_le_p(b + 7);
    msg = lduw_le_p(b + 9);
    tn = MIN(lduw_le_p(b + 11), len - 13);
    switch (svc) {
    case SVC_DMS:
        qmi_dms(s, cid, tid, msg, b + 13, tn);
        break;
    case SVC_WDA:
        qmi_wda(s, cid, tid, msg, b + 13, tn);
        break;
    case SVC_UIM:
        qmi_uim(s, cid, tid, msg, b + 13, tn);
        break;
    case SVC_NAS:
        qmi_nas(s, cid, tid, msg, b + 13, tn);
        break;
    case SVC_WDS:
        qmi_wds(s, cid, tid, msg, b + 13, tn);
        break;
    case SVC_WMS:
        qmi_wms(s, cid, tid, msg, b + 13, tn);
        break;
    default:
        qmi_answer(s, svc, cid, tid, msg, QMI_ERR_INVALID_CMD, NULL);
        break;
    }
}

/* --------------------------------------------------- its serial ports */

/*
 * Its serial ports, as Linux's option driver has them: ttyUSB0, DIAG (its
 * own section, below); ttyUSB1, the GNSS receiver's NMEA; ttyUSB2 and 3,
 * AT commands. Bytes for the host wait on
 * each port's bulk IN endpoint (16 KiB at most: a port nobody reads loses
 * the oldest).
 *
 * The AT ports take Quectel's commands as ModemManager and an app use them,
 * their answers the QMI side's: who it is (ATI, +CGMI, +CGMM, +CGMR,
 * +QGMR, +CGSN, +CIMI, +QCCID), the SIM (+CPIN, +QSIMSTAT, +QSIMDET), the
 * network (+CSQ, +CREG/+CGREG/+CEREG/+C5GREG, +COPS, +QNWINFO, +QSPN,
 * +QENG="servingcell", +QRSRP, +QRSRQ, +QSINR), the radio (+CFUN, as DMS's
 * operating mode; +QCFG="airplanecontrol", W_DISABLE1#'s, its URC
 * +QIND: airplanestatus), the PDP context (+CGDCONT, +CGACT, +CGPADDR), the
 * clock (+CCLK, +CTZU), the module's temperatures (+QTEMP), GNSS (+QGPS,
 * +QGPSEND, +QGPSLOC, +QGPSCFG, +QGPSXTRA), and SMS (27.005's: below);
 * echo as typed until ATE0, ERROR or +CME ERROR (+CMEE) for the rest, each
 * logged.
 *
 * GNSS, started (+QGPS=1, as ModemManager's gps-unmanaged does), sends
 * $GPGGA, $GPRMC, $GPVTG and $GPGSA once a second, as the RM520N does
 * (GPS only, no GSV); no fix for its first 8 s, then one at "gnss" (LAT,LON
 * and ALT: the Royal Observatory at Greenwich unless told), eight
 * satellites. W_DISABLE2# low stops it, as on the module.
 */
enum { TTY_NMEA, TTY_AT1, TTY_AT2 };
#define TTY_MAX         16384
#define GNSS_TTFF_NS    (8 * NANOSECONDS_PER_SECOND)

static int tty_ep(int port)
{
    return port == TTY_NMEA ? EP_NMEA : port == TTY_AT1 ? EP_AT1_IN :
           EP_AT2_IN;
}

static void tty_out(RM520NState *s, int port, const char *str)
{
    GByteArray *t = s->tty[port];

    g_byte_array_append(t, (const uint8_t *)str, strlen(str));
    if (t->len > TTY_MAX) {
        g_byte_array_remove_range(t, 0, t->len - TTY_MAX);
    }
    usb_wakeup(usb_ep_get(USB_DEVICE(s), USB_TOKEN_IN, tty_ep(port)), 0);
}

/* an unsolicited result, on the first AT port (Quectel's "usbat") */
static void at_urc(RM520NState *s, const char *urc)
{
    g_autofree char *line = g_strdup_printf("\r\n%s\r\n", urc);

    tty_out(s, TTY_AT1, line);
}

static void G_GNUC_PRINTF(3, 4) at_info(RM520NState *s, int port,
                                       const char *fmt, ...)
{
    va_list ap;
    g_autofree char *line = NULL;
    g_autofree char *framed = NULL;

    va_start(ap, fmt);
    line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    framed = g_strdup_printf("\r\n%s\r\n", line);
    tty_out(s, port, framed);
}

/*
 * SMS over AT (TS 27.005, as the RM520N's AT manual has it), the same
 * memories and settings as WMS's (one module): the message service
 * (+CSMS); PDU or text mode (+CMGF), text mode's character set (+CSCS:
 * "GSM", "IRA", "UCS2", converted as the manual's tables have it), its
 * parameters (+CSMP) and how much its answers show (+CSDH); the SMSC
 * (+CSCA); the memories (+CPMS: "SM", "ME", "MT" the same as "ME"; mem3 is
 * where WMS's routes store); listing, reading (an unread message read
 * from then on), deleting and writing messages (+CMGL, +CMGR, +CMGD,
 * +CMGW); sending (+CMGS, +CMSS: after the "> " prompt the PDU or the text
 * to Ctrl-Z, ESC to cancel); how new messages are told (+CNMI: +CMTI for
 * one stored, +CMT for one given to the TE instead, which +CNMA
 * acknowledges under +CSMS=1; +CDS, +CDSI for status reports). What
 * +CPMS, +CSCA and +CNMI set is kept, as the manual says ("saved
 * automatically"); the rest starts again with the module. Not modelled:
 * cell broadcast (+CSCB taken, nothing sent), "SR" (status reports kept
 * as other messages), +CNMI's buffering (<mode>, <bfr>: the URCs go out at
 * once). Its +CNMI starts at 2,1,0,0,0 (assumed: the manual gives none).
 */
enum { AT_SMS_NONE, AT_SMS_SEND, AT_SMS_WRITE };

static int at_hex(char c)
{
    return g_ascii_isxdigit(c) ? g_ascii_xdigit_value(c) : -1;
}

static const char *const at_stat_name[5] = {
    "REC UNREAD", "REC READ", "STO UNSENT", "STO SENT", "ALL",
};
static const char *const at_cscs_name[] = { "GSM", "IRA", "UCS2" };

/* a quoted <stat> of text mode's: its number (ALL 4), or -1 */
static int at_stat_of(const char *arg)
{
    for (int i = 0; i < ARRAY_SIZE(at_stat_name); i++) {
        g_autofree char *q = g_strdup_printf("\"%s\"", at_stat_name[i]);

        if (!g_ascii_strcasecmp(arg, q)) {
            return i;
        }
    }
    return -1;
}

/* 27.005's <stat> of a message's tag, and the tag of a <stat> */
static int at_stat(uint8_t tag)
{
    static const uint8_t stat[4] = { 1, 0, 3, 2 };

    return stat[tag & 3];
}

static uint8_t at_tag(int stat)
{
    static const uint8_t tag[4] = {
        SMS_MT_UNREAD, SMS_MT_READ, SMS_MO_UNSENT, SMS_MO_SENT,
    };

    return tag[stat & 3];
}

static int at_mem(const char *name)
{
    return !g_ascii_strcasecmp(name, "\"SM\"") ? SMS_SM :
           !g_ascii_strcasecmp(name, "\"ME\"") ||
           !g_ascii_strcasecmp(name, "\"MT\"") ? SMS_ME : -1;
}

/* where received messages are stored: mem3 (class 1's route's) */
static int at_mem3(RM520NState *s)
{
    return s->sms.route_storage[1] < SMS_MEMS ? s->sms.route_storage[1] :
           SMS_ME;
}

/* TP-SCTS (TS 23.040 9.2.3.11) as 27.005's time string */
static void at_scts(GString *g, const uint8_t *t)
{
    int d[7];
    int tz;

    for (int i = 0; i < 7; i++) {
        d[i] = (t[i] & 0xf) * 10 + (t[i] >> 4);
    }
    tz = (t[6] & 0x7) * 10 + (t[6] >> 4);
    g_string_append_printf(g, "\"%02d/%02d/%02d,%02d:%02d:%02d%c%02d\"",
                           d[0], d[1], d[2], d[3], d[4], d[5],
                           t[6] & 0x8 ? '-' : '+', tz);
}

/* a quoted string of the TE's character set */
static void at_quoted(RM520NState *s, GString *g, const char *str)
{
    g_string_append_c(g, '"');
    sms_te_str(g, str, s->cscs);
    g_string_append_c(g, '"');
}

/* a message's user data in text mode: its text (GSM 7-bit, no header) in
 * the TE's character set, else its octets in hex; its length (characters,
 * or octets) */
static int at_text_data(RM520NState *s, GString *g, const uint8_t *t,
                        int n, const SmsTpdu *p)
{
    if (p->alphabet == SMS_GSM7 && !p->udhi) {
        uint8_t sept[160];
        int k = sms_gsm7_unpack(t + p->ud, n - p->ud, 0, p->udl, sept);

        sms_te_text(g, sept, k, s->cscs);
        return k;
    }
    for (int i = 0; i < (p->alphabet == SMS_GSM7 ? (p->udl * 7 + 7) / 8 :
                         p->udl); i++) {
        g_string_append_printf(g, "%02X", t[p->ud + i]);
    }
    return p->alphabet == SMS_GSM7 ? (p->udl * 7 + 7) / 8 : p->udl;
}

/*
 * A stored message as +CMGL (@index >= 0) or +CMGR (@index < 0) gives it,
 * by +CMGF and +CSDH: its line, then its PDU or text
 */
static void at_show(RM520NState *s, GString *g, int index, const RmSms *m)
{
    const char *head = index >= 0 ? "+CMGL: " : "+CMGR: ";
    int off = sms_tpdu_off(m->pdu, m->len), stat = at_stat(m->tag);
    const uint8_t *t = m->pdu + off;
    int n = m->len - off;
    char smsc[48];
    GString *data;
    SmsTpdu p;
    int len;

    g_string_append(g, head);
    if (index >= 0) {
        g_string_append_printf(g, "%d,", index);
    }
    if (!s->cmgf) {                             /* PDU mode */
        g_string_append_printf(g, "%d,,%d\r\n", stat, n);
        for (int i = 0; i < m->len; i++) {
            g_string_append_printf(g, "%02X", m->pdu[i]);
        }
        g_string_append(g, "\r\n");
        return;
    }
    g_string_append_printf(g, "\"%s\",", at_stat_name[stat]);
    if (!sms_parse(t, n, m->tag >= SMS_MO_SENT, &p)) {
        g_string_append(g, "\"\",\r\n\r\n");     /* (none we can read) */
        return;
    }
    sms_addr_text(m->pdu, m->len, true, smsc, sizeof(smsc));
    if (p.mti == 2 && m->tag < SMS_MO_SENT) {   /* a status report */
        g_string_append_printf(g, "%d,%d,", t[0], p.mr);
        at_quoted(s, g, p.addr);
        g_string_append_printf(g, ",%d,", p.addr_type);
        len = 2 + sms_addr_text(t + 2, n - 2, false, smsc, sizeof(smsc));
        at_scts(g, t + len);
        g_string_append_c(g, ',');
        at_scts(g, t + len + 7);
        g_string_append_printf(g, ",%d\r\n", t[len + 14]);
        return;
    }
    data = g_string_new(NULL);
    len = at_text_data(s, data, t, n, &p);
    at_quoted(s, g, p.addr);
    g_string_append_c(g, ',');                  /* (no <alpha>) */
    if (p.mti == 0) {                           /* SMS-DELIVER: its time */
        g_string_append_c(g, ',');
        at_scts(g, t + p.ud - 8);
    } else if (index >= 0) {
        g_string_append_c(g, ',');              /* (no <scts>) */
    }
    if (s->csdh) {
        if (index >= 0) {
            g_string_append_printf(g, ",%d,%d", p.addr_type, len);
        } else {
            g_string_append_printf(g, ",%d,%d,%d,%d,", p.addr_type, t[0],
                                   p.pid, p.dcs);
            if (p.mti == 1 && p.vp) {
                g_string_append_printf(g, "%d,", t[p.vp]);
            } else if (p.mti == 1) {
                g_string_append_c(g, ',');
            }
            at_quoted(s, g, smsc);
            g_string_append_printf(g, ",%d,%d", smsc[0] == '+' ? 145 : 129,
                                   len);
        }
    }
    g_string_append_printf(g, "\r\n%s\r\n", data->str);
    g_string_free(data, true);
}

/* an unsolicited result code (its text: framed) */
static void at_urc_g(RM520NState *s, GString *g)
{
    at_urc(s, g->str);
    g_string_free(g, true);
}

/*
 * A message for the modem, before WMS stores it: given to the TE instead
 * (+CNMI's <mt> 2, for any class but 2's; 3, for class 3's; <ds> 1, a
 * status report), as +CMT or +CDS. True if so
 */
static bool at_to_te(RM520NState *s, const uint8_t *pdu, int len,
                     const SmsTpdu *p)
{
    const uint8_t *cnmi = s->sms.cnmi;
    int off = sms_tpdu_off(pdu, len);
    GString *g;

    if (p->mti == 0 ? !((cnmi[1] == 2 && p->cls != 2) ||
                        (cnmi[1] == 3 && p->cls == 3)) : cnmi[3] != 1) {
        return false;
    }
    g = g_string_new(p->mti == 0 ? "+CMT: " : "+CDS: ");
    if (!s->cmgf) {
        g_string_append_printf(g, "%s%d\r\n", p->mti == 0 ? "," : "",
                               len - off);
        for (int i = 0; i < len; i++) {
            g_string_append_printf(g, "%02X", pdu[i]);
        }
    } else if (p->mti == 0) {
        const uint8_t *t = pdu + off;
        GString *data = g_string_new(NULL);
        int n = at_text_data(s, data, t, len - off, p);
        char smsc[48];

        sms_addr_text(pdu, len, true, smsc, sizeof(smsc));
        at_quoted(s, g, p->addr);
        g_string_append(g, ",,");
        at_scts(g, t + p->ud - 8);
        if (s->csdh) {
            g_string_append_printf(g, ",%d,%d,%d,%d,", p->addr_type, t[0],
                                   p->pid, p->dcs);
            at_quoted(s, g, smsc);
            g_string_append_printf(g, ",%d,%d", smsc[0] == '+' ? 145 : 129,
                                   n);
        }
        g_string_append_printf(g, "\r\n%s", data->str);
        g_string_free(data, true);
    } else {
        const uint8_t *t = pdu + off;
        char ra[48];
        int k = 2 + sms_addr_text(t + 2, len - off - 2, false, ra,
                                  sizeof(ra));

        g_string_append_printf(g, "%d,%d,", t[0], p->mr);
        at_quoted(s, g, ra);
        g_string_append_printf(g, ",%d,", p->addr_type);
        at_scts(g, t + k);
        g_string_append_c(g, ',');
        at_scts(g, t + k + 7);
        g_string_append_printf(g, ",%d", t[k + 14]);
    }
    s->cnma = p->mti == 0 && s->csms == 1;      /* (to acknowledge) */
    at_urc_g(s, g);
    return true;
}

/* ... and one stored: +CMTI (+CNMI's <mt> 1-3: those not given to the
 * TE), +CDSI (a status report, <ds> 2) */
static void at_stored(RM520NState *s, int mem, int index, const SmsTpdu *p)
{
    const uint8_t *cnmi = s->sms.cnmi;

    if (p->mti == 0 ? cnmi[1] >= 1 : cnmi[3] == 2) {
        g_autofree char *urc = g_strdup_printf(
            "%s: \"%s\",%d", p->mti == 0 ? "+CMTI" : "+CDSI",
            sms_mem_name[mem], index);

        at_urc(s, urc);
    }
}

/* a +CMS error for the command (at_line gives it) */
static bool at_cms(RM520NState *s, int err)
{
    s->at_cms = err;
    return false;
}

/* the PDU or text after the prompt, Ctrl-Z ending it: sent (+CMGS) or
 * written (+CMGW) */
static void at_sms_go(RM520NState *s, int port)
{
    int k = port - TTY_AT1;
    const char *in = s->at_text[k];
    int n = s->at_text_len[k];
    uint8_t raw[SMS_PDU_MAX], *t;
    g_autofree char *res = NULL;
    int len, err = -1, index;
    uint16_t mr, qerr;
    SmsTpdu p;

    if (!s->cmgf) {                             /* PDU mode: hex */
        if (n % 2 || n / 2 > SMS_PDU_MAX || n < 4) {
            err = 304;
            goto done;
        }
        for (int i = 0; i < n / 2; i++) {
            int hi = at_hex(in[2 * i]), lo = at_hex(in[2 * i + 1]);

            if (hi < 0 || lo < 0) {
                err = 304;
                goto done;
            }
            raw[i] = hi << 4 | lo;
        }
        len = n / 2;
        if (sms_tpdu_off(raw, len) < 0 ||
            len - sms_tpdu_off(raw, len) != s->at_pdu_len[k]) {
            err = 304;                          /* (its <length> not so) */
            goto done;
        }
    } else {                                    /* text mode: a SUBMIT */
        uint8_t ud[160];
        int dcs = s->csmp[3], vpf, a, udl;

        t = raw + 1;
        raw[0] = 0;                             /* (the module's SMSC) */
        t[0] = (s->csmp[0] & ~3) | 1;
        vpf = t[0] >> 3 & 3;
        t[1] = 0;                               /* (TP-MR: the module's) */
        a = sms_addr_bcd(s->at_da[k], false, t + 2);
        if (a < 0) {
            err = 305;
            goto done;
        }
        if (s->at_toda[k] >= 0) {
            t[3] = s->at_toda[k] | 0x80;
        }
        len = 2 + a;
        t[len++] = s->csmp[2];
        t[len++] = dcs;
        if (vpf == 2) {
            t[len++] = s->csmp[1];
        } else if (vpf) {
            t[0] &= ~0x18;                      /* (absolute, enhanced: not
                                                   kept here) */
        }
        if ((dcs >> 6 == 0 && (dcs & 0x0c) == 0) ||
            (dcs >> 4 == 0xf && !(dcs & 0x04)) || dcs >> 4 == 0xc ||
            dcs >> 4 == 0xd) {                  /* GSM 7-bit */
            udl = sms_te_septets(in, n, s->cscs, ud, 160);
            if (udl < 0) {
                err = 305;
                goto done;
            }
            t[len++] = udl;
            len += sms_gsm7_pack(ud, udl, 0, t + len);
        } else {                                /* 8-bit, UCS2: hex */
            if (n % 2 || n / 2 > 140) {
                err = 305;
                goto done;
            }
            t[len++] = n / 2;
            for (int i = 0; i < n / 2; i++) {
                int hi = at_hex(in[2 * i]), lo = at_hex(in[2 * i + 1]);

                if (hi < 0 || lo < 0) {
                    err = 305;
                    goto done;
                }
                t[len++] = hi << 4 | lo;
            }
        }
        len += 1;                               /* (with the SMSC's) */
    }
    if (s->at_prompt[k] == AT_SMS_SEND) {
        qerr = wms_send(s, raw, len, &mr);
        if (qerr) {
            err = qerr == QMI_ERR_DELIVERY_FAILURE ? 331 :
                  qerr == QMI_ERR_SMSC_ADDR ? 330 : s->cmgf ? 305 : 304;
            goto done;
        }
        res = g_strdup_printf("\r\n+CMGS: %d\r\n\r\nOK\r\n", mr);
    } else {
        int off = sms_tpdu_off(raw, len);
        bool mo = sms_parse(raw + off, len - off, true, &p);
        int stat = s->at_stat[k];

        if (!mo && !sms_parse(raw + off, len - off, false, &p)) {
            err = s->cmgf ? 305 : 304;
            goto done;
        }
        if (stat < 0) {
            stat = mo ? 2 : 1;                  /* (STO UNSENT, REC READ) */
        }
        index = sms_put(&s->sms, s->sms.cpms[1], -1, at_tag(stat), raw, len);
        if (index < 0) {
            err = 322;                          /* (memory full) */
            goto done;
        }
        sms_save(&s->sms);
        qemu_log("rm520n: SMS: written: %s %d\n",
                 sms_mem_name[s->sms.cpms[1]], index);
        res = g_strdup_printf("\r\n+CMGW: %d\r\n\r\nOK\r\n", index);
    }
done:
    s->at_prompt[k] = AT_SMS_NONE;
    if (err >= 0) {
        res = g_strdup_printf("\r\n+CMS ERROR: %d\r\n", err);
    }
    tty_out(s, port, res);
}

/* a byte the host typed after the prompt */
static void at_sms_rx(RM520NState *s, int port, char ch)
{
    int k = port - TTY_AT1;

    if (ch == 0x1b) {                           /* ESC: not sent */
        s->at_prompt[k] = AT_SMS_NONE;
        tty_out(s, port, "\r\nOK\r\n");
    } else if (ch == 0x1a) {                    /* Ctrl-Z: sent */
        at_sms_go(s, port);
    } else if (ch == '\r') {
        if (s->cmgf && s->at_text_len[k] < (int)sizeof(s->at_text[k])) {
            s->at_text[k][s->at_text_len[k]++] = '\n';  /* (a new line) */
            tty_out(s, port, "\r\n> ");
        }
    } else if (ch == 8 || ch == 127) {
        s->at_text_len[k] -= s->at_text_len[k] > 0;
    } else if (ch != '\n' &&
               s->at_text_len[k] < (int)sizeof(s->at_text[k])) {
        char e[2] = { ch, 0 };

        s->at_text[k][s->at_text_len[k]++] = ch;
        if (s->at_echo[k]) {
            tty_out(s, port, e);
        }
    }
}

/* a quoted argument (@arg, at a "), its text in @out (from the TE's
 * character set); where after it, or NULL */
static const char *at_arg_str(RM520NState *s, const char *arg, char *out,
                              int max)
{
    const char *end;
    g_autofree char *raw = NULL;

    if (*arg != '"' || !(end = strchr(arg + 1, '"'))) {
        return NULL;
    }
    raw = g_strndup(arg + 1, end - arg - 1);
    return sms_te_ascii(raw, s->cscs, out, max) ? end + 1 : NULL;
}

/* numbers after a command's =: how many, each -1 if left out ("1,,3") */
static int at_ints(const char *arg, int *v, int max)
{
    int n = 0;

    while (n < max) {
        char *end;

        v[n] = -1;
        if (g_ascii_isdigit(*arg)) {
            v[n] = strtol(arg, &end, 10);
            arg = end;
        }
        n++;
        if (*arg != ',') {
            break;
        }
        arg++;
    }
    return *arg ? -1 : n;
}

/*
 * An SMS command of 27.005's: 1 if it was one (its answer given; false
 * from it: at_line's error, +CMS's if at_cms set), else 0
 */
static int at_sms(RM520NState *s, int port, const char *cmd, bool *ok)
{
    RmSmsStore *st = &s->sms;
    int k = port - TTY_AT1, v[6], n, mem;
    const char *arg = NULL;
    GString *g;

    *ok = true;
#define AT(name)    (!g_ascii_strcasecmp(cmd, name))
#define ATP(name)   (!g_ascii_strncasecmp(cmd, name, strlen(name)) && \
                     (arg = cmd + strlen(name)))
    if (AT("+CSMS=?")) {
        at_info(s, port, "+CSMS: (0,1)");
    } else if (AT("+CSMS?")) {
        at_info(s, port, "+CSMS: %d,1,1,1", s->csms);
    } else if (ATP("+CSMS=")) {
        if (at_ints(arg, v, 1) != 1 || v[0] < 0 || v[0] > 1) {
            *ok = at_cms(s, 302);
        } else {
            s->csms = v[0];
            at_info(s, port, "+CSMS: 1,1,1");
        }
    } else if (AT("+CMGF=?")) {
        at_info(s, port, "+CMGF: (0,1)");
    } else if (AT("+CMGF?")) {
        at_info(s, port, "+CMGF: %d", s->cmgf);
    } else if (AT("+CMGF") || ATP("+CMGF=")) {
        n = AT("+CMGF") ? 1 : at_ints(arg, v, 1);
        if (AT("+CMGF")) {
            v[0] = 0;
        }
        if (n != 1 || v[0] < 0 || v[0] > 1) {
            *ok = false;
        } else {
            s->cmgf = v[0];
        }
    } else if (AT("+CSCS=?")) {
        at_info(s, port, "+CSCS: (\"GSM\",\"IRA\",\"UCS2\")");
    } else if (AT("+CSCS?")) {
        at_info(s, port, "+CSCS: \"%s\"", at_cscs_name[s->cscs]);
    } else if (ATP("+CSCS=")) {
        n = -1;
        for (int i = 0; i < ARRAY_SIZE(at_cscs_name); i++) {
            g_autofree char *q = g_strdup_printf("\"%s\"", at_cscs_name[i]);

            n = g_ascii_strcasecmp(arg, q) ? n : i;
        }
        if (n < 0) {
            *ok = false;
        } else {
            s->cscs = n;
        }
    } else if (AT("+CSCA=?")) {
        /* (OK) */
    } else if (AT("+CSCA?")) {
        g = g_string_new("+CSCA: ");
        at_quoted(s, g, st->smsc);
        g_string_append_printf(g, ",%d", st->smsc[0] == '+' ? 145 : 129);
        at_info(s, port, "%s", g->str);
        g_string_free(g, true);
    } else if (ATP("+CSCA=")) {
        char num[24];
        uint8_t b[12];

        arg = at_arg_str(s, arg, num, sizeof(num));
        if (!arg || (*arg && (*arg != ',' ||
                              at_ints(arg + 1, v, 1) != 1)) ||
            sms_addr_bcd(num, true, b) < 0) {
            *ok = false;
        } else {
            if (*arg && v[0] == 145 && num[0] != '+') {
                memmove(num + 1, num, sizeof(num) - 1);
                num[0] = '+';
                num[sizeof(num) - 1] = 0;
            }
            g_strlcpy(st->smsc, num, sizeof(st->smsc));
            sms_save(st);
        }
    } else if (AT("+CPMS=?")) {
        at_info(s, port, "+CPMS: (\"SM\",\"ME\",\"MT\"),(\"SM\",\"ME\","
                "\"MT\"),(\"SM\",\"ME\",\"MT\")");
    } else if (AT("+CPMS?")) {
        int m[3] = { st->cpms[0], st->cpms[1], at_mem3(s) };

        at_info(s, port, "+CPMS: \"%s\",%d,%d,\"%s\",%d,%d,\"%s\",%d,%d",
                sms_mem_name[m[0]], sms_count(st, m[0]), sms_slots(m[0]),
                sms_mem_name[m[1]], sms_count(st, m[1]), sms_slots(m[1]),
                sms_mem_name[m[2]], sms_count(st, m[2]), sms_slots(m[2]));
    } else if (ATP("+CPMS=")) {
        g_auto(GStrv) mems = g_strsplit(arg, ",", 4);
        int m[3] = { -1, -1, -1 };

        n = g_strv_length(mems);
        for (int i = 0; i < n && i < 3; i++) {
            m[i] = at_mem(mems[i]);
        }
        if (n < 1 || n > 3 || m[0] < 0 || (n > 1 && m[1] < 0) ||
            (n > 2 && m[2] < 0)) {
            *ok = at_cms(s, 302);
        } else {
            st->cpms[0] = m[0];
            st->cpms[1] = n > 1 ? m[1] : st->cpms[1];
            if (n > 2) {                        /* (mem3: WMS's routes) */
                for (int c = 0; c < SMS_CLASSES; c++) {
                    if (c != 2) {
                        st->route_storage[c] = m[2];
                        st->route_action[c] = SMS_STORE;
                    }
                }
            }
            sms_save(st);
            m[1] = st->cpms[1];
            m[2] = at_mem3(s);
            at_info(s, port, "+CPMS: %d,%d,%d,%d,%d,%d",
                    sms_count(st, m[0]), sms_slots(m[0]),
                    sms_count(st, m[1]), sms_slots(m[1]),
                    sms_count(st, m[2]), sms_slots(m[2]));
        }
    } else if (AT("+CMGL=?")) {
        at_info(s, port, s->cmgf ? "+CMGL: (\"REC UNREAD\",\"REC READ\","
                "\"STO UNSENT\",\"STO SENT\",\"ALL\")" : "+CMGL: (0-4)");
    } else if (AT("+CMGL") || ATP("+CMGL=")) {
        int stat = -1;

        if (AT("+CMGL")) {
            stat = 0;                           /* (REC UNREAD) */
        } else if (s->cmgf) {
            stat = at_stat_of(arg);
        } else if (at_ints(arg, v, 1) == 1 && v[0] >= 0 && v[0] <= 4) {
            stat = v[0];
        }
        if (stat < 0) {
            *ok = at_cms(s, s->cmgf ? 305 : 304);
            return 1;
        }
        mem = st->cpms[0];
        g = g_string_new(NULL);
        for (int i = 0; i < sms_slots(mem); i++) {
            RmSms *m = &st->mem[mem][i];

            if (m->len && (stat == 4 || at_stat(m->tag) == stat)) {
                at_show(s, g, i, m);
                if (m->tag == SMS_MT_UNREAD) {
                    m->tag = SMS_MT_READ;       /* (read now) */
                }
            }
        }
        if (g->len) {
            g_string_prepend(g, "\r\n");
            tty_out(s, port, g->str);
            sms_save(st);
        }
        g_string_free(g, true);
    } else if (ATP("+CMGR=")) {
        mem = st->cpms[0];
        if (at_ints(arg, v, 1) != 1 || v[0] < 0 || v[0] >= sms_slots(mem)) {
            *ok = at_cms(s, 321);
        } else if (st->mem[mem][v[0]].len) {    /* (an empty one: OK) */
            RmSms *m = &st->mem[mem][v[0]];

            g = g_string_new("\r\n");
            at_show(s, g, -1, m);
            tty_out(s, port, g->str);
            g_string_free(g, true);
            if (m->tag == SMS_MT_UNREAD) {
                m->tag = SMS_MT_READ;
                sms_save(st);
            }
        }
    } else if (AT("+CMGD=?")) {
        mem = st->cpms[0];
        g = g_string_new("+CMGD: (");
        for (int i = 0; i < sms_slots(mem); i++) {
            if (st->mem[mem][i].len) {
                g_string_append_printf(g, "%d,", i);
            }
        }
        if (g->str[g->len - 1] == ',') {
            g_string_truncate(g, g->len - 1);
        }
        g_string_append(g, "),(0-4)");
        at_info(s, port, "%s", g->str);
        g_string_free(g, true);
    } else if (ATP("+CMGD=")) {
        mem = st->cpms[0];
        n = at_ints(arg, v, 2);
        if (n < 1 || (n == 2 && (v[1] < 0 || v[1] > 4)) ||
            ((n == 1 || v[1] <= 0) &&
             (v[0] < 0 || v[0] >= sms_slots(mem)))) {
            *ok = at_cms(s, 321);
        } else {
            int flag = n == 2 ? v[1] : 0, count = 0;

            for (int i = 0; i < sms_slots(mem); i++) {
                RmSms *m = &st->mem[mem][i];

                if (m->len && (flag ? (flag == 4 || m->tag == SMS_MT_READ ||
                                       (flag >= 2 && m->tag == SMS_MO_SENT) ||
                                       (flag >= 3 &&
                                        m->tag == SMS_MO_UNSENT)) :
                               i == v[0])) {
                    sms_drop(st, mem, i);
                    count++;
                }
            }
            sms_save(st);
            qemu_log("rm520n: SMS: %d deleted from %s\n", count,
                     sms_mem_name[mem]);
        }
    } else if (AT("+CMGS=?") || AT("+CMGW=?") || AT("+CMSS=?") ||
               AT("+CMGR=?")) {
        /* (OK) */
    } else if (ATP("+CMGS=") || ATP("+CMGW=") || AT("+CMGW")) {
        bool send = cmd[4] == 'S' || cmd[4] == 's';

        s->at_toda[k] = -1;
        s->at_stat[k] = -1;
        s->at_da[k][0] = 0;
        if (AT("+CMGW")) {
            arg = "";
        }
        if (s->cmgf) {                          /* <da>[,<toda>[,<stat>]] */
            if (*arg) {
                arg = at_arg_str(s, arg, s->at_da[k], sizeof(s->at_da[k]));
                if (!arg) {
                    *ok = at_cms(s, 305);
                    return 1;
                }
            } else if (send) {
                *ok = at_cms(s, 305);
                return 1;
            }
            if (*arg == ',') {
                g_autofree char *rest = g_strdup(arg + 1);
                char *c = strchr(rest, ',');
                int i = 0;

                if (c) {
                    *c++ = 0;
                    i = at_stat_of(c);
                    if (i < 0 || i > 3 || send) {
                        *ok = at_cms(s, 305);
                        return 1;
                    }
                    s->at_stat[k] = i;
                }
                if (*rest && at_ints(rest, v, 1) == 1) {
                    s->at_toda[k] = v[0];
                } else if (*rest) {
                    *ok = at_cms(s, 305);
                    return 1;
                }
            }
        } else {                                /* <length>[,<stat>] */
            n = at_ints(arg, v, 2);
            if (n < 1 || v[0] < 1 || v[0] > 164 || (n == 2 && send) ||
                (n == 2 && (v[1] < 0 || v[1] > 3))) {
                *ok = at_cms(s, 304);
                return 1;
            }
            s->at_pdu_len[k] = v[0];
            s->at_stat[k] = n == 2 ? v[1] : -1;
        }
        s->at_text_len[k] = 0;
        s->at_prompt[k] = send ? AT_SMS_SEND : AT_SMS_WRITE;
    } else if (ATP("+CMSS=")) {
        char da[48] = "";
        uint8_t raw[SMS_PDU_MAX];
        uint16_t mr, qerr;
        int off, toda = -1;
        RmSms *m;

        mem = st->cpms[1];
        n = at_ints(arg, v, 1);
        if (n != 1) {                           /* <index>,<da>[,<toda>] */
            const char *c = strchr(arg, ',');

            if (!c || (v[0] = atoi(arg), c = at_arg_str(s, c + 1, da,
                                                        sizeof(da))) == NULL ||
                (*c && (*c != ',' || at_ints(c + 1, &toda, 1) != 1))) {
                *ok = at_cms(s, 305);
                return 1;
            }
        }
        if (v[0] < 0 || v[0] >= sms_slots(mem) || !st->mem[mem][v[0]].len) {
            *ok = at_cms(s, 321);
            return 1;
        }
        m = &st->mem[mem][v[0]];
        if (m->tag < SMS_MO_SENT) {
            *ok = at_cms(s, 302);               /* (a received one) */
            return 1;
        }
        memcpy(raw, m->pdu, m->len);
        n = m->len;
        off = sms_tpdu_off(raw, n);
        if (*da) {                              /* (its DA replaced) */
            uint8_t a[12];
            int was = (raw[off + 2] + 1) / 2 + 2, now;

            now = sms_addr_bcd(da, false, a);
            if (now < 0 || n - was + now > SMS_PDU_MAX) {
                *ok = at_cms(s, 305);
                return 1;
            }
            if (toda >= 0) {
                a[1] = toda | 0x80;
            }
            memmove(raw + off + 2 + now, raw + off + 2 + was,
                    n - off - 2 - was);
            memcpy(raw + off + 2, a, now);
            n += now - was;
        }
        qerr = wms_send(s, raw, n, &mr);
        if (qerr) {
            *ok = at_cms(s, qerr == QMI_ERR_DELIVERY_FAILURE ? 331 :
                            qerr == QMI_ERR_SMSC_ADDR ? 330 : 304);
            return 1;
        }
        m->tag = SMS_MO_SENT;
        sms_save(st);
        at_info(s, port, "+CMSS: %d", mr);
    } else if (AT("+CNMI=?")) {
        at_info(s, port, "+CNMI: (0-2),(0-3),(0,2),(0-2),(0,1)");
    } else if (AT("+CNMI?")) {
        at_info(s, port, "+CNMI: %d,%d,%d,%d,%d", st->cnmi[0], st->cnmi[1],
                st->cnmi[2], st->cnmi[3], st->cnmi[4]);
    } else if (AT("+CNMI") || ATP("+CNMI=")) {
        static const int top[5] = { 2, 3, 2, 2, 1 };

        n = AT("+CNMI") ? 0 : at_ints(arg, v, 5);
        if (n < 0) {
            *ok = at_cms(s, 303);
            return 1;
        }
        for (int i = 0; i < n; i++) {
            if (v[i] > top[i] || (i == 2 && v[i] == 1)) {
                *ok = at_cms(s, 303);
                return 1;
            }
        }
        for (int i = 0; i < n; i++) {
            if (v[i] >= 0) {
                st->cnmi[i] = v[i];
            }
        }
        sms_save(st);
    } else if (AT("+CNMA=?")) {
        at_info(s, port, "+CNMA: (0-2)");
    } else if (AT("+CNMA") || ATP("+CNMA=")) {
        if (!s->cnma || s->csms != 1) {
            *ok = at_cms(s, 340);               /* (none expected) */
        } else {
            s->cnma = false;
        }
    } else if (AT("+CSDH=?")) {
        at_info(s, port, "+CSDH: (0,1)");
    } else if (AT("+CSDH?")) {
        at_info(s, port, "+CSDH: %d", s->csdh);
    } else if (AT("+CSDH") || ATP("+CSDH=")) {
        n = AT("+CSDH") ? 1 : at_ints(arg, v, 1);
        if (AT("+CSDH")) {
            v[0] = 0;
        }
        if (n != 1 || v[0] < 0 || v[0] > 1) {
            *ok = false;
        } else {
            s->csdh = v[0];
        }
    } else if (AT("+CSMP=?")) {
        /* (OK) */
    } else if (AT("+CSMP?")) {
        at_info(s, port, "+CSMP: %d,%d,%d,%d", s->csmp[0], s->csmp[1],
                s->csmp[2], s->csmp[3]);
    } else if (ATP("+CSMP=")) {
        n = at_ints(arg, v, 4);
        if (n < 1 || n > 4) {
            *ok = at_cms(s, 305);
            return 1;
        }
        for (int i = 0; i < n; i++) {
            if (v[i] > 255) {
                *ok = at_cms(s, 305);
                return 1;
            }
            if (v[i] >= 0) {
                s->csmp[i] = v[i];
            }
        }
    } else if (AT("+CMMS=?")) {
        at_info(s, port, "+CMMS: (0-2)");
    } else if (AT("+CMMS?")) {
        at_info(s, port, "+CMMS: %d", s->cmms);
    } else if (ATP("+CMMS=")) {
        if (at_ints(arg, v, 1) != 1 || v[0] < 0 || v[0] > 2) {
            *ok = at_cms(s, 303);
        } else {
            s->cmms = v[0];
        }
    } else if (AT("+CSCB=?")) {
        at_info(s, port, "+CSCB: (0,1)");
    } else if (AT("+CSCB?")) {
        at_info(s, port, "+CSCB: 0,\"\",\"\"");
    } else if (ATP("+CSCB=")) {
        /* (taken: no cell broadcast here) */
    } else {
        return 0;
    }
#undef AT
#undef ATP
    return 1;
}

/* a time of the host's clock (UTC): hhmmss and ddmmyy */
static void gnss_time(char *hms, char *dmy, size_t n)
{
    g_autoptr(GDateTime) t = g_date_time_new_now_utc();

    snprintf(hms, n, "%02d%02d%02d", g_date_time_get_hour(t),
             g_date_time_get_minute(t), g_date_time_get_second(t));
    snprintf(dmy, n, "%02d%02d%02d", g_date_time_get_day_of_month(t),
             g_date_time_get_month(t), g_date_time_get_year(t) % 100);
}

static bool gnss_fixed(RM520NState *s)
{
    return s->gnss && !s->gnss_blocked &&
           qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->gnss_since >=
           GNSS_TTFF_NS;
}

/* NMEA's ddmm.mmmmmm (or dddmm.mmmmmm) of @deg, and its hemisphere */
static void nmea_angle(char *out, size_t n, double deg, bool lon)
{
    double a = fabs(deg);
    int d = (int)a;

    snprintf(out, n, lon ? "%03d%09.6f,%c" : "%02d%09.6f,%c", d,
             (a - d) * 60, lon ? (deg < 0 ? 'W' : 'E') : (deg < 0 ? 'S' : 'N'));
}

/* a sentence, its checksum the XOR of what is between $ and * */
static void nmea(RM520NState *s, const char *body)
{
    uint8_t x = 0;
    g_autofree char *line = NULL;

    for (const char *c = body; *c; c++) {
        x ^= (uint8_t)*c;
    }
    line = g_strdup_printf("$%s*%02X\r\n", body, x);
    tty_out(s, TTY_NMEA, line);
}

static void nmea_tick(void *opaque)
{
    RM520NState *s = opaque;
    char hms[16], dmy[16], lat[32], lon[32];
    g_autofree char *gga = NULL;
    g_autofree char *rmc = NULL;

    if (!s->gnss || s->gnss_blocked) {
        return;
    }
    timer_mod(s->nmea, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              NANOSECONDS_PER_SECOND);
    if (!gnss_fixed(s)) {                       /* (as the module's, empty) */
        nmea(s, "GPGGA,,,,,,0,,,,,,,,");
        nmea(s, "GPRMC,,V,,,,,,,,,,N");
        nmea(s, "GPVTG,,T,,M,,N,,K,N");
        nmea(s, "GPGSA,A,1,,,,,,,,,,,,,,,");
        return;
    }
    gnss_time(hms, dmy, sizeof(hms));
    nmea_angle(lat, sizeof(lat), s->lat, false);
    nmea_angle(lon, sizeof(lon), s->lon, true);
    gga = g_strdup_printf("GPGGA,%s.00,%s,%s,1,08,0.9,%.1f,M,47.0,M,,", hms,
                          lat, lon, s->alt);
    nmea(s, gga);
    rmc = g_strdup_printf("GPRMC,%s.00,A,%s,%s,0.0,0.0,%s,,,A", hms, lat, lon,
                          dmy);
    nmea(s, rmc);
    nmea(s, "GPVTG,0.0,T,,M,0.0,N,0.0,K,A");
    nmea(s, "GPGSA,A,3,02,05,07,09,13,15,18,21,,,,,1.6,0.9,1.3");
}

static void gnss_start(RM520NState *s)
{
    s->gnss = true;
    s->gnss_since = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    timer_mod(s->nmea, s->gnss_since + NANOSECONDS_PER_SECOND);
}

/* W_DISABLE2#: low, GNSS off (the cellular radio keeps on) */
void rm520n_gnss_line(USBDevice *dev, bool high)
{
    RM520NState *s = RM520N(dev);

    if (s->gnss_blocked == !high) {
        return;
    }
    s->gnss_blocked = !high;
    if (s->gnss_blocked) {
        timer_del(s->nmea);
    } else if (s->gnss) {
        gnss_start(s);                          /* (a cold start again) */
    }
}

/* one command (after AT): false for an error, @cme its +CME code */
static bool at_command(RM520NState *s, int port, const char *cmd, int *cme)
{
    bool online = s->opmode == 0;
    const RM520NCell *c = &s->cell;
    int k = port - TTY_AT1;
    char hms[16], dmy[16], plmn[16];
    const char *arg;
    uint8_t was;
    bool sms_ok;

    *cme = -1;
    if (at_sms(s, port, cmd, &sms_ok)) {
        return sms_ok;
    }
    snprintf(plmn, sizeof(plmn), c->mnc_digits == 3 ? "%03u%03u" : "%03u%02u",
             c->mcc % 1000, c->mnc % 1000);
#define IS(name)    (!g_ascii_strcasecmp(cmd, name))
#define PREFIX(name) (!g_ascii_strncasecmp(cmd, name, strlen(name)))
    if (!*cmd || IS("Q0") || IS("V1") || IS("&C1") || IS("&D2") ||
        IS("Z") || IS("&F") || IS("X4") || IS("S0=0") || IS("&W")) {
        return true;
    }
    if (IS("E0") || IS("E1")) {
        s->at_echo[k] = cmd[1] == '1';
        return true;
    }
    if (IS("I")) {
        at_info(s, port, "Quectel\r\nRM520N-GL\r\nRevision: "
                "RM520NGLAAR03A07M4G");
        return true;
    }
    if (IS("+GMI") || IS("+CGMI")) {
        at_info(s, port, "Quectel");
    } else if (IS("+GMM") || IS("+CGMM")) {
        at_info(s, port, "RM520N-GL");
    } else if (IS("+GMR") || IS("+CGMR")) {
        at_info(s, port, "RM520NGLAAR03A07M4G");
    } else if (IS("+QGMR") || IS("+QGMR?")) {
        at_info(s, port, "RM520NGLAAR03A07M4G_01.200.01.200");
    } else if (IS("+GSN") || IS("+CGSN") || IS("+CGSN=1")) {
        at_info(s, port, "866758040612340");
    } else if (IS("+CIMI")) {
        at_info(s, port, SIM_IMSI);
    } else if (IS("+QCCID") || IS("+ICCID") || IS("+CCID")) {
        at_info(s, port, "+QCCID: %s", SIM_ICCID);
    } else if (IS("+GCAP")) {
        at_info(s, port, "+GCAP: +CGSM");
    } else if (IS("+CPIN?")) {
        at_info(s, port, "+CPIN: READY");
    } else if (IS("+QSIMSTAT?")) {
        at_info(s, port, "+QSIMSTAT: 1,1");
    } else if (IS("+QSIMDET?")) {
        at_info(s, port, "+QSIMDET: 1,0");
    } else if (IS("+QCFG=\"airplanecontrol\"")) {
        at_info(s, port, "+QCFG: \"airplanecontrol\",%d,%d", s->airplane_ctl,
                rm_pin_held(s));
    } else if (PREFIX("+QCFG=\"airplanecontrol\",")) {
        arg = cmd + strlen("+QCFG=\"airplanecontrol\",");
        if (arg[0] < '0' || arg[0] > '2' || arg[1]) {
            return false;
        }
        was = s->opmode;
        s->airplane_ctl = arg[0] - '0';
        if (rm_pin_held(s) && s->opmode == 0) {  /* (the pin low already) */
            at_urc(s, "+QIND: airplanestatus,1");
            s->opmode = 1;
            rm_mode_changed(s, was);
        }
    } else if (PREFIX("+QSIMSTAT=") || PREFIX("+QSIMDET=") ||
               PREFIX("+CREG=") || PREFIX("+CGREG=") || PREFIX("+CEREG=") ||
               PREFIX("+C5GREG=") || PREFIX("+QURCCFG=") || PREFIX("+QCFG=") ||
               PREFIX("+QNWPREFCFG=") || PREFIX("+CGEREP=") ||
               PREFIX("+CTZR=") || PREFIX("+CGDCONT=") ||
               PREFIX("+QINDCFG=")) {
        return true;                            /* (taken, not kept) */
    } else if (PREFIX("+CMEE=")) {
        s->cmee = atoi(cmd + 6);
    } else if (IS("+CMEE?")) {
        at_info(s, port, "+CMEE: %d", s->cmee);
    } else if (IS("+CSCS?")) {
        at_info(s, port, "+CSCS: \"IRA\"");
    } else if (IS("+CFUN?")) {
        at_info(s, port, "+CFUN: %d", online ? 1 : 4);
    } else if (PREFIX("+CFUN=")) {
        arg = cmd + 6;
        if (*arg != '0' && *arg != '1' && *arg != '4') {
            return false;
        }
        if (*arg == '1' && rm_pin_held(s)) {
            *cme = 3;                           /* (the pin holds it: "not
                                                   allowed") */
            return false;
        }
        was = s->opmode;
        s->opmode = *arg == '1' ? 0 : 1;        /* (DMS's: online, low power) */
        rm_mode_changed(s, was);
    } else if (IS("+CSQ")) {
        at_info(s, port, "+CSQ: %d,99", online ?
                MAX(MIN((c->rssi + 113) / 2, 31), 0) : 99);
    } else if (IS("+CREG?") || IS("+CGREG?") || IS("+CEREG?") ||
               IS("+C5GREG?")) {
        g_autofree char *name = g_strndup(cmd, strlen(cmd) - 1);
        bool nr = c->rat == RAT_NR;

        /* (5GS's on NR alone; EPS's on LTE, CS's and GPRS's with it) */
        at_info(s, port, "%s: 0,%d", name,
                online && (IS("+C5GREG?") ? nr : !nr) ? 1 : 0);
    } else if (IS("+COPS?")) {
        if (online) {
            at_info(s, port, "+COPS: 0,0,\"%s\",%d", c->name,  /* (NR on 5GC,
                                                   E-UTRA-NR, E-UTRAN) */
                    c->rat == RAT_NR ? 11 : c->nr_arfcn ? 13 : 7);
        } else {
            at_info(s, port, "+COPS: 0");
        }
    } else if (IS("+COPS=?")) {
        at_info(s, port, "+COPS: (2,\"%s\",\"%s\",\"%s\",13),,"
                "(0,1,2,3,4),(0,1,2)", c->name, c->name, plmn);
    } else if (PREFIX("+COPS=")) {
        return true;
    } else if (IS("+QNWINFO")) {
        if (online && c->rat == RAT_NR) {
            int band = nr_band(c->nr_arfcn);

            at_info(s, port, "+QNWINFO: \"%s NR5G\",\"%s\",\"NR5G BAND %d\","
                    "%u", nr_tdd(band) ? "TDD" : "FDD", plmn, band,
                    c->nr_arfcn);
        } else if (online) {
            at_info(s, port, "+QNWINFO: \"FDD LTE\",\"%s\",\"LTE BAND %d\",%u",
                    plmn, lte_band(c->earfcn), c->earfcn);
        } else {
            at_info(s, port, "+QNWINFO: No Service");
        }
    } else if (IS("+QSPN")) {
        at_info(s, port, "+QSPN: \"%s\",\"%s\",\"\",0,\"%s\"", c->name,
                c->name, plmn);
    } else if (IS("+QENG=\"SERVINGCELL\"")) {
        g_autofree char *nr = NULL;

        if (!online) {
            at_info(s, port, "+QENG: \"servingcell\",\"SEARCH\"");
            return true;
        }
        if (c->rat == RAT_NR) {                 /* (its bandwidth's code 12:
                                                   100 MHz; 30 kHz) */
            int band = nr_band(c->nr_arfcn);

            at_info(s, port, "+QENG: \"servingcell\",\"%s\",\"NR5G-SA\","
                    "\"%s\",%03u,%0*u,%" PRIX64 ",%u,%X,%u,%d,12,%d,%d,%d,1,-",
                    s->connected ? "CONNECT" : "NOCONN",
                    nr_tdd(band) ? "TDD" : "FDD", c->mcc, c->mnc_digits,
                    c->mnc, c->nci, c->pci, c->tac, c->nr_arfcn, band,
                    c->nr_rsrp, c->nr_rsrq, c->nr_snr);
            return true;
        }
        if (c->nr_arfcn) {
            nr = g_strdup_printf("\r\n+QENG: \"NR5G-NSA\",%03u,%0*u,501,%d,%d,"
                                 "%d,%u,78,12,1", c->mcc, c->mnc_digits,
                                 c->mnc, c->nr_rsrp, c->nr_snr, c->nr_rsrq,
                                 c->nr_arfcn);
        }
        at_info(s, port, "+QENG: \"servingcell\",\"%s\"\r\n"
                "+QENG: \"LTE\",\"FDD\",%03u,%0*u,%X,%u,%u,%d,5,5,%X,%d,%d,%d,"
                "%d,12,-,40%s", s->connected ? "CONNECT" : "NOCONN", c->mcc,
                c->mnc_digits, c->mnc, c->eci, c->pci, c->earfcn,
                lte_band(c->earfcn), c->tac, c->rsrp, c->rsrq, c->rssi,
                c->snr, nr ?: "");
    } else if (IS("+QRSRP") || IS("+QRSRQ") || IS("+QSINR")) {
        bool nr = c->rat == RAT_NR;             /* (its four antennas') */
        int v = IS("+QRSRP") ? (nr ? c->nr_rsrp : c->rsrp) :
                IS("+QRSRQ") ? (nr ? c->nr_rsrq : c->rsrq) :
                (nr ? c->nr_snr : c->snr);
        int d[3] = { -1, -3, -2 };

        if (IS("+QRSRQ")) {
            d[0] = 0;
            d[1] = d[2] = -1;
        } else if (IS("+QSINR")) {
            d[0] = d[2] = -1;
            d[1] = -2;
        }
        at_info(s, port, "%s: %d,%d,%d,%d,%s", IS("+QRSRP") ? "+QRSRP" :
                IS("+QRSRQ") ? "+QRSRQ" : "+QSINR", v, v + d[0], v + d[1],
                v + d[2], nr ? "NR5G" : "LTE");
    } else if (IS("+QTEMP")) {
        at_info(s, port, "+QTEMP:\"modem-lte-sub6-pa1\",\"38\"\r\n"
                "+QTEMP:\"modem-sdr0-pa0\",\"0\"\r\n"
                "+QTEMP:\"modem-mmw0\",\"-273\"\r\n"
                "+QTEMP:\"aoss-0-usr\",\"44\"\r\n"
                "+QTEMP:\"cpuss-0-usr\",\"45\"\r\n"
                "+QTEMP:\"mdmq6-0-usr\",\"45\"");
    } else if (IS("+CGDCONT?")) {
        at_info(s, port, "+CGDCONT: 1,\"IP\",\"internet\",\"0.0.0.0\",0,0,0,0");
    } else if (IS("+CGACT?")) {
        at_info(s, port, "+CGACT: 1,%d", s->connected ? 1 : 0);
    } else if (IS("+CGPADDR") || IS("+CGPADDR=1")) {
        uint32_t ip = s->connected ? be32_to_cpu(s->ip) : 0;

        at_info(s, port, "+CGPADDR: 1,\"%u.%u.%u.%u\"", ip >> 24,
                (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
    } else if (IS("+CCLK?")) {
        gnss_time(hms, dmy, sizeof(hms));
        at_info(s, port, "+CCLK: \"%.2s/%.2s/%.2s,%.2s:%.2s:%.2s+00\"",
                dmy + 4, dmy + 2, dmy, hms, hms + 2, hms + 4);
    } else if (IS("+QGPS?")) {
        at_info(s, port, "+QGPS: %d", s->gnss);
    } else if (IS("+QGPS=?")) {
        at_info(s, port, "+QGPS: (0-1),(1-3),(1-1000),(1-65535),(0-1)");
    } else if (PREFIX("+QGPS=")) {
        if (cmd[6] != '1') {
            return true;
        }
        if (s->gnss) {
            *cme = 504;                         /* (session ongoing) */
            return false;
        }
        gnss_start(s);
    } else if (IS("+QGPSEND")) {
        if (!s->gnss) {
            *cme = 505;                         /* (session not active) */
            return false;
        }
        s->gnss = false;
        timer_del(s->nmea);
    } else if (PREFIX("+QGPSLOC")) {
        if (!s->gnss) {
            *cme = 505;
            return false;
        }
        if (!gnss_fixed(s)) {
            *cme = 516;                         /* (not fixed now) */
            return false;
        }
        gnss_time(hms, dmy, sizeof(hms));
        at_info(s, port, "+QGPSLOC: %s.000,%.5f,%.5f,0.9,%.1f,3,0.00,0.0,0.0,"
                "%s,08", hms, s->lat, s->lon, s->alt, dmy);
    } else if (IS("+QGPSXTRA?")) {
        at_info(s, port, "+QGPSXTRA: 0");
    } else if (PREFIX("+QGPSXTRA=")) {         /* (assistance data: none to
                                                   fetch here, taken) */
        return true;
    } else if (IS("+CTZU=?")) {
        at_info(s, port, "+CTZU: (0,1)");
    } else if (IS("+CTZU?")) {
        at_info(s, port, "+CTZU: 1");
    } else if (PREFIX("+CTZU=")) {
        return true;
    } else if (IS("+QGPSCFG=\"OUTPORT\"")) {
        at_info(s, port, "+QGPSCFG: \"outport\",\"usbnmea\"");
    } else if (PREFIX("+QGPSCFG=")) {
        return true;
    } else {
        qemu_log("rm520n: AT%s: not supported\n", cmd);
        return false;
    }
#undef IS
#undef PREFIX
    return true;
}

/* a line from the host: AT, then its commands (basic ones, or extended
 * ones from a + to a ;), each answered; OK at the end, or the first error */
static void at_line(RM520NState *s, int port, char *line)
{
    char *c = line;
    bool quoted = false;
    int cme = -1, k = port - TTY_AT1;

    while (*c == ' ') {
        c++;
    }
    if (g_ascii_strncasecmp(c, "AT", 2)) {
        return;                                 /* (not a command) */
    }
    c += 2;
    for (char *q = c; *q; q++) {                /* (upper case outside
                                                   quotes) */
        if (*q == '"') {
            quoted = !quoted;
        } else if (!quoted) {
            *q = g_ascii_toupper(*q);
        }
    }
    while (*c) {
        char *end;

        if (*c == '+') {                        /* +NAME...: to a ; */
            end = strchr(c, ';');
            if (end) {
                *end++ = '\0';
            } else {
                end = c + strlen(c);
            }
        } else {                                /* a letter (or &x), digits */
            char save;

            end = c + 1 + (*c == '&');
            while (g_ascii_isdigit(*end) || *end == '=') {
                end++;
            }
            save = *end;
            *end = '\0';
            s->at_cms = -1;
            if (!at_command(s, port, c, &cme)) {
                goto error;
            }
            *end = save;
            c = end;
            continue;
        }
        s->at_cms = -1;
        if (!at_command(s, port, c, &cme)) {
            goto error;
        }
        if (s->at_prompt[k]) {                  /* (+CMGS, +CMGW: its PDU or
                                                   text next) */
            tty_out(s, port, "\r\n> ");
            return;
        }
        c = end;
    }
    tty_out(s, port, "\r\nOK\r\n");
    return;
error:
    if (s->at_cms >= 0) {
        g_autofree char *e = g_strdup_printf("\r\n+CMS ERROR: %d\r\n",
                                             s->at_cms);

        tty_out(s, port, e);
    } else if (s->cmee && cme >= 0) {
        g_autofree char *e = g_strdup_printf("\r\n+CME ERROR: %d\r\n", cme);

        tty_out(s, port, e);
    } else {
        tty_out(s, port, "\r\nERROR\r\n");
    }
}

/* what the host typed on an AT port, echoed while E1 */
static void at_rx(RM520NState *s, int port, const uint8_t *b, int n)
{
    int k = port - TTY_AT1;

    for (int i = 0; i < n; i++) {
        char ch = b[i];

        if (s->at_prompt[k]) {                  /* (after "> ") */
            at_sms_rx(s, port, ch);
            continue;
        }
        if (s->at_echo[k]) {
            char e[2] = { ch, 0 };

            tty_out(s, port, e);
        }
        if (ch == '\r' || ch == '\n') {
            if (s->at_len[k]) {
                s->at_line[k][s->at_len[k]] = '\0';
                s->at_len[k] = 0;
                at_line(s, port, s->at_line[k]);
            }
        } else if (ch == 8 || ch == 127) {
            s->at_len[k] -= s->at_len[k] > 0;
        } else if (s->at_len[k] < (int)sizeof(s->at_line[k]) - 1) {
            s->at_line[k][s->at_len[k]++] = ch;
        }
    }
}

/* --------------------------------------------------------------- DIAG */

/*
 * DIAG (ttyUSB0): Qualcomm's diagnostic protocol as the RM520N's firmware
 * speaks it on its interface 0 (what QXDM, Quectel's QLog, SCAT and QCSuper
 * read there): frames of a command code and its payload, their CRC-16/X-25
 * after them (little-endian), 0x7E and 0x7D escaped (0x7D, then the byte
 * XOR 0x20), a 0x7E after each. A request is answered with its own command
 * code, or with 0x13 (DIAG_BAD_CMD_F) and the request, as a command the
 * firmware does not take:
 *  - 0x00, its version (as ModemManager's libqcdm and SCAT read it); 0x7C,
 *    its build's ID (AT+CGMR's revision); 0x1D, its time;
 *  - 0x73, the log masks: each equipment ID's items (LTE's, 0xB, holds NR's
 *    too: 0xB800-0xB9FF), a mask set, got, all cleared;
 *  - 0x60, 0x81, 0x82, events and their mask, and 0x7D, F3 messages' masks
 *    (neither is ever sent);
 * and its log packets (0x10) go to the host for the codes whose bit is set:
 * what the cell's air brings (below), stamped with the modem's time (GPS
 * time in 1.25 ms ticks since 1980-01-06). A frame waits whole for the host
 * (DIAG_QUEUE_MAX of them: then the oldest is dropped).
 *
 * ModemManager does not open the port: its Quectel plugin has it as QCDM
 * (its udev rules' hint) but needs no QCDM, so lists it as ignored without
 * a byte sent (mm-port-probe.c's probe_qcdm). An app reads it as the
 * device's root, or its dialout group, as ttyUSB0's.
 */

#define DIAG_BAD_CMD    0x13

/* each equipment ID's log items, as its GET_LOG_RANGE gives them */
static const uint16_t log_items[LOG_EQUIP] = {
    [0x1] = 0x0847, [0x4] = 0x0ff7, [0x5] = 0x0ff7, [0x7] = 0x0b5e,
    [0xa] = 0x0392, [0xb] = 0x09ff, [0xd] = 0x0207,
};

static uint16_t crc_x25(const uint8_t *b, int n)
{
    uint16_t c = 0xffff;

    while (n--) {
        c ^= *b++;
        for (int i = 0; i < 8; i++) {
            c = c & 1 ? (c >> 1) ^ 0x8408 : c >> 1;
        }
    }
    return ~c;
}

/* a frame for the host: @p's @n bytes, their CRC, escaped, then 0x7E */
static void diag_send(RM520NState *s, const uint8_t *p, int n)
{
    GByteArray *f = g_byte_array_sized_new(n + n / 8 + 8);
    uint8_t crc[2], esc[2] = { 0x7d, 0 }, end = 0x7e;

    stw_le_p(crc, crc_x25(p, n));
    for (int i = 0; i < n + 2; i++) {
        uint8_t ch = i < n ? p[i] : crc[i - n];

        if (ch == 0x7e || ch == 0x7d) {
            esc[1] = ch ^ 0x20;
            g_byte_array_append(f, esc, 2);
        } else {
            g_byte_array_append(f, &ch, 1);
        }
    }
    g_byte_array_append(f, &end, 1);
    if (g_queue_get_length(&s->diag_q) >= DIAG_QUEUE_MAX) {
        /* (the oldest, unless the host has had some of it) */
        g_byte_array_unref(g_queue_pop_nth(&s->diag_q, s->diag_off ? 1 : 0));
    }
    g_queue_push_tail(&s->diag_q, f);
    usb_wakeup(usb_ep_get(USB_DEVICE(s), USB_TOKEN_IN, EP_DIAG), 0);
}

/* the modem's time, as DIAG gives it: GPS time (UTC and its 18 leap
 * seconds) in 1.25 ms ticks since 1980-01-06, then 1/32 chips of the tick
 * (40960 to the millisecond) */
static uint64_t diag_time(void)
{
    int64_t us = g_get_real_time() - (315964800LL - 18) * G_USEC_PER_SEC;

    return (uint64_t)(us / 1250) << 16 | ((us % 1250) * 40960 / 1000);
}

static bool diag_logging(RM520NState *s, uint16_t code)
{
    int e = code >> 12, i = code & 0xfff;

    return s->log_mask[e][i / 8] & 1 << (i % 8);
}

static bool diag_any_log(RM520NState *s)
{
    const uint8_t *m = &s->log_mask[0][0];

    for (int i = 0; i < sizeof(s->log_mask); i++) {
        if (m[i]) {
            return true;
        }
    }
    return false;
}

/* a log packet for the host, if its code's bit is set: DIAG_LOG_F, the
 * log's lengths (its 12-byte header and @body), its code, the time */
static void diag_log(RM520NState *s, uint16_t code, const uint8_t *body,
                     int n)
{
    g_autofree uint8_t *p = NULL;

    if (!diag_logging(s, code) || n > DIAG_FRAME_MAX - 16) {
        return;
    }
    p = g_malloc(16 + n);
    p[0] = 0x10;
    p[1] = 0;
    stw_le_p(p + 2, 12 + n);
    stw_le_p(p + 4, 12 + n);
    stw_le_p(p + 6, code);
    stq_le_p(p + 8, diag_time());
    memcpy(p + 16, body, n);
    diag_send(s, p, 16 + n);
    s->diag_logs++;
}

static void air_logging(RM520NState *s);

/* DIAG_LOG_CONFIG_F: its operation (0 all off, 1 each equipment ID's
 * items, 3 a mask set, 4 got), its status (0: done; 1: invalid) */
static void diag_log_config(RM520NState *s, const uint8_t *r, int n)
{
    uint8_t a[20 + LOG_ITEMS_MAX / 8] = { 0x73 };
    uint32_t op = n >= 8 ? ldl_le_p(r + 4) : ~0u;
    uint32_t e = n >= 12 ? ldl_le_p(r + 8) : LOG_EQUIP;
    uint32_t items;
    int k = 12;

    stl_le_p(a + 4, op);
    switch (op) {
    case 0:
        memset(s->log_mask, 0, sizeof(s->log_mask));
        air_logging(s);
        break;
    case 1:
        for (int i = 0; i < LOG_EQUIP; i++) {
            stl_le_p(a + 12 + 4 * i, log_items[i]);
        }
        k = 12 + 4 * LOG_EQUIP;
        break;
    case 3:
    case 4:
        if (e >= LOG_EQUIP || (op == 3 && n < 16)) {
            stl_le_p(a + 8, 1);
            break;
        }
        items = op == 3 ? MIN(ldl_le_p(r + 12), LOG_ITEMS_MAX) : log_items[e];
        if (op == 3) {
            memset(s->log_mask[e], 0, sizeof(s->log_mask[e]));
            memcpy(s->log_mask[e], r + 16, MIN((items + 7) / 8, n - 16));
            if (items % 8) {                    /* (no bits past its items) */
                s->log_mask[e][items / 8] &= (1 << (items % 8)) - 1;
            }
            air_logging(s);
        }
        stl_le_p(a + 12, e);
        stl_le_p(a + 16, items);
        memcpy(a + 20, s->log_mask[e], (items + 7) / 8);
        k = 20 + (items + 7) / 8;
        break;
    default:
        stl_le_p(a + 8, 1);
        break;
    }
    diag_send(s, a, k);
}

/* DIAG_EXT_MSG_CONFIG_F: F3 messages' masks (its status the other way:
 * 1, done). Its SSIDs' ranges, their build masks (all levels), their
 * masks (as set: none is ever sent) */
static void diag_msg_config(RM520NState *s, const uint8_t *r, int n)
{
    static const uint16_t ssid[][2] = {
        { 0, 130 }, { 500, 527 }, { 1000, 1012 }, { 2000, 2023 },
        { 3000, 3014 }, { 4000, 4016 }, { 4500, 4583 }, { 5000, 5045 },
        { 5500, 5531 }, { 6000, 6081 }, { 6500, 6521 }, { 7000, 7003 },
        { 7100, 7109 }, { 8000, 8013 }, { 9000, 9008 }, { 9500, 9509 },
    };
    uint8_t a[8 + 4 * 256] = { 0x7d, n >= 2 ? r[1] : 0 };
    uint16_t first = n >= 4 ? lduw_le_p(r + 2) : 0;
    uint16_t last = n >= 6 ? lduw_le_p(r + 4) : 0;
    int k = 8, cnt = last >= first ? MIN(last - first + 1, 256) : 0;

    switch (a[1]) {
    case 1:                                     /* the SSIDs' ranges */
        a[2] = 1;
        stl_le_p(a + 4, ARRAY_SIZE(ssid));
        for (int i = 0; i < ARRAY_SIZE(ssid); i++, k += 4) {
            stw_le_p(a + k, ssid[i][0]);
            stw_le_p(a + k + 2, ssid[i][1]);
        }
        break;
    case 2:                                     /* a range's build masks */
    case 3:                                     /* ... its masks */
        stw_le_p(a + 2, first);
        stw_le_p(a + 4, last);
        a[6] = 1;
        for (int i = 0; i < cnt; i++, k += 4) {
            stl_le_p(a + k, a[1] == 2 ? 0x1f : 0);
        }
        break;
    case 4:                                     /* a range's masks set */
        stw_le_p(a + 2, first);
        stw_le_p(a + 4, last);
        a[6] = 1;
        k = 8 + MIN(MAX(n - 8, 0), 4 * cnt);
        memcpy(a + 8, r + 8, k - 8);
        break;
    case 5:                                     /* all set */
        a[2] = 1;
        stl_le_p(a + 4, n >= 8 ? ldl_le_p(r + 4) : 0);
        break;
    default:
        k = 0;
        break;
    }
    if (!k) {
        a[0] = DIAG_BAD_CMD;
        memcpy(a + 1, r, MIN(n, 64));
        k = 1 + MIN(n, 64);
    }
    diag_send(s, a, k);
}

/* a request, its CRC checked and taken off */
static void diag_request(RM520NState *s, const uint8_t *r, int n)
{
    uint8_t a[300] = { r[0] };
    int k = 1;

    if (++s->diag_requests <= 32) {
        qemu_log("rm520n: DIAG: command 0x%02x, %d bytes\n", r[0], n);
    }
    switch (r[0]) {
    case 0x00:                                  /* DIAG_VERNO_F */
        memcpy(a + 1, "Jan 14 2025", 11);       /* (compiled: date, time; */
        memcpy(a + 12, "09:27:12", 8);
        memcpy(a + 20, "Jan 14 2025", 11);      /* released) */
        memcpy(a + 31, "09:27:12", 8);
        memcpy(a + 39, "SDX62   ", 8);          /* (its chip) */
        k = 55;                                 /* (scm, CAI, model, its
                                                   firmware's, slot cycle,
                                                   MSM: 0) */
        break;
    case 0x7c:                                  /* DIAG_EXT_BUILD_ID_F */
        stl_le_p(a + 4, 0x001b60e1);            /* (its hardware's version) */
        k = 12;
        k += sprintf((char *)a + k, "RM520NGLAAR03A07M4G") + 1;
        k += sprintf((char *)a + k, "RM520N-GL") + 1;
        break;
    case 0x1d:                                  /* DIAG_TS_F */
        stq_le_p(a + 1, diag_time());
        k = 9;
        break;
    case 0x60:                                  /* DIAG_EVENT_REPORT_F */
        s->events = n >= 2 && r[1];
        k = 3;
        break;
    case 0x73:
        diag_log_config(s, r, n);
        return;
    case 0x7d:
        diag_msg_config(s, r, n);
        return;
    case 0x81:                                  /* DIAG_EVENT_MASK_GET_F */
    case 0x82:                                  /* ... SET_F: */
        stw_le_p(a + 4, 2048);                  /* (2048 events, none sent) */
        k = 6 + 256;
        if (r[0] == 0x82 && n > 6) {
            memcpy(a + 6, r + 6, MIN(n - 6, 256));
        }
        break;
    default:
        a[0] = DIAG_BAD_CMD;
        memcpy(a + 1, r, MIN(n, (int)sizeof(a) - 1));
        k = 1 + MIN(n, (int)sizeof(a) - 1);
        break;
    }
    diag_send(s, a, k);
}

/* the host's bytes: frames, each to its 0x7E (a 0x7E alone: none) */
static void diag_rx(RM520NState *s, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t ch = b[i];
        int len = s->diag_in_len;

        if (ch == 0x7e) {
            if (len >= 3 && !s->diag_long &&
                crc_x25(s->diag_in, len - 2) ==
                lduw_le_p(s->diag_in + len - 2)) {
                diag_request(s, s->diag_in, len - 2);
            } else if (len) {
                qemu_log_mask(LOG_GUEST_ERROR, "rm520n: DIAG: a frame of %d "
                              "bytes dropped (its CRC, or too long)\n", len);
            }
            s->diag_in_len = 0;
            s->diag_esc = s->diag_long = false;
        } else if (ch == 0x7d) {
            s->diag_esc = true;
        } else if (len < DIAG_FRAME_MAX) {
            s->diag_in[s->diag_in_len++] = s->diag_esc ? ch ^ 0x20 : ch;
            s->diag_esc = false;
        } else {
            s->diag_long = true;
        }
    }
}

/* ------------------------------------------------------------ the air */

/*
 * The cell's air (its "air" chardev: scripts/cell_air.py at the other end):
 * JSON lines. From the air:
 *  - {"log": {"code": C, "body": HEX}}: a log packet of the modem's, sent
 *    to DIAG's host if C's bit is set (the air plays the network, and the
 *    modem's side of it: the RRC and NAS messages it hears and sends, its
 *    measurements, as the firmware logs them);
 *  - {"cell": {...}}: the cell it is on from now (rat: "lte" or "nr", NR's
 *    alone, 5G SA; mcc, mnc, mnc_digits, tac, eci, nci, pci, earfcn,
 *    nr_arfcn: on LTE 0 none, rssi, rsrq, rsrp, snr, nr_rsrp, nr_rsrq,
 *    nr_snr, name; each optional, the rest as they were), which QMI's and
 *    AT's answers give, and NAS's indications tell;
 *  - {"gnss": {"lat": D, "lon": D, "alt": D}}: where its GNSS receiver is
 *    from now (degrees, metres; alt optional): the device on a journey;
 *  - {"sms": {"smsc": NUMBER, "tpdu": HEX}}: an SMS for the modem (its
 *    RP-DATA's: the SMSC that sends it, an SMS-DELIVER or
 *    SMS-STATUS-REPORT), taken as WMS says, while the modem is on the
 *    network (its radio off, the network keeps it).
 * To the air: the modem's identities and whether DIAG's host logs anything,
 * as it connects ({"modem": {"imsi", "imei", "logging"}}), and that again
 * as the masks change ({"diag": {"logging"}}); each SMS it sends ({"sms":
 * {"smsc", "tpdu": its SMS-SUBMIT or SMS-COMMAND, "rat": "lte" or "nr"}}).
 */

static void air_write(RM520NState *s, const char *line)
{
    if (qemu_chr_fe_backend_connected(&s->air)) {
        qemu_chr_fe_write_all(&s->air, (const uint8_t *)line, strlen(line));
    }
}

static void air_logging(RM520NState *s)
{
    g_autofree char *line = g_strdup_printf("{\"diag\": {\"logging\": %s}}\n",
                                            diag_any_log(s) ? "true" :
                                            "false");

    air_write(s, line);
}

static void air_cell(RM520NState *s, QDict *d)
{
    RM520NCell *c = &s->cell;
    const char *name = qdict_get_try_str(d, "name");
    const char *rat = qdict_get_try_str(d, "rat");

#define CELL_INT(f) (c->f = qdict_get_try_int(d, #f, c->f))
    CELL_INT(mcc);
    CELL_INT(mnc);
    CELL_INT(mnc_digits);
    CELL_INT(tac);
    CELL_INT(eci);
    CELL_INT(nci);
    CELL_INT(pci);
    CELL_INT(earfcn);
    CELL_INT(nr_arfcn);
    CELL_INT(rssi);
    CELL_INT(rsrq);
    CELL_INT(rsrp);
    CELL_INT(snr);
    CELL_INT(nr_rsrp);
    CELL_INT(nr_rsrq);
    CELL_INT(nr_snr);
#undef CELL_INT
    c->mnc_digits = c->mnc_digits == 3 ? 3 : 2;
    if (name) {
        g_strlcpy(c->name, name, sizeof(c->name));
    }
    if (rat) {
        c->rat = !strcmp(rat, "nr") ? RAT_NR : RAT_LTE;
    }
    nas_indicate(s);
}

/* @key's value in @d, if it is a number */
static bool air_number(QDict *d, const char *key, double *v)
{
    QNum *n = qobject_to(QNum, qdict_get(d, key));

    if (!n) {
        return false;
    }
    *v = qnum_get_double(n);
    return true;
}

static void air_gnss(RM520NState *s, QDict *d)
{
    double lat, lon, alt;

    if (air_number(d, "lat", &lat) && air_number(d, "lon", &lon) &&
        fabs(lat) <= 90 && fabs(lon) <= 180) {
        s->lat = lat;
        s->lon = lon;
    }
    if (air_number(d, "alt", &alt)) {
        s->alt = alt;
    }
}

static void air_log(RM520NState *s, QDict *d)
{
    const char *hex = qdict_get_try_str(d, "body");
    int64_t code = qdict_get_try_int(d, "code", -1);
    int n = hex ? strlen(hex) / 2 : 0;
    g_autofree uint8_t *body = NULL;

    if (code < 0 || code > 0xffff || !hex || n > DIAG_FRAME_MAX - 16 ||
        s->opmode != 0) {
        return;                                 /* (its radio off: none) */
    }
    body = g_malloc(n + 1);
    for (int i = 0; i < n; i++) {
        unsigned v;

        if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
            return;
        }
        body[i] = v;
    }
    diag_log(s, code, body, n);
}

static void air_sms(RM520NState *s, QDict *d)
{
    const char *smsc = qdict_get_try_str(d, "smsc");
    const char *hex = qdict_get_try_str(d, "tpdu");
    uint8_t tpdu[SMS_PDU_MAX];
    int n = hex ? strlen(hex) / 2 : 0;

    if (!hex || strlen(hex) % 2 || n < 2 || n > 164) {
        return;
    }
    for (int i = 0; i < n; i++) {
        unsigned v;

        if (!g_ascii_isxdigit(hex[2 * i]) ||
            !g_ascii_isxdigit(hex[2 * i + 1]) ||
            sscanf(hex + 2 * i, "%2x", &v) != 1) {
            return;
        }
        tpdu[i] = v;
    }
    if (!USB_DEVICE(s)->attached || s->opmode != 0) {
        qemu_log("rm520n: SMS: not delivered: the modem off the network\n");
        return;
    }
    wms_receive(s, smsc ?: "", tpdu, n);
}

static int air_can_receive(void *opaque)
{
    return AIR_LINE_MAX;
}

static void air_receive(void *opaque, const uint8_t *buf, int size)
{
    RM520NState *s = opaque;

    for (int i = 0; i < size; i++) {
        QObject *o;
        QDict *d, *x;

        if (buf[i] != '\n') {
            if (s->air_len < AIR_LINE_MAX - 1) {
                s->air_line[s->air_len++] = buf[i];
            }
            continue;
        }
        s->air_line[s->air_len] = 0;
        s->air_len = 0;
        o = qobject_from_json(s->air_line, NULL);
        d = qobject_to(QDict, o);
        if (d && (x = qdict_get_qdict(d, "cell"))) {
            air_cell(s, x);
        }
        if (d && (x = qdict_get_qdict(d, "log"))) {
            air_log(s, x);
        }
        if (d && (x = qdict_get_qdict(d, "gnss"))) {
            air_gnss(s, x);
        }
        if (d && (x = qdict_get_qdict(d, "sms"))) {
            air_sms(s, x);
        }
        qobject_unref(o);
    }
}

static void air_event(void *opaque, QEMUChrEvent event)
{
    RM520NState *s = opaque;
    g_autofree char *line = NULL;

    if (event != CHR_EVENT_OPENED) {
        return;
    }
    s->air_len = 0;
    line = g_strdup_printf("{\"modem\": {\"imsi\": \"%s\", \"imei\": "
                           "\"866758040612340\", \"logging\": %s}}\n",
                           SIM_IMSI, diag_any_log(s) ? "true" : "false");
    air_write(s, line);
}

static void rm520n_cell_default(RM520NCell *c)
{
    *c = (RM520NCell) {
        .rat = RAT_LTE, .mcc = NET_MCC, .mnc = NET_MNC, .mnc_digits = 2,
        .tac = NET_TAC,
        .eci = NET_ECI, .earfcn = NET_EARFCN, .pci = NET_PCI,
        .nr_arfcn = NET_NR_ARFCN, .rssi = SIG_RSSI, .rsrq = SIG_RSRQ,
        .rsrp = SIG_RSRP, .snr = SIG_SNR, .nr_rsrp = SIG_NR_RSRP,
        .nr_rsrq = SIG_NR_RSRQ, .nr_snr = SIG_NR_SNR,
    };
    g_strlcpy(c->name, NET_NAME, sizeof(c->name));
}

static void rm520n_handle_control(USBDevice *dev, USBPacket *p, int request,
                                  int value, int index, int length,
                                  uint8_t *data)
{
    RM520NState *s = RM520N(dev);
    GByteArray *f;

    if (usb_desc_handle_control(dev, p, request, value, index, length,
                                data) >= 0) {
        return;
    }
    switch (request) {
    case ClassInterfaceOutRequest | 0x00:       /* SEND_ENCAPSULATED_COMMAND */
        qmi_rx(s, data, length);
        break;
    case ClassInterfaceRequest | 0x01:          /* GET_ENCAPSULATED_RESPONSE */
        f = g_queue_pop_head(&s->resp);
        if (f) {
            p->actual_length = MIN((int)f->len, length);
            memcpy(data, f->data, p->actual_length);
            g_byte_array_unref(f);
        }
        break;
    case ClassInterfaceOutRequest | 0x22:       /* SET_CONTROL_LINE_STATE */
        break;
    default:
        p->status = USB_RET_STALL;
        break;
    }
}

static void rm520n_handle_data(USBDevice *dev, USBPacket *p)
{
    RM520NState *s = RM520N(dev);
    uint8_t note[8] = { 0xa1, 0x01, 0, 0, QMI_IFACE, 0, 0, 0 };

    if (p->pid == USB_TOKEN_IN && !p->iov.size) {
        return;                                 /* (no room: done, empty) */
    }
    if (p->pid == USB_TOKEN_IN && (p->ep->nr == EP_NMEA ||
                                   p->ep->nr == EP_AT1_IN ||
                                   p->ep->nr == EP_AT2_IN)) {
        GByteArray *t = s->tty[p->ep->nr == EP_NMEA ? TTY_NMEA :
                               p->ep->nr == EP_AT1_IN ? TTY_AT1 : TTY_AT2];
        int n = MIN(t->len, p->iov.size);

        if (!n) {
            p->status = USB_RET_NAK;
            return;
        }
        usb_packet_copy(p, t->data, n);
        g_byte_array_remove_range(t, 0, n);
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr == EP_DIAG) {
        int done = 0;                           /* DIAG's frames, as many as
                                                   fit */
        while (done < p->iov.size) {
            GByteArray *f = g_queue_peek_head(&s->diag_q);
            int m;

            if (!f) {
                break;
            }
            m = MIN(f->len - s->diag_off, p->iov.size - done);
            usb_packet_copy(p, f->data + s->diag_off, m);
            done += m;
            s->diag_off += m;
            if (s->diag_off == f->len) {
                g_byte_array_unref(g_queue_pop_head(&s->diag_q));
                s->diag_off = 0;
            }
        }
        if (!done) {
            p->status = USB_RET_NAK;
        }
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr == EP_DIAG) {
        g_autofree uint8_t *b = g_malloc(p->iov.size + 1);

        usb_packet_copy(p, b, p->iov.size);
        diag_rx(s, b, p->iov.size);
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr != EP_QMI_OUT) {
        uint8_t b[1024];
        int n = MIN(p->iov.size, sizeof(b));

        usb_packet_copy(p, b, n);
        if (p->ep->nr == EP_AT1_OUT || p->ep->nr == EP_AT2_OUT) {
            at_rx(s, p->ep->nr == EP_AT1_OUT ? TTY_AT1 : TTY_AT2, b, n);
        }                                       /* (NMEA's: dropped) */
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr != EP_QMI_INT &&
        p->ep->nr != EP_QMI_IN) {               /* (the serial ports' line
                                                   states: none) */
        p->status = USB_RET_NAK;
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr == EP_QMI_INT) {
        if (!s->notify) {                       /* QMI's notifications */
            p->status = USB_RET_NAK;
            return;
        }
        s->notify--;
        usb_packet_copy(p, note, MIN(sizeof(note), p->iov.size));
        return;
    }
    if (p->pid == USB_TOKEN_IN) {               /* an IP packet for the host */
        GByteArray *f = g_queue_pop_head(&s->down);

        if (!f) {
            p->status = USB_RET_NAK;
            return;
        }
        usb_packet_copy(p, f->data, MIN(f->len, p->iov.size));
        s->rx_pkts++;
        s->rx_bytes += f->len;
        g_byte_array_unref(f);
        return;
    }
    /* the host's: an IP packet (raw IP; or 802.3's frame, its IP taken:
     * nothing answers ARP or DHCP there) */
    {
        uint8_t b[1600];
        int n = MIN(p->iov.size, sizeof(b)), off = 0;
        uint16_t type;

        usb_packet_copy(p, b, n);
        if (s->link_layer == 1) {
            off = 14;
        }
        if (!s->connected || n <= off || !s->dhcp_done) {
            return;
        }
        type = (b[off] >> 4) == 6 ? ETH_P_IPV6 : ETH_P_IP;
        if (off && lduw_be_p(b + 12) != type) {
            return;
        }
        s->tx_pkts++;
        s->tx_bytes += n - off;
        eth_out(s, s->peer, type, b + off, n - off);
    }
}

static void rm520n_flush(RM520NState *s)
{
    GByteArray *f;

    while ((f = g_queue_pop_head(&s->resp))) {
        g_byte_array_unref(f);
    }
    while ((f = g_queue_pop_head(&s->down))) {
        g_byte_array_unref(f);
    }
    s->notify = 0;
    for (int i = 0; i < ARRAY_SIZE(s->tty); i++) {
        if (s->tty[i]) {
            g_byte_array_set_size(s->tty[i], 0);
        }
    }
    while ((f = g_queue_pop_head(&s->diag_q))) {
        g_byte_array_unref(f);
    }
    s->diag_off = 0;
}

static void rm520n_handle_reset(USBDevice *dev)
{
    RM520NState *s = RM520N(dev);

    rm520n_flush(s);
    memset(s->next_cid, 0, sizeof(s->next_cid));
    memset(s->nas_ind, 0, sizeof(s->nas_ind));
    memset(s->dms_mode_ind, 0, sizeof(s->dms_mode_ind));
    memset(s->wms_ind, 0, sizeof(s->wms_ind));
    s->wms_unacked = 0;
    s->opmode = rm_pin_held(s) ? 1 : 0;         /* online, unless W_DISABLE1#
                                                   holds it in airplane mode */
    s->link_layer = 1;                          /* 802.3, until told */
    s->connected = false;
    s->at_len[0] = s->at_len[1] = 0;
    s->at_echo[0] = s->at_echo[1] = true;       /* (E1, as it starts) */
    s->cmee = 0;
    s->cmgf = s->csdh = s->csms = s->cmms = 0;  /* (27.005's, as it starts) */
    s->cscs = SMS_CSCS_GSM;
    memcpy(s->csmp, (uint8_t[]){ 17, 167, 0, 0 }, 4);
    s->cnma = false;
    s->at_prompt[0] = s->at_prompt[1] = 0;
    s->gnss = false;
    timer_del(s->nmea);
    s->diag_in_len = 0;                         /* (DIAG as the firmware */
    s->diag_esc = s->diag_long = false;         /* starts: no logs, no */
    s->events = false;                          /* events) */
    if (diag_any_log(s)) {
        memset(s->log_mask, 0, sizeof(s->log_mask));
        air_logging(s);
    }
}

/* the M.2 slot's power and reset: on USB while both are released */
void rm520n_power(USBDevice *dev, bool on)
{
    Error *err = NULL;

    if (on == dev->attached) {
        return;
    }
    if (!on) {
        usb_device_detach(dev);
        rm520n_handle_reset(dev);
        return;
    }
    rm520n_handle_reset(dev);
    dhcp_start(RM520N(dev));                    /* (its addresses) */
    usb_device_attach(dev, &err);
    if (err) {
        error_report_err(err);
    }
}

static void rm520n_realize(USBDevice *dev, Error **errp)
{
    RM520NState *s = RM520N(dev);

    s->airplane_ctl = 1;                        /* (kept, as Quectel's
                                                   configuration is) */
    s->lat = 51.47794;                          /* (Greenwich, unless told) */
    s->lon = -0.00146;
    s->alt = 46.0;
    if (s->gnss_prop && sscanf(s->gnss_prop, "%lf,%lf,%lf", &s->lat, &s->lon,
                               &s->alt) < 2) {
        error_setg(errp, "rm520n: gnss: LAT,LON[,ALT] (degrees, metres)");
        return;
    }
    if (fabs(s->lat) > 90 || fabs(s->lon) > 180) {
        error_setg(errp, "rm520n: gnss: a latitude within 90, a longitude "
                   "within 180");
        return;
    }
    usb_desc_init(dev);
    s->intr = usb_ep_get(dev, USB_TOKEN_IN, EP_QMI_INT);
    s->bulk_in = usb_ep_get(dev, USB_TOKEN_IN, EP_QMI_IN);
    for (int i = 0; i < ARRAY_SIZE(s->tty); i++) {
        s->tty[i] = g_byte_array_new();
    }
    s->nmea = timer_new_ns(QEMU_CLOCK_VIRTUAL, nmea_tick, s);
    g_queue_init(&s->resp);
    g_queue_init(&s->down);
    g_queue_init(&s->diag_q);
    rm520n_cell_default(&s->cell);
    sms_load(&s->sms, s->sms_file, SIM_SMSC);
    qemu_chr_fe_set_handlers(&s->air, air_can_receive, air_receive, air_event,
                             NULL, s, NULL, true);
    qemu_macaddr_default_if_unset(&s->conf.macaddr);
    s->nic = qemu_new_nic(&rm520n_net_info, &s->conf,
                          object_get_typename(OBJECT(dev)),
                          DEVICE(dev)->id, &DEVICE(dev)->mem_reentrancy_guard,
                          s);
    rm520n_handle_reset(dev);
    dev->auto_attach = false;                   /* (powered by the board) */
}

static void rm520n_unrealize(USBDevice *dev)
{
    RM520NState *s = RM520N(dev);

    rm520n_flush(s);
    timer_free(s->nmea);
    for (int i = 0; i < ARRAY_SIZE(s->tty); i++) {
        g_byte_array_free(s->tty[i], true);
    }
    if (s->nic) {
        qemu_del_nic(s->nic);
    }
    qemu_chr_fe_deinit(&s->air, false);
}

static const Property rm520n_props[] = {
    DEFINE_NIC_PROPERTIES(RM520NState, conf),
    DEFINE_PROP_STRING("gnss", RM520NState, gnss_prop),
    DEFINE_PROP_CHR("air", RM520NState, air),
    DEFINE_PROP_STRING("sms-file", RM520NState, sms_file),
};

static void rm520n_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    uc->realize = rm520n_realize;
    uc->unrealize = rm520n_unrealize;
    uc->product_desc = "Quectel RM520N-GL";
    uc->usb_desc = &rm520n_desc;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = rm520n_handle_reset;
    uc->handle_control = rm520n_handle_control;
    uc->handle_data = rm520n_handle_data;
    device_class_set_props(dc, rm520n_props);
    dc->desc = "Quectel RM520N-GL 5G modem (QMI)";
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
}

static const TypeInfo rm520n_types[] = {
    {
        .name = TYPE_RM520N,
        .parent = TYPE_USB_DEVICE,
        .instance_size = sizeof(RM520NState),
        .class_init = rm520n_class_init,
    },
};

DEFINE_TYPES(rm520n_types)
