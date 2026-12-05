/*
 * The MediaTek MT7921 (MT7961) on the Flipper One's USB1, Wi-Fi and
 * Bluetooth in one chip, as Linux's btusb and btmtk (its Bluetooth) and
 * mt7921u (its Wi-Fi) drive it.
 *
 * The chip is on USB while its PMU_EN is high (GPIO1_D5, the device tree's
 * rfkill-gpio "Onboard WiFi+BT", blocked by default: the board,
 * mt7921_power()), and each power-up is a cold chip: its patch firmware
 * gone. As MediaTek's USB devices have it:
 * - its descriptors: 0e8d:7961, USB 3.0 as the module is (on the board,
 *   the hub's SuperSpeed port 1: sl6341.c), an interface association of three
 *   Bluetooth interfaces (e0/01/01): 0, HCI (events on interrupt 0x81, ACL
 *   on bulk 0x82 and 0x02); 1, SCO (isochronous 0x83 and 0x03, the usual
 *   seven alternate settings); 2, ISO over interrupt (0x8a, 0x0a, in its
 *   alternate setting 1);
 * - its registers, read with vendor request 0x63 (the chip's ID at
 *   0x70010200, its firmware's version and flavour), and the "uhw" ones
 *   (requests 1 and 2, types 0xde and 0x5e: the endpoint reset option, the
 *   subsystem's reset done);
 * - WMT, MediaTek's commands to the chip's own firmware: an HCI command
 *   (0xfc6f) that no Command Complete answers, its event (0xe4) fetched by
 *   the host with vendor request 1 (value 0x30) until one is there. The
 *   patch firmware comes in sections (a query each, which "not there yet"
 *   answers, then its data, 250 bytes a command); "function on" enables
 *   Bluetooth. The patch stays while the chip is powered: the next open's
 *   queries find it there.
 * - then a Bluetooth 5.2 controller (HCI and LMP 0x0b, MediaTek's company
 *   ID 70), BR/EDR and LE, with what it claims in its features and its
 *   supported commands answered: the HCI core's initialisation, BlueZ's
 *   settings, inquiry (complete after its length), LE scanning and
 *   advertising, BR/EDR connections (pages of anything else time out).
 *   No radio, but three devices near the Flipper, which its scans hear:
 *   - over LE, a beacon (non-connectable, "FlipperOneEmu Beacon") and a
 *     sensor ("FlipperOneEmu Sensor"), which a connection reaches: its
 *     ACL data over bulk 0x02 and 0x82, L2CAP, and an ATT server with its
 *     GATT database (Generic Access, Battery, Heart Rate with its
 *     notifications once the host subscribes, Device Information);
 *     pairing it refuses;
 *   - over BR/EDR, a speaker ("FlipperOneEmu Speaker", an inquiry's
 *     extended result), which pairs with SSP (Just Works), answers SDP and
 *     plays: A2DP's sink, SBC, what it receives to the "speaker" file; its
 *     volume the host's to set (AVRCP's target, absolute volume), logged.
 *   The values not fixed by the protocol (its subversion, the TX powers,
 *   the lists' sizes) are a typical controller's, not read from a device.
 *
 * Its Wi-Fi is interface 3 (ff/ff/ff): bulk IN 0x84 (received frames and,
 * once WFDMA's HOST_CONFIG bit 6 says so, the MCU's events) and 0x85, bulk
 * OUT 0x08 (MCU commands), 0x04 (the firmware's data while FW_DL_EN, then
 * best-effort frames), 0x05-0x07, 0x09 (the other queues), in that order:
 * mt76 takes their roles from it. Registers through vendor requests 0x63
 * and 0x66 (type 0xdf, 0x5f) and the "uhw" ones (one space with the
 * Bluetooth's): the chip's ID and revision, CONN_ON_MISC's state (power
 * on, the ROM's patch, the RAM firmware running), the WFSYS reset (a pulse
 * on WF_SUBSYS_RST: the MCU back in its ROM), the busy bits never set. Its
 * MCU: commands as mt76 builds them (a 4-byte length, the TXD, the MCU's
 * header: legacy, CE, EXT or UNI), events back as the firmware sends them
 * (RXD0 type 7 and the exact length, the command's seq echoed). The
 * firmware is the guest's own, its patch and RAM code taken as they come
 * and dropped; then the NIC's capabilities (its MAC address, two streams,
 * 2.4 and 5 GHz), and what bringing the interface up and scanning send. A
 * scan ends after a while. Commands it does not know get an answer as if
 * done, and are logged.
 *
 * With an uplink (its "netdev", a -nic of model mt7921) an access point is
 * near it: an open 802.11n network ("ap-ssid", FlipperOneEmu, on
 * "ap-channel" 6), whose beacon each scan of its channel finds. It is HT
 * (two streams, 20 MHz, short guard interval: MCS 0-15) with WMM, which
 * mac80211 wants for HT: its data to the station comes at MCS 15 (144.4
 * Mbit/s), as do the TX statuses of the station's data; management frames
 * at 6 Mbit/s, as an AP sends them. A Block Ack session the station asks
 * for is accepted (its ADDBA Response). Frames go as the chip
 * receives them (an RXD of type 2, the channel, RCPI for -42 dBm, the
 * 802.11 frame) on 0x84; those the host sends come as a TXD and the frame
 * (802.11, or 802.3 once the station is authorized), and each that asks
 * for its TX status gets it, acked, before the AP answers (mac80211
 * weighs them in that order): the AP's authentication and association
 * responses, 30 ms on. The remain-on-channel the firmware's CNM asks for
 * is granted at once. Data is bridged: the station's to the uplink as
 * Ethernet frames, the uplink's to the station as 802.11 ones.
 *
 * A third network is on 5 GHz ("ap-channel-5g", 36), open, its SSID the
 * first's with "-5G", its BSSID the one after the second's: 802.11ax on
 * 80 MHz (HT 40 MHz, VHT and HE elements; OFDM rates only), its data at
 * HE-MCS 11 on two streams (1201 Mbit/s), the TX statuses of the
 * station's too. A scan finds each network whose channel it takes in, and
 * each frame of the AP's comes on its network's channel.
 *
 * With a passphrase ("ap-psk") a second network is beside it, WPA2-PSK
 * (CCMP), its SSID the first's with "-WPA2", its BSSID the next one: its
 * beacon has an RSN element, and after the association its AP runs the
 * 4-way handshake (the PMK from the passphrase, PBKDF2; the PTK, the
 * PRF's; EAPOL-Key messages 1 and 3, their MICs HMAC-SHA1's, the GTK
 * wrapped with AES; a wrong MIC, a wrong passphrase: deauthenticated).
 * The keys go to the chip, which ciphers on the air: on USB the frames
 * stay clear, the AP's marked as the chip decrypted them (RXD1's
 * SEC_MODE CCMP, the Protected bit).
 *
 * With the passphrase a WPA3-Personal network is beside the 5 GHz one too,
 * its SSID the first's with "-WPA3", its BSSID the one after the 5 GHz
 * one's. Its authentication is SAE (group 19, the PWE by hunting and
 * pecking: sae.c), which gives the PMK; management frames are protected,
 * as they must be (BIP-CMAC-128: an IGTK in message 3; the AP's ADDBA
 * Response protected); its 4-way handshake is AKM 8's (the PTK by
 * KDF-SHA256, AES-CMAC MICs). A wrong passphrase fails SAE's confirm
 * (status 15).
 *
 * In monitor mode (the firmware's sniffer) it hears the rest of the
 * channel too: its networks' clients at their work, as the air has them
 * (below); the channel's survey, its busy time.
 *
 * With no driver on it, BirriaSDR makes a receiver of it (mt7921_sdr.c):
 * its own program by the ROM's download, the RF SPI bridge (vendor
 * requests 0x63 and 0x66 of type 0xc0 and 0x40), its I/Q on 0x84. The
 * WFSYS reset keeps the ROM's patch, as the chip does (only a power cycle
 * clears it), so a program needs a chip no driver patched. Its RAM copy of
 * the configuration descriptor can be patched (0x7c0531c8, endpoint 0x84's
 * SuperSpeed burst, as birria_burst does), which the next USB reset
 * brings in: Linux finds the descriptor changed and enumerates it again.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "crypto/aes.h"
#include "qemu/error-report.h"
#include "qemu/guest-random.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/usb/usb.h"
#include "hw/usb/desc.h"
#include "net/net.h"
#include "chardev/char-fe.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qobject.h"
#include "flipper_one.h"
#include "mt7921_sdr.h"
#include "sae.h"

OBJECT_DECLARE_SIMPLE_TYPE(MT7921State, MT7921)

#define EVQ_MAX         8192            /* HCI events waiting, in bytes */
#define AP_NETS         4               /* the access point's networks */
#define AIR_STAS        5               /* the clients a monitor hears */
#define AIR_LINE_MAX    8192            /* a line of the shared air's JSON */
#define INTR_MPS        16              /* the event endpoint's packets */
#define WMT_MAX         64              /* a WMT event at most */
#define HCI_EV_WMT      0xe4

#define OAP_WCIDS       32              /* (mt7921's WTBL: 20 of them) */

/* WMT's operations (btmtk.h) */
enum {
    WMT_PATCH_DWNLD = 0x1, WMT_TEST = 0x2, WMT_WAKEUP = 0x3, WMT_HIF = 0x4,
    WMT_FUNC_CTRL = 0x6, WMT_RST = 0x7, WMT_REGISTER = 0x8,
    WMT_SEMAPHORE = 0x17,
};

struct MT7921State {
    USBDevice parent_obj;
    char *bdaddr_prop;                  /* "bdaddr": xx:xx:xx:xx:xx:xx
                                           (MediaTek's OUI, "FO", 1 unless
                                           told) */
    uint8_t bdaddr[6];                  /* (HCI's order: least first) */
    USBEndpoint *intr;
    GByteArray *evq;                    /* HCI events, back to back */
    uint32_t ev_left;                   /* ... of the first, not yet sent */
    uint8_t wmt[WMT_MAX];               /* the WMT event to be fetched */
    int wmt_len;
    /* the chip: its patch firmware, Bluetooth on */
    bool patched, bt_on;
    uint32_t dl_sections;               /* sections whose data came */
    /* the controller */
    uint8_t name[248];
    uint8_t cod[3];
    uint8_t scan_enable, inquiry_mode, page_scan_type, inquiry_scan_type;
    uint8_t ssp_mode, le_host, sc_host, auth_enable, err_reporting;
    uint16_t voice_setting, page_timeout;
    uint8_t eir_fec, eir[240];
    QEMUTimer *inquiry;                 /* its end */
    QEMUTimer *page;                    /* a page's or a name request's */
    uint8_t page_op;                    /* ... which (0: none) */
    uint8_t page_addr[6];
    bool le_connecting;
    QEMUTimer *beacon_ble;              /* an LE scan's: the beacon's
                                           advertisement, now and then */
    bool le_scan_dup;                   /* ... once a scan, the host
                                           filtering duplicates */
    bool le_scan_active;                /* ... an active one: the sensor's
                                           scan response too */
    uint8_t le_evmask[8];               /* the host's LE event mask */
    /* the shared Bluetooth air (scripts/bt_air.py: the "bt-air" chardev,
     * opt-in). What the host advertises goes onto it, a PDU each
     * interval; what it brings, an LE scan hears */
    CharFrontend bt_air_chr;
    char bt_line[AIR_LINE_MAX];         /* the JSON line being gathered */
    int bt_line_len;
    bool le_scan_on;                    /* an LE scan running */
    GHashTable *le_seen;                /* ... what it reported, the host
                                           filtering duplicates */
    QEMUTimer *le_adv;                  /* its own advertising's next PDU */
    bool le_adv_on;
    uint8_t le_adv_type, le_own_type;   /* ADV_IND...; public or random */
    uint16_t le_adv_int;                /* its interval (0.625 ms units) */
    uint8_t le_rand[6];                 /* its random address (HCI order) */
    uint8_t le_adv_data[31], le_adv_len;
    uint8_t le_rsp_data[31], le_rsp_len;
    /* the sensor near it: a connectable LE peripheral, its GATT server */
    bool le_accept_sensor;              /* in the host's accept list */
    QEMUTimer *le_conn_timer;           /* a connection to it, being made */
    uint16_t le_conn_params[3];         /* ... its interval, latency and
                                           supervision timeout */
    bool le_conn;                       /* connected (LE_HANDLE) */
    uint16_t att_mtu;
    uint8_t cccd[3];                    /* its CCCDs: Service Changed,
                                           Battery Level, Heart Rate */
    QEMUTimer *hr_timer;                /* its heart rate notifications */
    uint8_t hr_beat;
    /* the speaker near it: a BR/EDR device, SSP's pairing, its SDP */
    QEMUTimer *inq_result;              /* an inquiry finding it */
    QEMUTimer *br_page;                 /* a page of it, answered */
    uint8_t br_page_op;                 /* ... a connection's (0x05) or a
                                           name request's (0x19) */
    bool br_conn;                       /* connected (BR_HANDLE) */
    uint8_t br_l2rx[2048];              /* an L2CAP PDU on it, put together */
    int br_l2rx_len;
    uint16_t sdp_cid;                   /* the host's end of the SDP channel
                                           (0: none) */
    uint16_t avdtp_cid[2];              /* ... of AVDTP's: signalling, the
                                           media (0: none) */
    uint16_t avctp_cid;                 /* ... of AVCTP's (AVRCP's) */
    uint8_t avrcp_volume;               /* its volume, AVRCP's (0-127) */
    int avrcp_notify;                   /* the host's VOLUME_CHANGED
                                           registration: its label, or -1 */
    uint8_t avdtp_conf[16];             /* its stream's configuration, as set */
    int avdtp_conf_len;
    char *speaker_path;                 /* "speaker": where what it plays
                                           goes (SBC) */
    int speaker_fd;
    GQueue aclq;                        /* ACL packets to the host (0x82) */
    USBEndpoint *acl_in;
    uint8_t l2rx[512];                  /* an L2CAP PDU from the host, put
                                           together */
    int l2rx_len;
    /* the chip's registers: std and uhw, the Bluetooth's and Wi-Fi's */
    GHashTable *regs;                   /* address → value (else 0) */
    MT7921Sdr *sdr;                     /* the chip as BirriaSDR has it */
    char *sdr_speed_prop;               /* "sdr-speed": its clock's share of
                                           real time */
    char *sdr_scene_prop;               /* "sdr-scene": a scene of one's own
                                           (mt7921_sdr_scene()) */
    uint8_t burst;                      /* 0x84's SuperSpeed burst, as the
                                           descriptor's RAM copy says */
    /* its Wi-Fi */
    char *wifi_mac_prop;                /* "wifi-mac" (MediaTek's OUI, "FO",
                                           2 unless told) */
    uint8_t wifi_mac[6];
    uint32_t conn_on_misc;              /* bits 2:0: the MCU's state */
    bool wifi_patched;                  /* the ROM's patch is in */
    GQueue wq[2];                       /* transfers for IN 0x84 (frames,
                                           TX status, events) and 0x85 */
    QEMUTimer *scan;                    /* a scan's end */
    /* the access point near it, with an uplink (its NIC's netdev) */
    NICConf conf;
    NICState *nic;
    char *ap_ssid;                      /* "ap-ssid" */
    uint8_t ap_chan;                    /* "ap-channel" */
    uint8_t ap_chan5;                   /* "ap-channel-5g" */
    uint8_t bssid[6];
    char *ssid5;                        /* the 5 GHz network's */
    uint8_t bssid5[6];
    char *ssid3;                        /* the WPA3 network's */
    uint8_t bssid3[6];
    SAE sae;                            /* ... its SAE with the station */
    int sae_state;                      /* SAE_NONE, SAE_COMMITTED (its
                                           commit answered), SAE_ACCEPTED */
    uint8_t igtk[16];                   /* ... its management frames' */
    uint8_t scan_nets;                  /* the networks on the channels a
                                           scan takes in (a mask) */
    uint8_t sta[6];                     /* the station, as its frames say */
    int sta_state;                      /* AP_NONE, AP_AUTH, AP_ASSOC */
    int sta_bss;                        /* ... on which network: 0 open,
                                           1 WPA2, 2 5 GHz, 3 WPA3 */
    /* the WPA2 network: its passphrase ("ap-psk"), the handshake's state */
    char *ap_psk;
    char *ssid2;
    uint8_t bssid2[6];
    uint8_t pmk[32], anonce[32], kck[16], kek[16], gtk[16];
    uint64_t replay;
    bool sta_secure;                    /* the handshake done */
    QEMUTimer *eapol;                   /* its message 1, after the
                                           association's answer */
    uint16_t ap_seq;
    QEMUTimer *beacon;                  /* a beacon, in a scan */
    QEMUTimer *ap_reply;                /* the AP's answer, then */
    GByteArray *ap_pending;
    bool ap_pending_sec;                /* (protected: as the chip
                                           decrypted it) */
    /* the air, as a monitor hears it (the firmware's sniffer) */
    QEMUTimer *air;
    /* the shared Wi-Fi air: a socket other emulated Flipper Ones and
     * scripts/wifi_air.py join (the "air" chardev, opt-in). A frame the
     * chip transmits goes onto it; a frame on it, on a channel the chip is
     * sniffing, is heard. Alongside the synthetic air above, not instead:
     * the medium carries whatever is actually put on it. */
    CharFrontend air_chr;
    char air_line[AIR_LINE_MAX];        /* the JSON line being gathered */
    int air_line_len;
    uint32_t devs;                      /* the devices active, by OMAC */
    bool sniffing;                      /* the sniffer on */
    uint8_t sniff_ch;                   /* ... on this channel */
    int64_t air_beacon[AP_NETS];        /* each network's next beacon, ns */
    int64_t air_next[AIR_STAS];         /* each client's next doing */
    uint32_t air_n[AIR_STAS];           /* ... how many it has done */
    uint16_t air_seq[AIR_STAS];         /* ... its sequence numbers */
    uint64_t air_pn[AIR_STAS];          /* ... its CCMP packet numbers */
    uint32_t air_rand;
    bool air_deaf;                      /* (the host not taking them) */
    uint32_t rfcr;                      /* RMAC's RFCR: the RX filter */
    uint64_t air_busy, air_obss;        /* airtime, us, since MIB's last
                                           read of each */
    int64_t air_busy_at, air_obss_at;   /* (those reads, ns) */
    /* the device itself an access point (hostapd / wpa_supplicant AP mode):
     * the beacon the firmware offloads (BSS_INFO_UPDATE's BCN_CONTENT),
     * which the chip puts on the shared air on its channel; clients join
     * through the host, which answers their frames. Beside the synthetic
     * AP above (ap_*, the networks a station joins), not instead. */
    bool oap_on;                        /* an AP BSS up */
    uint8_t oap_bssid[6];
    uint8_t oap_ch;
    uint8_t oap_bcn[512];               /* the beacon it transmits */
    int oap_bcn_len;
    uint16_t oap_seq;
    QEMUTimer *oap_beacon;
    /* the keys the host installs (STA_REC_UPDATE's KEY_V2), CCMP's, by
     * WLAN index (a station's pairwise key; the BSS's own, its group key),
     * with which the chip ciphers what it puts on the air as an AP */
    uint8_t oap_tk[OAP_WCIDS][16];
    uint8_t oap_keyid[OAP_WCIDS];       /* (0 pairwise; the GTK's, 1 ...) */
    bool oap_tk_on[OAP_WCIDS];
    uint64_t oap_pn[OAP_WCIDS];
};

enum { AP_NONE, AP_AUTH, AP_ASSOC };
enum { SAE_NONE, SAE_COMMITTED, SAE_ACCEPTED };

/* ------------------------------------------------------------ USB side */

enum { STR_MANUFACTURER = 1, STR_PRODUCT, STR_SERIAL };

static const USBDescStrings mt7921_strings = {
    [STR_MANUFACTURER]  = "MediaTek Inc.",
    [STR_PRODUCT]       = "Wireless_Device",
    [STR_SERIAL]        = "000000000",
};

#define BT_IFACE(n, alt, neps, epsv) {                          \
        .bInterfaceNumber = (n), .bAlternateSetting = (alt),    \
        .bNumEndpoints = (neps), .bInterfaceClass = 0xe0,       \
        .bInterfaceSubClass = 0x01, .bInterfaceProtocol = 0x01, \
        .eps = (epsv) }

/* the endpoints at full speed (fs), high speed (hs) and SuperSpeed (ss):
 * bulk packets and the interrupt endpoints' interval differ; at
 * SuperSpeed, each periodic endpoint's companion has its bytes an
 * interval (what QEMU's descriptors take at the other speeds too, and
 * leave out) */
#define HCI_EPS(bulk, ival) (USBDescEndpoint[]) {                       \
        { .bEndpointAddress = USB_DIR_IN | 1,                           \
          .bmAttributes = USB_ENDPOINT_XFER_INT,                        \
          .wMaxPacketSize = INTR_MPS, .bInterval = (ival),              \
          .wBytesPerInterval = INTR_MPS },                              \
        { .bEndpointAddress = USB_DIR_IN | 2,                           \
          .bmAttributes = USB_ENDPOINT_XFER_BULK,                       \
          .wMaxPacketSize = (bulk) },                                   \
        { .bEndpointAddress = USB_DIR_OUT | 2,                          \
          .bmAttributes = USB_ENDPOINT_XFER_BULK,                       \
          .wMaxPacketSize = (bulk) } }
#define SCO_EPS(mps, ival) (USBDescEndpoint[]) {                        \
        { .bEndpointAddress = USB_DIR_IN | 3,                           \
          .bmAttributes = USB_ENDPOINT_XFER_ISOC,                       \
          .wMaxPacketSize = (mps), .bInterval = (ival),                 \
          .wBytesPerInterval = (mps) },                                 \
        { .bEndpointAddress = USB_DIR_OUT | 3,                          \
          .bmAttributes = USB_ENDPOINT_XFER_ISOC,                       \
          .wMaxPacketSize = (mps), .bInterval = (ival),                 \
          .wBytesPerInterval = (mps) } }
#define ISO_EPS(ival) (USBDescEndpoint[]) {                             \
        { .bEndpointAddress = USB_DIR_IN | 10,                          \
          .bmAttributes = USB_ENDPOINT_XFER_INT,                        \
          .wMaxPacketSize = 64, .bInterval = (ival),                    \
          .wBytesPerInterval = 64 },                                    \
        { .bEndpointAddress = USB_DIR_OUT | 10,                         \
          .bmAttributes = USB_ENDPOINT_XFER_INT,                        \
          .wMaxPacketSize = 64, .bInterval = (ival),                    \
          .wBytesPerInterval = 64 } }

#define BT_IFACES(bulk, ival) {                                         \
        BT_IFACE(0, 0, 3, HCI_EPS(bulk, ival)),                         \
        BT_IFACE(1, 0, 2, SCO_EPS(0, ival)),                            \
        BT_IFACE(1, 1, 2, SCO_EPS(9, ival)),                            \
        BT_IFACE(1, 2, 2, SCO_EPS(17, ival)),                           \
        BT_IFACE(1, 3, 2, SCO_EPS(25, ival)),                           \
        BT_IFACE(1, 4, 2, SCO_EPS(33, ival)),                           \
        BT_IFACE(1, 5, 2, SCO_EPS(49, ival)),                           \
        BT_IFACE(1, 6, 2, SCO_EPS(63, ival)),                           \
        BT_IFACE(2, 0, 0, NULL),                                        \
        BT_IFACE(2, 1, 2, ISO_EPS(ival)),                               \
    }
#define N_BT_IFACES     10

/* the Wi-Fi's interface: its endpoints in the order mt76 takes their roles
 * from (IN: received frames and events, then the MCU's queue; OUT: MCU
 * commands, then best effort, background, video, voice, management) */
#define WIFI_EP_B(addr, mps, burst) { .bEndpointAddress = (addr),         \
        .bmAttributes = USB_ENDPOINT_XFER_BULK, .wMaxPacketSize = (mps), \
        .bMaxBurst = (burst) }
#define WIFI_EP(addr, mps) WIFI_EP_B(addr, mps, 0)
#define WIFI_IFACE_B(mps, burst) {                                      \
        .bInterfaceNumber = 3, .bNumEndpoints = 8,                      \
        .bInterfaceClass = 0xff, .bInterfaceSubClass = 0xff,            \
        .bInterfaceProtocol = 0xff,                                     \
        .eps = (USBDescEndpoint[]) {                                    \
            WIFI_EP_B(USB_DIR_IN | 4, mps, burst),                      \
            WIFI_EP(USB_DIR_IN | 5, mps),                               \
            WIFI_EP(USB_DIR_OUT | 8, mps), WIFI_EP(USB_DIR_OUT | 4, mps), \
            WIFI_EP(USB_DIR_OUT | 5, mps), WIFI_EP(USB_DIR_OUT | 6, mps), \
            WIFI_EP(USB_DIR_OUT | 7, mps), WIFI_EP(USB_DIR_OUT | 9, mps), \
        } }
#define WIFI_IFACE(mps) WIFI_IFACE_B(mps, 0)

static const USBDescIface wifi_iface_fs = WIFI_IFACE(64);
static const USBDescIface wifi_iface_hs = WIFI_IFACE(512);
static const USBDescIface wifi_iface_ss = WIFI_IFACE(1024);
/* (0x84 at burst 3: its descriptor as birria_burst patches it) */
static const USBDescIface wifi_iface_ss_b3 = WIFI_IFACE_B(1024, 3);

static const USBDescIface bt_ifaces_fs[N_BT_IFACES] = BT_IFACES(64, 1);
static const USBDescIface bt_ifaces_hs[N_BT_IFACES] = BT_IFACES(512, 4);
static const USBDescIface bt_ifaces_ss[N_BT_IFACES] = BT_IFACES(1024, 4);

static const USBDescIfaceAssoc bt_group_fs = {
    .bFirstInterface = 0, .bInterfaceCount = 3,
    .bFunctionClass = 0xe0, .bFunctionSubClass = 0x01,
    .bFunctionProtocol = 0x01,
    .nif = N_BT_IFACES, .ifs = bt_ifaces_fs,
};
static const USBDescIfaceAssoc bt_group_hs = {
    .bFirstInterface = 0, .bInterfaceCount = 3,
    .bFunctionClass = 0xe0, .bFunctionSubClass = 0x01,
    .bFunctionProtocol = 0x01,
    .nif = N_BT_IFACES, .ifs = bt_ifaces_hs,
};
static const USBDescIfaceAssoc bt_group_ss = {
    .bFirstInterface = 0, .bInterfaceCount = 3,
    .bFunctionClass = 0xe0, .bFunctionSubClass = 0x01,
    .bFunctionProtocol = 0x01,
    .nif = N_BT_IFACES, .ifs = bt_ifaces_ss,
};

static const USBDescDevice mt7921_dev_fs = {
    .bcdUSB = 0x0210, .bDeviceClass = 0xef, .bDeviceSubClass = 0x02,
    .bDeviceProtocol = 0x01, .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 4, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER |
                        USB_CFG_ATT_WAKEUP,
        .bMaxPower = 50,
        .nif_groups = 1, .if_groups = &bt_group_fs,
        .nif = 1, .ifs = &wifi_iface_fs,
    } },
};
static const USBDescDevice mt7921_dev_hs = {
    .bcdUSB = 0x0210, .bDeviceClass = 0xef, .bDeviceSubClass = 0x02,
    .bDeviceProtocol = 0x01, .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 4, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER |
                        USB_CFG_ATT_WAKEUP,
        .bMaxPower = 50,
        .nif_groups = 1, .if_groups = &bt_group_hs,
        .nif = 1, .ifs = &wifi_iface_hs,
    } },
};
/* (USB 3.0: on the board, the hub's SuperSpeed port 1) */
static const USBDescDevice mt7921_dev_ss = {
    .bcdUSB = 0x0320, .bDeviceClass = 0xef, .bDeviceSubClass = 0x02,
    .bDeviceProtocol = 0x01, .bMaxPacketSize0 = 9, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 4, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER |
                        USB_CFG_ATT_WAKEUP,
        .bMaxPower = 50,
        .nif_groups = 1, .if_groups = &bt_group_ss,
        .nif = 1, .ifs = &wifi_iface_ss,
    } },
};
static const USBDescDevice mt7921_dev_ss_b3 = {
    .bcdUSB = 0x0320, .bDeviceClass = 0xef, .bDeviceSubClass = 0x02,
    .bDeviceProtocol = 0x01, .bMaxPacketSize0 = 9, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 4, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER |
                        USB_CFG_ATT_WAKEUP,
        .bMaxPower = 50,
        .nif_groups = 1, .if_groups = &bt_group_ss,
        .nif = 1, .ifs = &wifi_iface_ss_b3,
    } },
};

#define MT7921_DESC(ss) {                                               \
    .id = {                                                             \
        .idVendor = 0x0e8d, .idProduct = 0x7961, .bcdDevice = 0x0100,   \
        .iManufacturer = STR_MANUFACTURER, .iProduct = STR_PRODUCT,     \
        .iSerialNumber = STR_SERIAL,                                    \
    },                                                                  \
    .full = &mt7921_dev_fs,                                             \
    .high = &mt7921_dev_hs,                                             \
    .super = (ss),                                                      \
    .str = mt7921_strings,                                              \
}
static const USBDesc mt7921_desc = MT7921_DESC(&mt7921_dev_ss);
static const USBDesc mt7921_desc_b3 = MT7921_DESC(&mt7921_dev_ss_b3);

/* ------------------------------------------------------- HCI's events */

static void ev_put(MT7921State *s, uint8_t code, const uint8_t *p, int n)
{
    uint8_t h[2] = { code, n };

    if (s->evq->len + 2 + n > EVQ_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "mt7921: events not taken: 0x%02x "
                      "dropped\n", code);
        return;
    }
    g_byte_array_append(s->evq, h, 2);
    g_byte_array_append(s->evq, p, n);
    usb_wakeup(s->intr, 0);
}

/* Command Complete: @p the return parameters, status first */
static void ev_cc(MT7921State *s, uint16_t op, const uint8_t *p, int n)
{
    uint8_t e[255];

    e[0] = 1;                                   /* Num_HCI_Command_Packets */
    stw_le_p(e + 1, op);
    memcpy(e + 3, p, n);
    ev_put(s, 0x0e, e, 3 + n);
}

static void ev_cc_status(MT7921State *s, uint16_t op, uint8_t status)
{
    ev_cc(s, op, &status, 1);
}

static void ev_cs(MT7921State *s, uint16_t op, uint8_t status)
{
    uint8_t e[4] = { status, 1, op, op >> 8 };

    ev_put(s, 0x0f, e, 4);
}

/* ---------------------------------------------------- the controller */

/* LMP features, page 0: a dual-mode controller's (3- and 5-slot, EDR, AFH,
 * sniff subrating, EIR, SSP, LE and BR/EDR at once, ...; extended
 * features) */
static const uint8_t lmp_features[8] = {
    0xbf, 0xfe, 0x0f, 0xfe, 0xdb, 0xff, 0x7b, 0x87,
};
/* LE features: encryption, the connection parameters request, extended
 * reject, peripheral-initiated features exchange, ping, data length
 * extension, LL privacy, extended scanner filter policies; the 2M PHY,
 * channel selection #2. (No extended advertising: legacy advertising
 * and scanning) */
static const uint8_t le_features[8] = { 0xff, 0x41, 0, 0, 0, 0, 0, 0 };
/* LE supported states: all of them */
static const uint8_t le_states[8] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0x03, 0, 0,
};

/* the supported commands this controller answers: octet, bit (the core
 * specification's table, Vol 4 Part E 6.27) */
static const uint8_t supported_cmds[][2] = {
    { 0, 0 }, { 0, 1 }, { 0, 4 }, { 0, 5 }, { 0, 7 },   /* inquiry, conn */
    { 2, 3 }, { 2, 4 }, { 2, 7 },               /* name request, version */
    { 5, 3 }, { 5, 4 }, { 5, 6 }, { 5, 7 },     /* link policy, mask, reset */
    { 6, 0 }, { 6, 5 }, { 6, 7 },               /* event filter, link keys */
    { 7, 0 }, { 7, 1 }, { 7, 3 }, { 7, 4 }, { 7, 5 }, { 7, 6 }, { 7, 7 },
    { 8, 0 }, { 8, 1 }, { 8, 2 }, { 8, 3 }, { 8, 4 }, { 8, 5 },
    { 9, 0 }, { 9, 1 }, { 9, 2 }, { 9, 3 },     /* class, voice */
    { 10, 4 }, { 10, 5 }, { 10, 6 },            /* flow control */
    { 11, 2 }, { 11, 3 }, { 11, 4 },            /* IAC */
    { 12, 4 }, { 12, 5 }, { 12, 6 }, { 12, 7 }, /* inquiry scan, mode */
    { 13, 0 }, { 13, 1 },                       /* page scan type */
    { 14, 3 }, { 14, 5 }, { 14, 6 }, { 14, 7 }, /* version, features, ... */
    { 15, 1 },                                  /* BD_ADDR */
    { 17, 0 }, { 17, 1 }, { 17, 5 }, { 17, 6 }, /* EIR, SSP */
    { 18, 0 }, { 18, 2 }, { 18, 3 },            /* inquiry TX, err data */
    { 22, 2 },                                  /* event mask page 2 */
    { 24, 5 }, { 24, 6 },                       /* LE host support */
    { 25, 0 }, { 25, 1 }, { 25, 2 }, { 25, 4 }, { 25, 5 }, { 25, 6 },
    { 25, 7 },
    { 26, 0 }, { 26, 1 }, { 26, 2 }, { 26, 3 }, { 26, 4 }, { 26, 5 },
    { 26, 6 }, { 26, 7 },
    { 27, 0 }, { 27, 1 }, { 27, 2 }, { 27, 5 }, { 27, 7 },
    { 28, 3 },                                  /* LE supported states */
    { 29, 5 },                                  /* local codecs (v1) */
    { 33, 7 }, { 34, 0 },                       /* LE data length */
    { 34, 3 }, { 34, 4 }, { 34, 5 }, { 34, 6 }, /* LE resolving list */
    { 35, 1 }, { 35, 2 }, { 35, 3 }, { 35, 5 }, /* ... RPA, PHY */
    { 38, 7 },                                  /* LE read TX power */
};

#define LE_HANDLE   0x0040              /* the sensor's connection */

/* the sensor's connection gone (or never made): its timers, its packets */
static void le_conn_drop(MT7921State *s)
{
    GByteArray *a;

    s->le_conn = false;
    timer_del(s->le_conn_timer);
    timer_del(s->hr_timer);
    while ((a = g_queue_pop_head(&s->aclq))) {
        g_byte_array_free(a, true);
    }
}

static void controller_reset(MT7921State *s)
{
    timer_del(s->inquiry);
    timer_del(s->inq_result);
    timer_del(s->br_page);
    s->br_page_op = 0;
    s->br_conn = false;                         /* (the speaker's link) */
    s->br_l2rx_len = 0;
    s->sdp_cid = 0;
    s->avdtp_cid[0] = s->avdtp_cid[1] = 0;
    s->avctp_cid = 0;
    s->avrcp_notify = -1;
    timer_del(s->page);
    s->page_op = 0;
    s->le_connecting = false;
    timer_del(s->beacon_ble);
    le_conn_drop(s);
    s->le_accept_sensor = false;
    s->le_scan_active = false;
    s->le_scan_on = s->le_adv_on = false;
    timer_del(s->le_adv);
    g_hash_table_remove_all(s->le_seen);
    s->le_adv_type = s->le_own_type = 0;
    s->le_adv_int = 0x0800;                     /* (1.28 s, its default) */
    s->le_adv_len = s->le_rsp_len = 0;
    memset(s->le_evmask, 0, sizeof(s->le_evmask));
    s->le_evmask[0] = 0x1f;                     /* (its default) */
    s->scan_enable = 0;
    s->inquiry_mode = 0;
    s->page_scan_type = 0;
    s->inquiry_scan_type = 0;
    s->ssp_mode = 0;
    s->le_host = 0;
    s->sc_host = 0;
    s->auth_enable = 0;
    s->err_reporting = 0;
    s->voice_setting = 0x0060;
    s->page_timeout = 0x2000;                   /* 5.12 s */
    s->eir_fec = 0;
    memset(s->eir, 0, sizeof(s->eir));
    memset(s->cod, 0, sizeof(s->cod));
    memset(s->name, 0, sizeof(s->name));
}

/* ------------------------------------------ the LE devices near it */

/* (their random static addresses: C0:FE:46:4F:42:01 and :02) */
static const uint8_t beacon_addr[6] = { 0x01, 0x42, 0x4f, 0x46, 0xfe, 0xc0 };
static const uint8_t sensor_addr[6] = { 0x02, 0x42, 0x4f, 0x46, 0xfe, 0xc0 };

/* an LE Advertising Report: one, of @type (ADV_IND 0, ADV_SCAN_IND 2,
 * ADV_NONCONN_IND 3, SCAN_RSP 4), from an address of @atype (0 public, 1
 * random) */
static void adv_report_t(MT7921State *s, uint8_t type, uint8_t atype,
                         const uint8_t *addr, const uint8_t *data, int n,
                         int8_t rssi)
{
    uint8_t e[48] = { 0x02, 1, type, atype };

    n = MIN(n, 31);
    memcpy(e + 4, addr, 6);
    e[10] = n;
    memcpy(e + 11, data, n);
    e[11 + n] = rssi;
    ev_put(s, 0x3e, e, 12 + n);
}

/* ... from a random address (the devices near it) */
static void adv_report(MT7921State *s, uint8_t type, const uint8_t *addr,
                       const uint8_t *data, int n, int8_t rssi)
{
    adv_report_t(s, type, 0x01, addr, data, n, rssi);
}

/* ----------------------------------------- the shared Bluetooth air
 *
 * When the "bt-air" chardev is set (scripts/bt_air.py: its scene of
 * advertisers, and other emulated Flipper Ones through it), the chip's LE
 * radio is on a shared medium, in JSON lines as the Wi-Fi air's. While the
 * host advertises, each interval (and its random delay) puts a PDU on it:
 * {"tx": {"addr", "random", "type", "data", "rsp"}}; what the medium brings,
 * {"rx": {... "rssi"}}, an LE scan reports: once per address and data when
 * the host filters duplicates, and to an active scan a scannable one's
 * scan response too. */
static void hex_put(GString *j, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        g_string_append_printf(j, "%02x", b[i]);
    }
}

static void le_adv_tick(void *opaque)
{
    MT7921State *s = opaque;
    const uint8_t *a = s->le_own_type & 1 ? s->le_rand : s->bdaddr;
    g_autoptr(GString) j = NULL;
    int64_t ms;

    if (!s->le_adv_on) {
        return;
    }
    if (qemu_chr_fe_backend_connected(&s->bt_air_chr)) {
        j = g_string_new(NULL);
        g_string_append_printf(j, "{\"tx\": {\"addr\": \"%02x:%02x:%02x:%02x:"
                               "%02x:%02x\", \"random\": %u, \"type\": %u, "
                               "\"data\": \"", a[5], a[4], a[3], a[2], a[1],
                               a[0], s->le_own_type & 1, s->le_adv_type);
        hex_put(j, s->le_adv_data, s->le_adv_len);
        g_string_append(j, "\", \"rsp\": \"");
        hex_put(j, s->le_rsp_data, s->le_rsp_len);
        g_string_append(j, "\"}}\n");
        qemu_chr_fe_write_all(&s->bt_air_chr, (uint8_t *)j->str, j->len);
    }
    /* its interval, at least 20 ms (as the standard's legacy minimum
     * has it), and advDelay's 0 to 10 ms */
    ms = MAX(s->le_adv_int * 625 / 1000, 20) + g_random_int_range(0, 11);
    timer_mod(s->le_adv, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              ms * SCALE_MS);
}

/* an advertisement the air brings: reported if an LE scan runs */
static void bt_air_heard(MT7921State *s, QDict *rx)
{
    const char *addr = qdict_get_try_str(rx, "addr");
    const char *data = qdict_get_try_str(rx, "data") ?: "";
    const char *rsp = qdict_get_try_str(rx, "rsp") ?: "";
    int type = qdict_get_try_int(rx, "type", 3);
    int atype = qdict_get_try_int(rx, "random", 1) ? 1 : 0;
    int rssi = MAX(MIN(qdict_get_try_int(rx, "rssi", -60), 20), -127);
    unsigned m[6];
    uint8_t a[6], d[31], r[31];
    int nd = MIN(strlen(data) / 2, sizeof(d));
    int nr = MIN(strlen(rsp) / 2, sizeof(r));

    if (!s->le_scan_on || !addr || type < 0 || type > 3 ||
        sscanf(addr, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4],
               &m[5]) != 6) {
        return;
    }
    for (int i = 0; i < 6; i++) {
        a[i] = m[5 - i];                        /* (HCI's order) */
    }
    for (int i = 0; i < nd; i++) {
        unsigned v;

        if (sscanf(data + 2 * i, "%2x", &v) != 1) {
            return;
        }
        d[i] = v;
    }
    for (int i = 0; i < nr; i++) {
        unsigned v;

        if (sscanf(rsp + 2 * i, "%2x", &v) != 1) {
            return;
        }
        r[i] = v;
    }
    if (s->le_scan_dup) {                       /* once per address, data */
        g_autofree char *key = g_strdup_printf("%s/%d/%s", addr, type, data);

        if (g_hash_table_contains(s->le_seen, key)) {
            return;
        }
        g_hash_table_add(s->le_seen, g_steal_pointer(&key));
    }
    adv_report_t(s, type, atype, a, d, nd, rssi);
    if (s->le_scan_active && (type == 0 || type == 2) && nr) {
        adv_report_t(s, 0x04, atype, a, r, nr, rssi);
    }
}

static int bt_air_can_receive(void *opaque)
{
    return AIR_LINE_MAX;
}

static void bt_air_receive(void *opaque, const uint8_t *buf, int size)
{
    MT7921State *s = opaque;

    for (int i = 0; i < size; i++) {
        if (buf[i] != '\n') {
            if (s->bt_line_len < AIR_LINE_MAX - 1) {
                s->bt_line[s->bt_line_len++] = buf[i];
            }
            continue;
        }
        s->bt_line[s->bt_line_len] = 0;
        s->bt_line_len = 0;
        {
            QObject *o = qobject_from_json(s->bt_line, NULL);
            QDict *d = qobject_to(QDict, o);
            QDict *rx = d ? qdict_get_qdict(d, "rx") : NULL;

            if (rx) {
                bt_air_heard(s, rx);
            }
            qobject_unref(o);
        }
    }
}

/* advertising data: its flags (general discoverable, no BR/EDR), its
 * services (16-bit UUIDs), its complete name */
static int adv_data(uint8_t *d, const uint8_t *uuids, int nu,
                    const char *name)
{
    int n = 0, l = strlen(name);

    d[n++] = 2, d[n++] = 0x01, d[n++] = 0x06;
    if (nu) {
        d[n++] = 1 + nu, d[n++] = 0x03;
        memcpy(d + n, uuids, nu);
        n += nu;
    }
    d[n++] = 1 + l, d[n++] = 0x09;
    memcpy(d + n, name, l);
    return n + l;
}

/*
 * What an LE scan hears, every second, or once a scan when the host filters
 * duplicates (BlueZ's passive scan, always on, then hears them once):
 * - the beacon: non-connectable, its flags and name, at -60 dBm;
 * - the sensor while it is not connected: connectable, its flags, its
 *   services (Heart Rate, Battery) and name, at -55 dBm, and to an active
 *   scan its scan response (its TX power).
 */
static void beacon_ble(void *opaque)
{
    MT7921State *s = opaque;
    static const uint8_t svcs[] = { 0x0d, 0x18, 0x0f, 0x18 };
    static const uint8_t txp[] = { 2, 0x0a, 0 };
    uint8_t d[31];

    adv_report(s, 0x03, beacon_addr, d,
               adv_data(d, NULL, 0, "FlipperOneEmu Beacon"), -60);
    if (!s->le_conn && !timer_pending(s->le_conn_timer)) {
        adv_report(s, 0x00, sensor_addr, d,
                   adv_data(d, svcs, sizeof(svcs), "FlipperOneEmu Sensor"),
                   -55);
        if (s->le_scan_active) {
            adv_report(s, 0x04, sensor_addr, txp, sizeof(txp), -55);
        }
    }
    if (!s->le_scan_dup) {
        timer_mod(s->beacon_ble, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  NANOSECONDS_PER_SECOND);
    }
}

/* an L2CAP PDU to the host on the sensor's connection: one ACL packet
 * (bulk 0x82), as the LE buffers take it (251 bytes) */
static void l2cap_send(MT7921State *s, uint16_t cid, const uint8_t *q, int n)
{
    GByteArray *a = g_byte_array_sized_new(8 + n);
    uint8_t h[8];

    stw_le_p(h, LE_HANDLE | 0x2000);            /* (PB: a start, flushable) */
    stw_le_p(h + 2, 4 + n);
    stw_le_p(h + 4, n);
    stw_le_p(h + 6, cid);
    g_byte_array_append(a, h, 8);
    g_byte_array_append(a, q, n);
    g_queue_push_tail(&s->aclq, a);
    usb_wakeup(s->acl_in, 0);
}

/* the sensor's GATT database, handles from 1 (16-bit UUIDs only) */
enum { GATT_R = 1, GATT_CCCD = 2, GATT_DYN = 4 };
typedef struct GattAttr {
    uint16_t type;
    uint8_t flags, len;
    const char *val;
} GattAttr;

static const GattAttr gatt_db[] = {
    { 0x2800, GATT_R, 2, "\x00\x18" },          /* 1: Generic Access */
    { 0x2803, GATT_R, 5, "\x02\x03\x00\x00\x2a" },  /* Device Name: read */
    { 0x2a00, GATT_R, 20, "FlipperOneEmu Sensor" },
    { 0x2803, GATT_R, 5, "\x02\x05\x00\x01\x2a" },  /* Appearance: read */
    { 0x2a01, GATT_R, 2, "\x41\x03" },          /* (a heart rate belt) */
    { 0x2800, GATT_R, 2, "\x01\x18" },          /* 6: Generic Attribute */
    { 0x2803, GATT_R, 5, "\x20\x08\x00\x05\x2a" },  /* Service Changed:
                                                       indicate */
    { 0x2a05, 0, 4, "\x01\x00\xff\xff" },
    { 0x2902, GATT_R | GATT_CCCD, 2, NULL },
    { 0x2800, GATT_R, 2, "\x0f\x18" },          /* 10: Battery */
    { 0x2803, GATT_R, 5, "\x12\x0c\x00\x19\x2a" },  /* Battery Level: read,
                                                       notify */
    { 0x2a19, GATT_R | GATT_DYN, 1, NULL },
    { 0x2902, GATT_R | GATT_CCCD, 2, NULL },
    { 0x2800, GATT_R, 2, "\x0d\x18" },          /* 14: Heart Rate */
    { 0x2803, GATT_R, 5, "\x10\x10\x00\x37\x2a" },  /* Heart Rate
                                                       Measurement: notify */
    { 0x2a37, GATT_DYN, 2, NULL },
    { 0x2902, GATT_R | GATT_CCCD, 2, NULL },
    { 0x2803, GATT_R, 5, "\x02\x13\x00\x38\x2a" },  /* Body Sensor
                                                       Location: read */
    { 0x2a38, GATT_R, 1, "\x01" },              /* (the chest) */
    { 0x2800, GATT_R, 2, "\x0a\x18" },          /* 20: Device Information */
    { 0x2803, GATT_R, 5, "\x02\x16\x00\x29\x2a" },  /* Manufacturer Name:
                                                       read */
    { 0x2a29, GATT_R, 13, "FlipperOneEmu" },
    { 0x2803, GATT_R, 5, "\x02\x18\x00\x24\x2a" },  /* Model Number: read */
    { 0x2a24, GATT_R, 6, "Sensor" },
};
#define GATT_N ((int)ARRAY_SIZE(gatt_db))

/* a CCCD's index in the state: Service Changed's, Battery Level's, Heart
 * Rate Measurement's */
static int gatt_cccd(int h)
{
    return h == 9 ? 0 : h == 13 ? 1 : h == 17 ? 2 : -1;
}

/* attribute @h's value into @v: its length */
static int gatt_value(MT7921State *s, int h, uint8_t *v)
{
    const GattAttr *a = &gatt_db[h - 1];

    if (a->flags & GATT_CCCD) {
        v[0] = s->cccd[gatt_cccd(h)];
        v[1] = 0;
        return 2;
    }
    if (h == 12) {
        v[0] = 87;                              /* (its battery: 87 %) */
        return 1;
    }
    if (h == 16) {
        v[0] = 0;                               /* (flags: 8-bit rate) */
        v[1] = 68 + s->hr_beat % 9;             /* (beats a minute) */
        return 2;
    }
    memcpy(v, a->val, a->len);
    return a->len;
}

/* the last handle of the service at @h: before the next service's */
static int gatt_group_end(int h)
{
    while (h < GATT_N && gatt_db[h].type != 0x2800) {
        h++;
    }
    return h;
}

static void att_error(MT7921State *s, uint8_t req, uint16_t h, uint8_t err)
{
    uint8_t r[5] = { 0x01, req };

    stw_le_p(r + 2, h);
    r[4] = err;
    l2cap_send(s, 4, r, sizeof(r));
}

/* the sensor's ATT server: the host's GATT client's requests (Core 5.2,
 * Vol 3 Part F): its MTU, the discoveries, reads, its CCCDs written */
static void att_rx(MT7921State *s, const uint8_t *q, int n)
{
    static const uint8_t base[12] = {       /* (16-bit UUIDs' base, the */
        0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, /* first twelve bytes) */
        0x00, 0x80, 0x00, 0x10, 0x00, 0x00,
    };
    uint8_t r[256], v[32];
    int mtu = s->att_mtu, m, l = 0, h, vl;
    uint16_t a = n >= 3 ? lduw_le_p(q + 1) : 0;
    uint16_t b = n >= 5 ? lduw_le_p(q + 3) : 0;
    uint16_t type = n >= 7 ? lduw_le_p(q + 5) : 0;

    if (n < 1) {
        return;
    }
    switch (q[0]) {
    case 0x02:                                  /* Exchange MTU */
        if (n < 3) {
            break;
        }
        s->att_mtu = MAX(23, MIN(a, 247));
        r[0] = 0x03;
        stw_le_p(r + 1, 247);
        l2cap_send(s, 4, r, 3);
        return;
    case 0x04:                                  /* Find Information */
        if (n < 5 || !a || a > b) {
            att_error(s, q[0], a, 0x01);        /* Invalid Handle */
            return;
        }
        r[0] = 0x05;
        r[1] = 1;                               /* (16-bit UUIDs) */
        for (h = a, m = 2; h <= MIN(b, GATT_N) && m + 4 <= mtu;
             h++, m += 4) {
            stw_le_p(r + m, h);
            stw_le_p(r + m + 2, gatt_db[h - 1].type);
        }
        if (m == 2) {
            att_error(s, q[0], a, 0x0a);        /* Attribute Not Found */
            return;
        }
        l2cap_send(s, 4, r, m);
        return;
    case 0x06:                                  /* Find By Type Value */
        if (n < 7 || !a || a > b) {
            att_error(s, q[0], a, 0x01);
            return;
        }
        r[0] = 0x07;
        for (h = a, m = 1; h <= MIN(b, GATT_N) && m + 4 <= mtu; h++) {
            if (type == 0x2800 && gatt_db[h - 1].type == 0x2800 &&
                n == 9 && !memcmp(q + 7, gatt_db[h - 1].val, 2)) {
                stw_le_p(r + m, h);
                stw_le_p(r + m + 2, gatt_group_end(h));
                m += 4;
            }
        }
        if (m == 1) {
            att_error(s, q[0], a, 0x0a);
            return;
        }
        l2cap_send(s, 4, r, m);
        return;
    case 0x08:                                  /* Read By Type */
    case 0x10:                                  /* Read By Group Type */
        if ((n != 7 && n != 21) || !a || a > b) {
            att_error(s, q[0], a, 0x01);
            return;
        }
        if (n == 21) {                          /* (128 bits: ours, or none) */
            type = memcmp(q + 5, base, 12) || lduw_le_p(q + 19) ? 0 :
                   lduw_le_p(q + 17);
        }
        if (q[0] == 0x10 && type != 0x2800 && type != 0x2801) {
            att_error(s, q[0], a, 0x10);        /* Unsupported Group Type */
            return;
        }
        r[0] = q[0] + 1;
        for (h = a, m = 2; h <= MIN(b, GATT_N); h++) {
            int il;

            if (gatt_db[h - 1].type != type) {
                continue;
            }
            if (!(gatt_db[h - 1].flags & GATT_R)) {
                if (!l) {
                    att_error(s, q[0], h, 0x02);    /* Read Not Permitted */
                    return;
                }
                break;
            }
            vl = gatt_value(s, h, v);
            il = q[0] == 0x10 ? 4 + vl : 2 + MIN(vl, mtu - 4);
            if ((l && il != l) || m + il > mtu) {
                break;
            }
            l = il;
            stw_le_p(r + m, h);
            if (q[0] == 0x10) {
                stw_le_p(r + m + 2, gatt_group_end(h));
                memcpy(r + m + 4, v, vl);
            } else {
                memcpy(r + m + 2, v, il - 2);
            }
            m += il;
        }
        if (!l) {
            att_error(s, q[0], a, 0x0a);
            return;
        }
        r[1] = l;
        l2cap_send(s, 4, r, m);
        return;
    case 0x0a:                                  /* Read */
    case 0x0c:                                  /* Read Blob */
        if (n < (q[0] == 0x0a ? 3 : 5) || !a || a > GATT_N) {
            att_error(s, q[0], a, 0x01);
            return;
        }
        if (!(gatt_db[a - 1].flags & GATT_R)) {
            att_error(s, q[0], a, 0x02);
            return;
        }
        vl = gatt_value(s, a, v);
        m = q[0] == 0x0c ? b : 0;               /* (the offset) */
        if (m > vl) {
            att_error(s, q[0], a, 0x07);        /* Invalid Offset */
            return;
        }
        r[0] = q[0] + 1;
        l = MIN(vl - m, mtu - 1);
        memcpy(r + 1, v + m, l);
        l2cap_send(s, 4, r, 1 + l);
        return;
    case 0x12:                                  /* Write Request */
    case 0x52:                                  /* Write Command */
        if (n == 5 && a && a <= GATT_N && gatt_cccd(a) >= 0) {
            s->cccd[gatt_cccd(a)] = q[3];
            if (a == 17 && (q[3] & 1)) {        /* heart rate, each second */
                timer_mod(s->hr_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                          NANOSECONDS_PER_SECOND);
            } else if (a == 17) {
                timer_del(s->hr_timer);
            }
            if (q[0] == 0x12) {
                r[0] = 0x13;
                l2cap_send(s, 4, r, 1);
            }
        } else if (q[0] == 0x12) {
            att_error(s, q[0], a, a && a <= GATT_N ? 0x03 : 0x01);
        }                                       /* (Write Not Permitted) */
        return;
    case 0x1e:                                  /* Handle Value
                                                   Confirmation */
        return;
    }
    if (!(q[0] & 0x40)) {                       /* (a request: commands are
                                                   dropped) */
        att_error(s, q[0], 0, 0x06);            /* Request Not Supported */
    }
}

/* the sensor's heart rate, notified each second while subscribed */
static void hr_tick(void *opaque)
{
    MT7921State *s = opaque;
    uint8_t r[5] = { 0x1b, 16, 0 };             /* Handle Value Notification */

    if (!s->le_conn || !(s->cccd[2] & 1)) {
        return;
    }
    s->hr_beat++;
    gatt_value(s, 16, r + 3);
    l2cap_send(s, 4, r, sizeof(r));
    timer_mod(s->hr_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              NANOSECONDS_PER_SECOND);
}

/* an L2CAP PDU from the host on the sensor's connection: ATT's; SMP's,
 * whose pairing it refuses; the LE signalling channel's, whose requests
 * it rejects (it has no credit-based channels) */
static void l2cap_rx(MT7921State *s, uint16_t cid, const uint8_t *q, int n)
{
    uint8_t r[6];

    if (cid == 4) {
        att_rx(s, q, n);
    } else if (cid == 6 && n >= 1 && q[0] == 0x01) {    /* Pairing Request */
        r[0] = 0x05;                            /* Pairing Failed: */
        r[1] = 0x05;                            /* Pairing Not Supported */
        l2cap_send(s, 6, r, 2);
    } else if (cid == 5 && n >= 4 &&
               (q[0] == 0x06 || q[0] == 0x0a || q[0] == 0x12 ||
                q[0] == 0x14 || q[0] == 0x17)) {
        r[0] = 0x01;                            /* Command Reject: */
        r[1] = q[1];
        stw_le_p(r + 2, 2);
        stw_le_p(r + 4, 0);                     /* not understood */
        l2cap_send(s, 5, r, 6);
    }
}

static void br_acl_rx(MT7921State *s, uint16_t hdr, const uint8_t *q,
                      int len);
#define BR_HANDLE       0x0041          /* the speaker's connection */

/* an ACL packet from the host (bulk 0x02): its buffer back at once (Number
 * Of Completed Packets), and on the sensor's connection its data an L2CAP
 * PDU's, put together (on the speaker's: br_acl_rx) */
static void acl_rx(MT7921State *s, const uint8_t *q, int n)
{
    uint8_t e[5] = { 1 };
    uint16_t hdr, len;

    if (n < 4) {
        return;
    }
    hdr = lduw_le_p(q);
    len = MIN(lduw_le_p(q + 2), n - 4);
    stw_le_p(e + 1, hdr & 0xfff);
    stw_le_p(e + 3, 1);
    ev_put(s, 0x13, e, sizeof(e));
    if ((hdr & 0xfff) == BR_HANDLE && s->br_conn) {
        br_acl_rx(s, hdr, q + 4, len);
        return;
    }
    if ((hdr & 0xfff) != LE_HANDLE || !s->le_conn) {
        return;
    }
    if ((hdr >> 12 & 3) != 1) {                 /* (not a continuation) */
        s->l2rx_len = 0;
    }
    if (s->l2rx_len + len > sizeof(s->l2rx)) {
        s->l2rx_len = 0;
        return;
    }
    memcpy(s->l2rx + s->l2rx_len, q + 4, len);
    s->l2rx_len += len;
    if (s->l2rx_len >= 4 && s->l2rx_len >= 4 + lduw_le_p(s->l2rx)) {
        l2cap_rx(s, lduw_le_p(s->l2rx + 2), s->l2rx + 4,
                 lduw_le_p(s->l2rx));
        s->l2rx_len = 0;
    }
}

/*
 * LE Connection Complete, or the Enhanced one when the host's LE event mask
 * asks for it (bit 9: Linux does when the controller has LL privacy, and
 * waits for that one alone): @status, the sensor's connection (the
 * controller central, the parameters asked for), or a failed attempt's.
 */
static void le_conn_complete(MT7921State *s, uint8_t status)
{
    bool enh = s->le_evmask[1] & 0x02;
    uint8_t e[31] = { enh ? 0x0a : 0x01, status };
    int o = enh ? 12 : 0;                       /* (two RPAs, none) */

    if (!status) {
        stw_le_p(e + 2, LE_HANDLE);
        e[4] = 0x00;                            /* (central) */
        e[5] = 0x01;                            /* (a random address) */
        memcpy(e + 6, sensor_addr, 6);
        stw_le_p(e + 12 + o, s->le_conn_params[0]);
        stw_le_p(e + 14 + o, s->le_conn_params[1]);
        stw_le_p(e + 16 + o, s->le_conn_params[2]);
    }
    ev_put(s, 0x3e, e, 19 + o);
}

/* the sensor's connection made */
static void le_conn_done(void *opaque)
{
    MT7921State *s = opaque;

    s->le_connecting = false;
    s->le_conn = true;
    s->att_mtu = 23;
    s->l2rx_len = 0;
    memset(s->cccd, 0, sizeof(s->cccd));
    le_conn_complete(s, 0);
}

/* a command on the sensor's connection, its Command Status given: the
 * event that ends it */
static void le_conn_cmd(MT7921State *s, uint16_t op, const uint8_t *p,
                        int plen)
{
    uint8_t e[12] = { 0 };

    stw_le_p(e + 1, LE_HANDLE);
    switch (op) {
    case 0x0406:                                /* Disconnection Complete */
        e[3] = 0x16;                            /* (by the local host) */
        le_conn_drop(s);
        ev_put(s, 0x05, e, 4);
        break;
    case 0x041d:                                /* Read Remote Version
                                                   Information Complete */
        e[3] = 0x0b;                            /* (5.2) */
        stw_le_p(e + 4, 0xffff);                /* (no company's) */
        stw_le_p(e + 6, 0x0001);
        ev_put(s, 0x0c, e, 8);
        break;
    case 0x2013:                                /* LE Connection Update
                                                   Complete */
        if (plen >= 10) {
            s->le_conn_params[0] = lduw_le_p(p + 4);
            s->le_conn_params[1] = lduw_le_p(p + 6);
            s->le_conn_params[2] = lduw_le_p(p + 8);
        }
        e[0] = 0x03;
        e[1] = 0;
        stw_le_p(e + 2, LE_HANDLE);
        stw_le_p(e + 4, s->le_conn_params[0]);
        stw_le_p(e + 6, s->le_conn_params[1]);
        stw_le_p(e + 8, s->le_conn_params[2]);
        ev_put(s, 0x3e, e, 10);
        break;
    case 0x2016:                                /* LE Read Remote Features
                                                   Complete: none (no
                                                   encryption, no pairing) */
        e[0] = 0x04;
        e[1] = 0;
        stw_le_p(e + 2, LE_HANDLE);
        ev_put(s, 0x3e, e, 12);
        break;
    }
}

static void inquiry_done(void *opaque)
{
    MT7921State *s = opaque;
    uint8_t status = 0;

    ev_put(s, 0x01, &status, 1);                /* Inquiry Complete */
}

/* a page (Create Connection) or a name request: its timeout, as with no
 * device there */
static void page_done(void *opaque)
{
    MT7921State *s = opaque;
    uint8_t e[255] = { 0x04 };                  /* Page Timeout */

    if (s->page_op == 0x05) {                   /* Connection Complete */
        memcpy(e + 3, s->page_addr, 6);
        e[9] = 0x01;                            /* ACL */
        ev_put(s, 0x03, e, 11);
    } else if (s->page_op == 0x19) {            /* Remote Name Request
                                                   Complete */
        memcpy(e + 1, s->page_addr, 6);
        ev_put(s, 0x07, e, 255);
    }
    s->page_op = 0;
}

static void page_start(MT7921State *s, uint8_t op, const uint8_t *addr)
{
    s->page_op = op;
    memcpy(s->page_addr, addr, 6);
    timer_mod(s->page, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->page_timeout * 625000);       /* 0.625 ms each */
}

/* ------------------------------------- the speaker near it (BR/EDR) */

/*
 * "FlipperOneEmu Speaker", C0:FE:46:4F:42:03: a BR/EDR device an inquiry
 * finds (its name and services in its extended inquiry response), which
 * answers a page. Its connection pairs with SSP, Just Works (it has no
 * input or output, and no Secure Connections): a link key the host keeps,
 * which it takes back later as one it remembers. Its L2CAP has the
 * signalling channel, SDP (two records: an A2DP sink's, an AVRCP target's),
 * AVDTP's two channels: A2DP's sink, SBC (avdtp_sig_rx), and AVCTP's:
 * AVRCP's target, an amplifier's, whose volume the host sets (absolute
 * volume, AVRCP 1.4: avctp_rx). What it plays goes to the "speaker" file as
 * raw SBC, which ffmpeg plays (-f sbc), the volume it is set to logged
 * (it is not applied to the file); other profiles' channels it refuses.
 */
#define SDP_CID         0x0040          /* its end of an SDP channel */
#define AVDTP_SIG_CID   0x0041          /* ... of AVDTP's signalling */
#define AVDTP_MEDIA_CID 0x0042          /* ... of its media channel */
#define AVCTP_CID       0x0043          /* ... of AVCTP's (AVRCP's) */
#define SPEAKER_NAME    "FlipperOneEmu Speaker"

static const uint8_t speaker_addr[6] = { 0x03, 0x42, 0x4f, 0x46, 0xfe, 0xc0 };
/* its class: audio/video, a loudspeaker; the rendering and audio services */
static const uint8_t speaker_cod[3] = { 0x14, 0x04, 0x24 };

static bool is_speaker(const uint8_t *addr)
{
    return !memcmp(addr, speaker_addr, 6);
}

/* an inquiry finding it, 0.3 s in: its result as the host's inquiry mode
 * asks (2: extended, its name and its services' UUIDs: A2DP's sink, AVRCP) */
static void inq_result(void *opaque)
{
    static const uint8_t eir_tail[] = { 5, 0x03, 0x0b, 0x11, 0x0e, 0x11,
                                        2, 0x0a, 0x04 };
    MT7921State *s = opaque;
    uint8_t e[255] = { 1 };                     /* one response */
    int n = sizeof(SPEAKER_NAME) - 1;

    if (!timer_pending(s->inquiry)) {
        return;
    }
    memcpy(e + 1, speaker_addr, 6);
    e[7] = 0x01;                                /* page scan: R1 */
    if (s->inquiry_mode == 0) {                 /* Inquiry Result */
        memcpy(e + 10, speaker_cod, 3);
        stw_le_p(e + 13, 0x1234);               /* (its clock offset) */
        ev_put(s, 0x02, e, 15);
        return;
    }
    memcpy(e + 9, speaker_cod, 3);
    stw_le_p(e + 12, 0x1234);
    e[14] = (uint8_t)-50;                       /* RSSI, dBm */
    if (s->inquiry_mode == 1) {                 /* ... with RSSI */
        ev_put(s, 0x22, e, 15);
        return;
    }
    e[15] = n + 1;                              /* Extended Inquiry Result */
    e[16] = 0x09;                               /* (its name, complete) */
    memcpy(e + 17, SPEAKER_NAME, n);
    memcpy(e + 17 + n, eir_tail, sizeof(eir_tail));
    ev_put(s, 0x2f, e, 255);
}

/* a page of it answered: its connection, or its name */
static void br_page_done(void *opaque)
{
    MT7921State *s = opaque;
    uint8_t e[255] = { 0 };

    if (s->br_page_op == 0x05) {                /* Connection Complete */
        stw_le_p(e + 1, BR_HANDLE);
        memcpy(e + 3, speaker_addr, 6);
        e[9] = 0x01;                            /* ACL, not encrypted */
        s->br_conn = true;
        s->br_l2rx_len = 0;
        s->sdp_cid = 0;
        s->avdtp_cid[0] = s->avdtp_cid[1] = 0;
        s->avctp_cid = 0;
        s->avrcp_notify = -1;
        ev_put(s, 0x03, e, 11);
    } else if (s->br_page_op == 0x19) {         /* Remote Name Request
                                                   Complete */
        memcpy(e + 1, speaker_addr, 6);
        memcpy(e + 7, SPEAKER_NAME, sizeof(SPEAKER_NAME) - 1);
        ev_put(s, 0x07, e, 255);
    }
    s->br_page_op = 0;
}

static void br_conn_drop(MT7921State *s)
{
    s->br_conn = false;
    s->br_l2rx_len = 0;
    s->sdp_cid = 0;
    s->avdtp_cid[0] = s->avdtp_cid[1] = 0;
    s->avctp_cid = 0;
    s->avrcp_notify = -1;
}

/* an L2CAP PDU to the host on the speaker's connection: one ACL packet */
static void br_l2cap_send(MT7921State *s, uint16_t cid, const uint8_t *q,
                          int n)
{
    GByteArray *a = g_byte_array_sized_new(8 + n);
    uint8_t h[8];

    stw_le_p(h, BR_HANDLE | 0x2000);            /* (PB: a start, flushable) */
    stw_le_p(h + 2, 4 + n);
    stw_le_p(h + 4, n);
    stw_le_p(h + 6, cid);
    g_byte_array_append(a, h, 8);
    g_byte_array_append(a, q, n);
    g_queue_push_tail(&s->aclq, a);
    usb_wakeup(s->acl_in, 0);
}

/* a signalling command to the host: @code, @ident, its data */
static void br_sig(MT7921State *s, uint8_t code, uint8_t ident,
                   const uint8_t *d, int n)
{
    uint8_t c[64];

    c[0] = code;
    c[1] = ident;
    stw_le_p(c + 2, n);
    if (n) {
        memcpy(c + 4, d, n);
    }
    br_l2cap_send(s, 1, c, 4 + n);
}

/*
 * Its SDP records, as SDP's data elements. An A2DP sink's: its handle; its
 * class (Audio Sink); its protocols (L2CAP, PSM 0x19; AVDTP 1.3); the
 * public browse group; its profile (A2DP 1.3); its name; its features (a
 * speaker)
 */
static const uint8_t sdp_record[] = {
    0x35, 0x4f,
    0x09, 0x00, 0x00, 0x0a, 0x00, 0x01, 0x00, 0x01,
    0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x0b,
    0x09, 0x00, 0x04, 0x35, 0x10,
        0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x19,
        0x35, 0x06, 0x19, 0x00, 0x19, 0x09, 0x01, 0x03,
    0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10, 0x02,
    0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0d,
        0x09, 0x01, 0x03,
    0x09, 0x01, 0x00, 0x25, 0x0a, 'A', 'u', 'd', 'i', 'o', ' ',
        'S', 'i', 'n', 'k',
    0x09, 0x03, 0x11, 0x09, 0x00, 0x02,
};
/*
 * ... an AVRCP target's: its handle; its class (A/V Remote Control
 * Target); its protocols (L2CAP, PSM 0x17; AVCTP 1.4); the public browse
 * group; its profile (AVRCP 1.6); its name; its features (category 2: an
 * amplifier, whose volume the host sets)
 */
static const uint8_t sdp_record_avrcp[] = {
    0x35, 0x51,
    0x09, 0x00, 0x00, 0x0a, 0x00, 0x01, 0x00, 0x02,
    0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x0c,
    0x09, 0x00, 0x04, 0x35, 0x10,
        0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x17,
        0x35, 0x06, 0x19, 0x00, 0x17, 0x09, 0x01, 0x04,
    0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10, 0x02,
    0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0e,
        0x09, 0x01, 0x06,
    0x09, 0x01, 0x00, 0x25, 0x0c, 'A', 'V', 'R', 'C', 'P', ' ',
        'T', 'a', 'r', 'g', 'e', 't',
    0x09, 0x03, 0x11, 0x09, 0x00, 0x02,
};

/* the records: their handles, and the UUIDs a search finds each by */
static const struct {
    uint32_t handle;
    const uint8_t *rec;
    int len;
    uint16_t uuids[6];
} sdp_records[] = {
    { 0x00010001, sdp_record, sizeof(sdp_record),
      { 0x1002, 0x0100, 0x0019, 0x110b, 0x110d, 0x110a } },
    { 0x00010002, sdp_record_avrcp, sizeof(sdp_record_avrcp),
      { 0x1002, 0x0100, 0x0017, 0x110c, 0x110e, 0x110e } },
};

/* does an SDP search pattern (a sequence of UUIDs, at @p) find record @r?
 * (each of its UUIDs in the record's) */
static bool sdp_matches(int r, const uint8_t *p, int n)
{
    int i = p[0] == 0x36 ? 3 : 2;
    bool any = false;

    if (n < 3 || (p[0] != 0x35 && p[0] != 0x36)) {
        return false;
    }
    n = MIN(n, p[0] == 0x35 ? 2 + p[1] : 3 + lduw_be_p(p + 1));
    while (i + 3 <= n) {
        if (p[i] == 0x19) {                     /* a 16-bit UUID */
            uint16_t u = lduw_be_p(p + i + 1);
            bool in = false;

            for (int k = 0; k < ARRAY_SIZE(sdp_records[r].uuids); k++) {
                in |= u == sdp_records[r].uuids[k];
            }
            if (!in) {
                return false;
            }
            any = true;
            i += 3;
        } else if (p[i] == 0x1a) {              /* a 32-bit one: not ours */
            return false;
        } else if (p[i] == 0x1c) {              /* a 128-bit one */
            return false;
        } else {
            break;
        }
    }
    return any;
}

/* the length of the data element at @p (its header too), or 0 */
static int sdp_de_len(const uint8_t *p, int n)
{
    int sz = p[0] & 7;

    if (n < 1) {
        return 0;
    }
    if (sz < 5) {
        return p[0] ? 1 + (1 << sz) : 1;
    }
    if (sz == 5 && n >= 2) {
        return 2 + p[1];
    }
    if (sz == 6 && n >= 3) {
        return 3 + lduw_be_p(p + 1);
    }
    return 0;
}

/* an SDP PDU from the host: the search and attribute requests, answered
 * whole (no continuation: the record is small) */
static void sdp_rx(MT7921State *s, const uint8_t *q, int n)
{
    uint8_t r[320];
    int pat, m = 0, k, nfound = 0, list = 0;
    bool found[ARRAY_SIZE(sdp_records)];

    if (n < 5) {
        return;
    }
    pat = sdp_de_len(q + 5, n - 5);
    for (k = 0; k < ARRAY_SIZE(sdp_records); k++) {
        found[k] = pat && sdp_matches(k, q + 5, pat);
        nfound += found[k];
        list += found[k] ? sdp_records[k].len : 0;
    }
    r[0] = q[0] + 1;                            /* (its response) */
    r[1] = q[1];                                /* (its transaction) */
    r[2] = q[2];
    switch (q[0]) {
    case 0x02:                                  /* Service Search */
        stw_be_p(r + 5, nfound);                /* (total, current) */
        stw_be_p(r + 7, nfound);
        m = 9;
        for (k = 0; k < ARRAY_SIZE(sdp_records); k++) {
            if (found[k]) {
                stl_be_p(r + m, sdp_records[k].handle);
                m += 4;
            }
        }
        r[m++] = 0;                             /* (no continuation) */
        break;
    case 0x04:                                  /* Service Attribute */
        for (k = 0; n >= 9 && k < ARRAY_SIZE(sdp_records); k++) {
            if (ldl_be_p(q + 5) == sdp_records[k].handle) {
                break;
            }
        }
        if (n < 9 || k == ARRAY_SIZE(sdp_records)) {
            r[0] = 0x01;                        /* Error: */
            stw_be_p(r + 5, 0x0002);            /* invalid record handle */
            m = 7;
            break;
        }
        stw_be_p(r + 5, sdp_records[k].len);
        memcpy(r + 7, sdp_records[k].rec, sdp_records[k].len);
        m = 7 + sdp_records[k].len;
        r[m++] = 0;
        break;
    case 0x06:                                  /* Service Search Attribute */
        stw_be_p(r + 5, 2 + list);
        r[7] = 0x35;                            /* (the records' lists) */
        r[8] = list;
        m = 9;
        for (k = 0; k < ARRAY_SIZE(sdp_records); k++) {
            if (found[k]) {
                memcpy(r + m, sdp_records[k].rec, sdp_records[k].len);
                m += sdp_records[k].len;
            }
        }
        r[m++] = 0;
        break;
    default:
        r[0] = 0x01;                            /* Error: invalid syntax */
        stw_be_p(r + 5, 0x0003);
        m = 7;
        break;
    }
    stw_be_p(r + 3, m - 5);
    br_l2cap_send(s, s->sdp_cid, r, m);
}

/* a signalling command from the host on the speaker's connection */
static void br_sig_rx(MT7921State *s, const uint8_t *q, int n)
{
    uint8_t d[16] = { 0 };
    uint8_t code, id;
    uint16_t ours;

    if (n < 4) {
        return;
    }
    code = q[0];
    id = q[1];
    q += 4;
    n -= 4;
    switch (code) {
    case 0x02:                                  /* Connection Request */
        if (n < 4) {
            return;
        }
        stw_le_p(d + 2, lduw_le_p(q + 2));      /* (its source CID) */
        if (lduw_le_p(q) == 0x0001 && !s->sdp_cid) {        /* SDP */
            s->sdp_cid = lduw_le_p(q + 2);
            ours = SDP_CID;
        } else if (lduw_le_p(q) == 0x0019 &&
                   (!s->avdtp_cid[0] || !s->avdtp_cid[1])) {
            int k = s->avdtp_cid[0] ? 1 : 0;    /* AVDTP: its signalling,
                                                   then its media */
            s->avdtp_cid[k] = lduw_le_p(q + 2);
            ours = k ? AVDTP_MEDIA_CID : AVDTP_SIG_CID;
        } else if (lduw_le_p(q) == 0x0017 && !s->avctp_cid) {  /* AVCTP */
            s->avctp_cid = lduw_le_p(q + 2);
            s->avrcp_notify = -1;
            ours = AVCTP_CID;
        } else {
            stw_le_p(d + 4, lduw_le_p(q) == 0x0001 || lduw_le_p(q) == 0x0019 ||
                     lduw_le_p(q) == 0x0017 ?
                     0x0004 : 0x0002);          /* no resources; PSM not
                                                   supported */
            br_sig(s, 0x03, id, d, 8);
            return;
        }
        stw_le_p(d, ours);
        br_sig(s, 0x03, id, d, 8);              /* success */
        /* its own configuration: its MTU, 1000 (an SBC packet's room) */
        stw_le_p(d, lduw_le_p(q + 2));
        stw_le_p(d + 2, 0);
        d[4] = 0x01;
        d[5] = 2;
        stw_le_p(d + 6, 1000);
        br_sig(s, 0x04, id + 0x40, d, 8);
        break;
    case 0x04:                                  /* Configuration Request */
        if (n < 4) {
            return;
        }
        ours = lduw_le_p(q);                    /* (its channel: ours) */
        stw_le_p(d, ours == AVDTP_SIG_CID ? s->avdtp_cid[0] :
                    ours == AVDTP_MEDIA_CID ? s->avdtp_cid[1] :
                    ours == AVCTP_CID ? s->avctp_cid : s->sdp_cid);
        br_sig(s, 0x05, id, d, 6);              /* Configuration Response:
                                                   accepted */
        break;
    case 0x06:                                  /* Disconnection Request */
        if (n < 4) {
            return;
        }
        memcpy(d, q, 4);
        if (lduw_le_p(q) == SDP_CID) {
            s->sdp_cid = 0;
        } else if (lduw_le_p(q) == AVDTP_SIG_CID) {
            s->avdtp_cid[0] = 0;
        } else if (lduw_le_p(q) == AVDTP_MEDIA_CID) {
            s->avdtp_cid[1] = 0;
        } else if (lduw_le_p(q) == AVCTP_CID) {
            s->avctp_cid = 0;
            s->avrcp_notify = -1;
        }
        br_sig(s, 0x07, id, d, 4);
        break;
    case 0x08:                                  /* Echo Request */
        br_sig(s, 0x09, id, NULL, 0);
        break;
    case 0x0a:                                  /* Information Request */
        if (n < 2) {
            return;
        }
        stw_le_p(d, lduw_le_p(q));
        if (lduw_le_p(q) == 0x0002) {           /* extended features: */
            stl_le_p(d + 4, 0x80);              /* fixed channels */
            br_sig(s, 0x0b, id, d, 8);
        } else if (lduw_le_p(q) == 0x0003) {    /* fixed channels: */
            d[4] = 0x02;                        /* signalling */
            br_sig(s, 0x0b, id, d, 12);
        } else {
            stw_le_p(d + 2, 0x0001);            /* not supported */
            br_sig(s, 0x0b, id, d, 4);
        }
        break;
    case 0x03:                                  /* (Connection Response,
    case 0x05:                                     Configuration Response,
    case 0x07:                                     Disconnection Response:
    case 0x0b:                                     to its own) */
        break;
    default:
        stw_le_p(d, 0);                         /* Command Reject: not
                                                   understood */
        br_sig(s, 0x01, id, d, 2);
        break;
    }
}

/*
 * AVCTP (1.4) and AVRCP (1.6), the speaker's side: a target, category 2
 * (an amplifier), for AVRCP 1.4's absolute volume. Its UNIT INFO and
 * SUBUNIT INFO (a panel); PASS THROUGH's keys taken; of the vendor
 * dependent PDUs (the Bluetooth SIG's), GetCapabilities (its company,
 * the one event it has: VOLUME_CHANGED), RegisterNotification for that
 * (INTERIM, its volume) and SetAbsoluteVolume (ACCEPTED: what it is set
 * to, logged). Any other PDU is rejected (invalid command), another
 * profile's PID answered as invalid (IPID).
 */
static void avctp_send(MT7921State *s, uint8_t hdr, const uint8_t *f, int n)
{
    uint8_t r[64];

    r[0] = hdr;
    stw_be_p(r + 1, 0x110e);
    memcpy(r + 3, f, n);
    br_l2cap_send(s, s->avctp_cid, r, 3 + n);
}

static void avctp_rx(MT7921State *s, const uint8_t *q, int n)
{
    uint8_t f[40];
    uint8_t label, pdu;
    int m;

    if (n < 3 || (q[0] & 0x0e)) {               /* (a response, fragments) */
        return;
    }
    label = q[0] & 0xf0;
    if (lduw_be_p(q + 1) != 0x110e) {           /* another profile's: IPID */
        avctp_send(s, label | 0x03, NULL, 0);
        return;
    }
    q += 3;
    n -= 3;
    if (n < 3) {
        return;
    }
    m = MIN(n, (int)sizeof(f));
    memcpy(f, q, m);
    switch (q[2]) {
    case 0x30:                                  /* UNIT INFO */
    case 0x31:                                  /* SUBUNIT INFO */
        f[0] = 0x0c;                            /* STABLE */
        f[1] = 0xff;
        f[3] = 0x07;
        f[4] = 0x48;                            /* (a panel, unit 0) */
        f[5] = f[6] = f[7] = 0xff;
        m = 8;
        break;
    case 0x7c:                                  /* PASS THROUGH: a key */
        f[0] = 0x09;                            /* ACCEPTED */
        break;
    case 0x00:                                  /* VENDOR DEPENDENT */
        if (n < 10 || q[3] != 0x00 || q[4] != 0x19 || q[5] != 0x58) {
            f[0] = 0x08;                        /* NOT IMPLEMENTED */
            break;
        }
        pdu = q[6];
        f[7] = 0x00;                            /* (a single packet) */
        if (pdu == 0x10 && n >= 11 && q[10] == 0x02) {  /* GetCapabilities:
                                                           its company */
            f[0] = 0x0c;
            f[10] = 0x02;
            f[11] = 1;
            f[12] = 0x00;
            f[13] = 0x19;
            f[14] = 0x58;
            m = 15;
        } else if (pdu == 0x10 && n >= 11 && q[10] == 0x03) {  /* its events */
            f[0] = 0x0c;
            f[10] = 0x03;
            f[11] = 1;
            f[12] = 0x0d;                       /* VOLUME_CHANGED */
            m = 13;
        } else if (pdu == 0x31 && n >= 11 && q[10] == 0x0d) {
            f[0] = 0x0f;                        /* INTERIM: its volume */
            f[10] = 0x0d;
            f[11] = s->avrcp_volume;
            m = 12;
            s->avrcp_notify = label >> 4;
        } else if (pdu == 0x50 && n >= 11) {    /* SetAbsoluteVolume */
            s->avrcp_volume = q[10] & 0x7f;
            f[0] = 0x09;                        /* ACCEPTED */
            f[10] = s->avrcp_volume;
            m = 11;
            qemu_log("mt7921: the speaker's volume: %d of 127\n",
                     s->avrcp_volume);
        } else {
            f[0] = 0x0a;                        /* REJECTED: */
            f[10] = 0x00;                       /* invalid command */
            m = 11;
        }
        stw_be_p(f + 8, m - 10);
        break;
    default:
        f[0] = 0x08;                            /* NOT IMPLEMENTED */
        break;
    }
    avctp_send(s, label | 0x02, f, m);
}

/*
 * AVDTP's signalling, the speaker's side (AVDTP 1.3, A2DP's sink): one
 * stream end point, SEID 1, an audio sink taking SBC at any of its rates,
 * modes, blocks, subbands and allocations, bitpools 2 to 53. Each command
 * is accepted: discovery, its capabilities, the configuration the host
 * sets (kept, for GET_CONFIGURATION), open, start, suspend, close, abort,
 * delay reports; any other is rejected (general reject).
 */
static void avdtp_send(MT7921State *s, uint8_t hdr, uint8_t sig,
                       const uint8_t *d, int n)
{
    uint8_t b[32];

    b[0] = hdr;
    b[1] = sig;
    if (n) {
        memcpy(b + 2, d, n);
    }
    br_l2cap_send(s, s->avdtp_cid[0], b, 2 + n);
}

static void avdtp_sig_rx(MT7921State *s, const uint8_t *q, int n)
{
    /* its capabilities: media transport; SBC, everything, bitpool 2-53 */
    static const uint8_t caps[] = { 0x01, 0x00,
                                    0x07, 0x06, 0x00, 0x00,
                                    0xff, 0xff, 2, 53 };
    static const uint8_t sep[] = { 1 << 2, 0x08 };  /* SEID 1, free; audio,
                                                       a sink */
    uint8_t accept, sig;

    if (n < 2 || (q[0] & 0x0f) != 0) {          /* (a command, whole) */
        return;
    }
    accept = (q[0] & 0xf0) | 0x02;              /* (its transaction's) */
    sig = q[1] & 0x3f;
    switch (sig) {
    case 0x01:                                  /* DISCOVER */
        avdtp_send(s, accept, sig, sep, sizeof(sep));
        break;
    case 0x02:                                  /* GET_CAPABILITIES */
    case 0x0c:                                  /* GET_ALL_CAPABILITIES */
        avdtp_send(s, accept, sig, caps, sizeof(caps));
        break;
    case 0x03:                                  /* SET_CONFIGURATION */
        s->avdtp_conf_len = MIN(MAX(n - 4, 0), (int)sizeof(s->avdtp_conf));
        memcpy(s->avdtp_conf, q + 4, s->avdtp_conf_len);
        avdtp_send(s, accept, sig, NULL, 0);
        break;
    case 0x04:                                  /* GET_CONFIGURATION */
        avdtp_send(s, accept, sig, s->avdtp_conf, s->avdtp_conf_len);
        break;
    case 0x05:                                  /* RECONFIGURE */
    case 0x06:                                  /* OPEN */
    case 0x07:                                  /* START */
    case 0x08:                                  /* CLOSE */
    case 0x09:                                  /* SUSPEND */
    case 0x0a:                                  /* ABORT */
    case 0x0d:                                  /* DELAYREPORT */
        avdtp_send(s, accept, sig, NULL, 0);
        break;
    default:
        avdtp_send(s, (q[0] & 0xf0) | 0x01, sig, NULL, 0);  /* (general
                                                               reject) */
        break;
    }
}

/* a media packet: RTP (its CSRCs and extension skipped), SBC's one-byte
 * header, then SBC frames, which go to the "speaker" file as they come */
static void avdtp_media_rx(MT7921State *s, const uint8_t *q, int n)
{
    int h;

    if (n < 13 || q[0] >> 6 != 2) {             /* (RTP, version 2) */
        return;
    }
    h = 12 + 4 * (q[0] & 0x0f);
    if (q[0] & 0x10) {                          /* (an extension) */
        if (n < h + 4) {
            return;
        }
        h += 4 + 4 * lduw_be_p(q + h + 2);
    }
    if (n <= h + 1) {
        return;
    }
    if (s->speaker_fd >= 0 &&
        qemu_write_full(s->speaker_fd, q + h + 1, n - h - 1) != n - h - 1) {
        qemu_log_mask(LOG_GUEST_ERROR, "mt7921: speaker: cannot write\n");
    }
}

/* an ACL packet's data on the speaker's connection: an L2CAP PDU's */
static void br_acl_rx(MT7921State *s, uint16_t hdr, const uint8_t *q,
                      int len)
{
    uint16_t cid;

    if ((hdr >> 12 & 3) != 1) {                 /* (not a continuation) */
        s->br_l2rx_len = 0;
    }
    if (s->br_l2rx_len + len > sizeof(s->br_l2rx)) {
        s->br_l2rx_len = 0;
        return;
    }
    memcpy(s->br_l2rx + s->br_l2rx_len, q, len);
    s->br_l2rx_len += len;
    if (s->br_l2rx_len < 4 || s->br_l2rx_len < 4 + lduw_le_p(s->br_l2rx)) {
        return;
    }
    cid = lduw_le_p(s->br_l2rx + 2);
    if (cid == 1) {
        br_sig_rx(s, s->br_l2rx + 4, lduw_le_p(s->br_l2rx));
    } else if (cid == SDP_CID && s->sdp_cid) {
        sdp_rx(s, s->br_l2rx + 4, lduw_le_p(s->br_l2rx));
    } else if (cid == AVDTP_SIG_CID && s->avdtp_cid[0]) {
        avdtp_sig_rx(s, s->br_l2rx + 4, lduw_le_p(s->br_l2rx));
    } else if (cid == AVCTP_CID && s->avctp_cid) {
        avctp_rx(s, s->br_l2rx + 4, lduw_le_p(s->br_l2rx));
    } else if (cid == AVDTP_MEDIA_CID && s->avdtp_cid[1]) {
        avdtp_media_rx(s, s->br_l2rx + 4, lduw_le_p(s->br_l2rx));
    }
    s->br_l2rx_len = 0;
}

/*
 * A command on the speaker's connection, or about it: answered, and the
 * events that end it. False: not one of these.
 */
static bool br_command(MT7921State *s, uint16_t op, const uint8_t *p,
                       int plen)
{
    uint8_t e[24] = { 0 };
    bool on_conn = plen >= 2 && (lduw_le_p(p) & 0xfff) == BR_HANDLE &&
                   s->br_conn;
    bool of_it = plen >= 6 && is_speaker(p);

    switch (op) {
    case 0x0405:                                /* Create Connection */
    case 0x0419:                                /* Remote Name Request */
        if (!of_it) {
            return false;
        }
        if (s->br_page_op || (op == 0x0405 && s->br_conn)) {
            ev_cs(s, op, op == 0x0405 && s->br_conn ? 0x0b : 0x0c);
            return true;
        }
        ev_cs(s, op, 0);
        s->br_page_op = op & 0xff;
        timer_mod(s->br_page, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (op == 0x0405 ? 120 : 40) * SCALE_MS);
        return true;
    case 0x0408:                                /* Create Connection Cancel */
    case 0x041a:                                /* Remote Name Request
                                                   Cancel */
        if (!of_it) {
            return false;
        }
        e[0] = s->br_page_op ? 0 : 0x02;
        memcpy(e + 1, speaker_addr, 6);
        ev_cc(s, op, e, 7);
        if (s->br_page_op) {
            timer_del(s->br_page);
            memset(e, 0, sizeof(e));
            e[0] = 0x02;                        /* Unknown Connection ID */
            memcpy(e + (s->br_page_op == 0x05 ? 3 : 1), speaker_addr, 6);
            if (s->br_page_op == 0x05) {
                e[9] = 0x01;
                ev_put(s, 0x03, e, 11);
            } else {
                uint8_t r[255] = { 0x02 };

                memcpy(r + 1, speaker_addr, 6);
                ev_put(s, 0x07, r, 255);
            }
            s->br_page_op = 0;
        }
        return true;
    }
    if (!on_conn) {
        return false;
    }
    stw_le_p(e + 1, BR_HANDLE);
    switch (op) {
    case 0x0406:                                /* Disconnect */
        ev_cs(s, op, 0);
        e[3] = 0x16;                            /* (by the local host) */
        br_conn_drop(s);
        ev_put(s, 0x05, e, 4);                  /* Disconnection Complete */
        break;
    case 0x041b:                                /* Read Remote Features */
        ev_cs(s, op, 0);
        memcpy(e + 3, lmp_features, 8);
        ev_put(s, 0x0b, e, 11);
        break;
    case 0x041c:                                /* ... Extended Features:
                                                   page 1, the host's SSP */
        ev_cs(s, op, 0);
        e[3] = plen > 2 ? p[2] : 0;
        e[4] = 1;
        if (e[3] == 0) {
            memcpy(e + 5, lmp_features, 8);
        } else if (e[3] == 1) {
            e[5] = 0x01;
        }
        ev_put(s, 0x23, e, 13);
        break;
    case 0x041d:                                /* Read Remote Version */
        ev_cs(s, op, 0);
        e[3] = 0x09;                            /* (5.0) */
        stw_le_p(e + 4, 0xffff);
        stw_le_p(e + 6, 0x0001);
        ev_put(s, 0x0c, e, 8);
        break;
    case 0x041f:                                /* Read Clock Offset */
        ev_cs(s, op, 0);
        stw_le_p(e + 3, 0x1234);
        ev_put(s, 0x1c, e, 5);
        break;
    case 0x0411:                                /* Authentication Requested:
                                                   the host's link key? */
        ev_cs(s, op, 0);
        ev_put(s, 0x17, speaker_addr, 6);       /* Link Key Request */
        break;
    case 0x0413:                                /* Set Connection Encryption */
        ev_cs(s, op, 0);
        e[3] = plen > 2 ? p[2] : 1;
        ev_put(s, 0x08, e, 4);                  /* Encryption Change */
        break;
    case 0x0803:                                /* Sniff Mode */
        ev_cs(s, op, 0);
        e[3] = 2;
        stw_le_p(e + 4, plen >= 4 ? lduw_le_p(p + 2) : 0x0800);
        ev_put(s, 0x14, e, 6);                  /* Mode Change */
        break;
    case 0x0804:                                /* Exit Sniff Mode */
        ev_cs(s, op, 0);
        ev_put(s, 0x14, e, 6);
        break;
    case 0x0809:                                /* Role Discovery: central */
        ev_cc(s, op, e, 4);
        break;
    case 0x040f:                                /* Change Connection Packet
                                                   Type: as asked */
        ev_cs(s, op, 0);
        stw_le_p(e + 3, plen >= 4 ? lduw_le_p(p + 2) : 0xcc18);
        ev_put(s, 0x1d, e, 5);
        break;
    case 0x080d:                                /* Write Link Policy */
    case 0x0c37:                                /* Write Link Supervision
                                                   Timeout */
        ev_cc(s, op, e, 3);
        break;
    case 0x1405:                                /* Read RSSI */
        e[3] = (uint8_t)-50;
        ev_cc(s, op, e, 4);
        break;
    case 0x1408:                                /* Read Encryption Key Size */
        e[3] = 16;
        ev_cc(s, op, e, 4);
        break;
    default:
        return false;
    }
    return true;
}

/* SSP's commands, about the speaker: a link key, its pairing */
static bool br_pairing(MT7921State *s, uint16_t op, const uint8_t *p,
                       int plen)
{
    uint8_t e[24] = { 0 };

    if (plen < 6 || !is_speaker(p) || !s->br_conn) {
        return false;
    }
    memcpy(e + 1, speaker_addr, 6);
    switch (op) {
    case 0x040b:                                /* Link Key Request Reply:
                                                   one it remembers */
        ev_cc(s, op, e, 7);
        stw_le_p(e + 1, BR_HANDLE);
        ev_put(s, 0x06, e, 3);                  /* Authentication Complete */
        break;
    case 0x040c:                                /* ... Negative: pairing */
        ev_cc(s, op, e, 7);
        ev_put(s, 0x31, speaker_addr, 6);       /* IO Capability Request */
        break;
    case 0x042b:                                /* IO Capability Request
                                                   Reply */
        ev_cc(s, op, e, 7);
        memcpy(e, speaker_addr, 6);
        e[6] = 0x03;                            /* NoInputNoOutput */
        e[7] = 0;                               /* (no OOB data) */
        e[8] = 0x04;                            /* general bonding, no MITM */
        ev_put(s, 0x32, e, 9);                  /* IO Capability Response */
        stl_le_p(e + 6, 413131);                /* (its number, Just Works:
                                                   never shown) */
        ev_put(s, 0x33, e, 10);                 /* User Confirmation
                                                   Request */
        break;
    case 0x042c:                                /* User Confirmation
                                                   Request Reply */
        ev_cc(s, op, e, 7);
        ev_put(s, 0x36, e, 7);                  /* Simple Pairing Complete */
        memcpy(e, speaker_addr, 6);
        qemu_guest_getrandom_nofail(e + 6, 16);
        e[22] = 0x04;                           /* unauthenticated, P-192 */
        ev_put(s, 0x18, e, 23);                 /* Link Key Notification */
        memset(e, 0, sizeof(e));
        stw_le_p(e + 1, BR_HANDLE);
        ev_put(s, 0x06, e, 3);                  /* Authentication Complete */
        break;
    case 0x042d:                                /* ... Negative */
    case 0x0434:                                /* IO Capability Request
                                                   Negative Reply */
        ev_cc(s, op, e, 7);
        e[0] = 0x05;                            /* Authentication Failure */
        ev_put(s, 0x36, e, 7);
        e[0] = 0x05;
        stw_le_p(e + 1, BR_HANDLE);
        ev_put(s, 0x06, e, 3);
        break;
    default:
        return false;
    }
    return true;
}

/* an HCI command: what it asks, answered */
static void hci_command(MT7921State *s, const uint8_t *pkt, int len)
{
    uint16_t op;
    const uint8_t *p;
    uint8_t r[255] = { 0 };                     /* status 0, then ... */
    int plen;

    if (len < 3) {
        return;
    }
    op = lduw_le_p(pkt);
    plen = MIN(pkt[2], len - 3);
    p = pkt + 3;

    if (br_command(s, op, p, plen) || br_pairing(s, op, p, plen)) {
        return;                                 /* (the speaker's) */
    }
    switch (op) {
    /* ---- link control */
    case 0x0401:                                /* Inquiry */
        if (plen < 5) {
            ev_cs(s, op, 0x12);
            break;
        }
        ev_cs(s, op, 0);
        timer_mod(s->inquiry, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)MAX(p[3], 1) * 1280 * SCALE_MS);
        timer_mod(s->inq_result, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  300 * SCALE_MS);              /* (the speaker found) */
        break;
    case 0x0402:                                /* Inquiry Cancel */
        timer_del(s->inquiry);
        timer_del(s->inq_result);
        ev_cc_status(s, op, 0);
        break;
    case 0x0405:                                /* Create Connection */
    case 0x0419:                                /* Remote Name Request */
        if (plen < 6 || s->page_op) {
            ev_cs(s, op, s->page_op ? 0x0c : 0x12);
            break;
        }
        ev_cs(s, op, 0);
        page_start(s, op & 0xff, p);
        break;
    case 0x0408:                                /* Create Connection Cancel */
    case 0x041a:                                /* Remote Name Request Cancel */
        if (plen < 6 || s->page_op != ((op & 0xff) == 0x08 ? 0x05 : 0x19) ||
            memcmp(p, s->page_addr, 6)) {
            r[0] = 0x02;                        /* (nothing of that) */
            memcpy(r + 1, p, MIN(plen, 6));
            ev_cc(s, op, r, 7);
            break;
        }
        memcpy(r + 1, p, 6);
        ev_cc(s, op, r, 7);
        timer_del(s->page);
        {
            uint8_t e[255] = { 0x02 };          /* Unknown Connection ID */

            if (s->page_op == 0x05) {
                memcpy(e + 3, s->page_addr, 6);
                e[9] = 0x01;
                ev_put(s, 0x03, e, 11);
            } else {
                memcpy(e + 1, s->page_addr, 6);
                ev_put(s, 0x07, e, 255);
            }
        }
        s->page_op = 0;
        break;
    case 0x0406:                                /* Disconnect */
    case 0x041d:                                /* Read Remote Version */
    case 0x041b:                                /* Read Remote Features */
    case 0x041c:                                /* ... Extended Features */
    case 0x2013:                                /* LE Connection Update */
    case 0x2016:                                /* LE Read Remote Features */
        if (plen < 2 || (lduw_le_p(p) & 0xfff) != LE_HANDLE ||
            !s->le_conn || op == 0x041b || op == 0x041c) {
            ev_cs(s, op, 0x02);                 /* (no connection: but the
                                                   sensor's, LE) */
            break;
        }
        ev_cs(s, op, 0);
        le_conn_cmd(s, op, p, plen);
        break;

    /* ---- link policy */
    case 0x080e:                                /* Read Default Link Policy */
        ev_cc(s, op, r, 3);
        break;
    case 0x080f:                                /* Write Default Link Policy */
        ev_cc_status(s, op, 0);
        break;

    /* ---- controller and baseband */
    case 0x0c03:                                /* Reset */
        controller_reset(s);
        ev_cc_status(s, op, 0);
        break;
    case 0x0c0d:                                /* Read Stored Link Key */
        stw_le_p(r + 1, 8);                     /* (room for 8, none) */
        ev_cc(s, op, r, 5);
        break;
    case 0x0c12:                                /* Delete Stored Link Key */
        ev_cc(s, op, r, 3);
        break;
    case 0x0c13:                                /* Write Local Name */
        memset(s->name, 0, sizeof(s->name));
        memcpy(s->name, p, MIN(plen, 248));
        ev_cc_status(s, op, 0);
        break;
    case 0x0c14:                                /* Read Local Name */
        memcpy(r + 1, s->name, 248);
        ev_cc(s, op, r, 249);
        break;
    case 0x0c15:                                /* Read Connection Accept
                                                   Timeout */
        stw_le_p(r + 1, 0x1f40);
        ev_cc(s, op, r, 3);
        break;
    case 0x0c17:                                /* Read Page Timeout */
        stw_le_p(r + 1, s->page_timeout);
        ev_cc(s, op, r, 3);
        break;
    case 0x0c18:                                /* Write Page Timeout */
        if (plen >= 2) {
            s->page_timeout = MAX(lduw_le_p(p), 1);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x0c19:                                /* Read Scan Enable */
        r[1] = s->scan_enable;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c1a:                                /* Write Scan Enable */
        s->scan_enable = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c1b:                                /* Read Page Scan Activity */
        stw_le_p(r + 1, 0x0800);
        stw_le_p(r + 3, 0x0012);
        ev_cc(s, op, r, 5);
        break;
    case 0x0c1d:                                /* Read Inquiry Scan Activity */
        stw_le_p(r + 1, 0x1000);
        stw_le_p(r + 3, 0x0012);
        ev_cc(s, op, r, 5);
        break;
    case 0x0c1f:                                /* Read Authentication Enable */
        r[1] = s->auth_enable;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c20:                                /* Write Authentication
                                                   Enable */
        s->auth_enable = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c23:                                /* Read Class of Device */
        memcpy(r + 1, s->cod, 3);
        ev_cc(s, op, r, 4);
        break;
    case 0x0c24:                                /* Write Class of Device */
        memcpy(s->cod, p, MIN(plen, 3));
        ev_cc_status(s, op, 0);
        break;
    case 0x0c25:                                /* Read Voice Setting */
        stw_le_p(r + 1, s->voice_setting);
        ev_cc(s, op, r, 3);
        break;
    case 0x0c26:                                /* Write Voice Setting */
        if (plen >= 2) {
            s->voice_setting = lduw_le_p(p);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x0c38:                                /* Read Number of Supported
                                                   IAC */
        r[1] = 1;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c39:                                /* Read Current IAC LAP */
        r[1] = 1;
        r[2] = 0x33, r[3] = 0x8b, r[4] = 0x9e;  /* the GIAC */
        ev_cc(s, op, r, 5);
        break;
    case 0x0c42:                                /* Read Inquiry Scan Type */
        r[1] = s->inquiry_scan_type;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c43:                                /* Write Inquiry Scan Type */
        s->inquiry_scan_type = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c44:                                /* Read Inquiry Mode */
        r[1] = s->inquiry_mode;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c45:                                /* Write Inquiry Mode */
        s->inquiry_mode = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c46:                                /* Read Page Scan Type */
        r[1] = s->page_scan_type;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c47:                                /* Write Page Scan Type */
        s->page_scan_type = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c51:                                /* Read Extended Inquiry
                                                   Response */
        r[1] = s->eir_fec;
        memcpy(r + 2, s->eir, 240);
        ev_cc(s, op, r, 242);
        break;
    case 0x0c52:                                /* Write Extended Inquiry
                                                   Response */
        if (plen >= 1) {
            s->eir_fec = p[0];
            memset(s->eir, 0, sizeof(s->eir));
            memcpy(s->eir, p + 1, MIN(plen - 1, 240));
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x0c55:                                /* Read Simple Pairing Mode */
        r[1] = s->ssp_mode;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c56:                                /* Write Simple Pairing Mode */
        s->ssp_mode = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c57:                                /* Read Local OOB Data */
    case 0x0c7d:                                /* ... Extended Data */
        qemu_guest_getrandom_nofail(r + 1, op == 0x0c57 ? 32 : 64);
        ev_cc(s, op, r, op == 0x0c57 ? 33 : 65);
        break;
    case 0x0c58:                                /* Read Inquiry Response TX
                                                   Power Level */
        r[1] = 0;                               /* 0 dBm */
        ev_cc(s, op, r, 2);
        break;
    case 0x0c5a:                                /* Read Default Erroneous
                                                   Data Reporting */
        r[1] = s->err_reporting;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c5b:                                /* Write ... */
        s->err_reporting = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c6c:                                /* Read LE Host Support */
        r[1] = s->le_host;
        ev_cc(s, op, r, 3);
        break;
    case 0x0c6d:                                /* Write LE Host Support */
        s->le_host = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c79:                                /* Read Secure Connections
                                                   Host Support */
        r[1] = s->sc_host;
        ev_cc(s, op, r, 2);
        break;
    case 0x0c7a:                                /* Write ... */
        s->sc_host = plen ? p[0] : 0;
        ev_cc_status(s, op, 0);
        break;
    case 0x0c01:                                /* Set Event Mask */
    case 0x0c05:                                /* Set Event Filter */
    case 0x0c16:                                /* Write Connection Accept
                                                   Timeout */
    case 0x0c1c:                                /* Write Page Scan Activity */
    case 0x0c1e:                                /* Write Inquiry Scan
                                                   Activity */
    case 0x0c2f:                                /* Write Synchronous Flow
                                                   Control Enable */
    case 0x0c31:                                /* Set Controller To Host
                                                   Flow Control */
    case 0x0c33:                                /* Host Buffer Size */
    case 0x0c3a:                                /* Write Current IAC LAP */
    case 0x0c63:                                /* Set Event Mask Page 2 */
        ev_cc_status(s, op, 0);
        break;

    /* ---- informational */
    case 0x1001:                                /* Read Local Version */
        r[1] = 0x0b;                            /* HCI 5.2 */
        stw_le_p(r + 2, 0x0000);
        r[4] = 0x0b;                            /* LMP 5.2 */
        stw_le_p(r + 5, 70);                    /* MediaTek */
        stw_le_p(r + 7, 0x2209);
        ev_cc(s, op, r, 9);
        break;
    case 0x1002:                                /* Read Local Supported
                                                   Commands */
        for (int i = 0; i < ARRAY_SIZE(supported_cmds); i++) {
            r[1 + supported_cmds[i][0]] |= 1 << supported_cmds[i][1];
        }
        ev_cc(s, op, r, 65);
        break;
    case 0x1003:                                /* Read Local Supported
                                                   Features */
        memcpy(r + 1, lmp_features, 8);
        ev_cc(s, op, r, 9);
        break;
    case 0x1004:                                /* Read Local Extended
                                                   Features */
        r[1] = plen ? p[0] : 0;
        r[2] = 2;                               /* (pages 0-2) */
        if (r[1] == 0) {
            memcpy(r + 3, lmp_features, 8);
        } else if (r[1] == 1) {                 /* the host's */
            r[3] = (s->ssp_mode ? 0x01 : 0) | (s->le_host ? 0x02 : 0) |
                   (s->sc_host ? 0x08 : 0);
        } else if (r[1] == 2) {
            r[4] = 0x03;                        /* SC, ping */
        }
        ev_cc(s, op, r, 11);
        break;
    case 0x1005:                                /* Read Buffer Size */
        stw_le_p(r + 1, 1021);                  /* ACL */
        r[3] = 255;                             /* SCO */
        stw_le_p(r + 4, 8);
        stw_le_p(r + 6, 4);
        ev_cc(s, op, r, 8);
        break;
    case 0x1009:                                /* Read BD_ADDR */
        memcpy(r + 1, s->bdaddr, 6);
        ev_cc(s, op, r, 7);
        break;
    case 0x100b:                                /* Read Local Supported
                                                   Codecs */
        r[1] = 3;                               /* CVSD, transparent, mSBC */
        r[2] = 0x02, r[3] = 0x03, r[4] = 0x05;
        r[5] = 0;                               /* (no vendor's) */
        ev_cc(s, op, r, 6);
        break;

    /* ---- LE */
    case 0x2002:                                /* LE Read Buffer Size */
        stw_le_p(r + 1, 251);
        r[3] = 8;
        ev_cc(s, op, r, 4);
        break;
    case 0x2003:                                /* LE Read Local Supported
                                                   Features */
        memcpy(r + 1, le_features, 8);
        ev_cc(s, op, r, 9);
        break;
    case 0x2007:                                /* LE Read Advertising
                                                   Channel TX Power */
        r[1] = 0;
        ev_cc(s, op, r, 2);
        break;
    case 0x200d:                                /* LE Create Connection */
        if (s->le_connecting) {
            ev_cs(s, op, 0x0c);
            break;
        }
        s->le_connecting = true;                /* (until made, or
                                                   cancelled) */
        ev_cs(s, op, 0);
        /* the sensor: asked for, or in the accept list asked to use */
        if (plen >= 21 && !s->le_conn &&
            (p[4] ? s->le_accept_sensor : !memcmp(p + 6, sensor_addr, 6))) {
            s->le_conn_params[0] = lduw_le_p(p + 15);   /* (the longest) */
            s->le_conn_params[1] = lduw_le_p(p + 17);
            s->le_conn_params[2] = lduw_le_p(p + 19);
            timer_mod(s->le_conn_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 30 * SCALE_MS);
        }
        break;
    case 0x200e:                                /* LE Create Connection
                                                   Cancel */
        if (!s->le_connecting) {
            ev_cc_status(s, op, 0x0c);
            break;
        }
        s->le_connecting = false;
        timer_del(s->le_conn_timer);
        ev_cc_status(s, op, 0);
        le_conn_complete(s, 0x02);              /* (Unknown Connection ID) */
        break;
    case 0x200f:                                /* LE Read Filter Accept List
                                                   Size */
        r[1] = 16;
        ev_cc(s, op, r, 2);
        break;
    case 0x2018:                                /* LE Rand */
        qemu_guest_getrandom_nofail(r + 1, 8);
        ev_cc(s, op, r, 9);
        break;
    case 0x201c:                                /* LE Read Supported States */
        memcpy(r + 1, le_states, 8);
        ev_cc(s, op, r, 9);
        break;
    case 0x2023:                                /* LE Read Suggested Default
                                                   Data Length */
        stw_le_p(r + 1, 27);
        stw_le_p(r + 3, 328);
        ev_cc(s, op, r, 5);
        break;
    case 0x202a:                                /* LE Read Resolving List
                                                   Size */
        r[1] = 16;
        ev_cc(s, op, r, 2);
        break;
    case 0x202f:                                /* LE Read Maximum Data
                                                   Length */
        stw_le_p(r + 1, 251);
        stw_le_p(r + 3, 2120);
        stw_le_p(r + 5, 251);
        stw_le_p(r + 7, 2120);
        ev_cc(s, op, r, 9);
        break;
    case 0x204b:                                /* LE Read Transmit Power */
        r[1] = (uint8_t)-20;
        r[2] = 10;
        ev_cc(s, op, r, 3);
        break;
    case 0x200c:                                /* LE Set Scan Enable: the
                                                   beacon in it */
        if (plen && p[0]) {
            s->le_scan_dup = plen > 1 && p[1];
            timer_mod(s->beacon_ble, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      200 * SCALE_MS);
        } else {
            timer_del(s->beacon_ble);
        }
        s->le_scan_on = plen && p[0];           /* (the air's, a new scan's
                                                   duplicates forgotten) */
        g_hash_table_remove_all(s->le_seen);
        ev_cc_status(s, op, 0);
        break;
    case 0x200b:                                /* LE Set Scan Parameters */
        s->le_scan_active = plen && p[0] == 0x01;
        ev_cc_status(s, op, 0);
        break;
    case 0x2010:                                /* LE Clear Filter Accept
                                                   List */
        s->le_accept_sensor = false;
        ev_cc_status(s, op, 0);
        break;
    case 0x2011:                                /* LE Add Device To ... */
    case 0x2012:                                /* LE Remove Device From ... */
        if (plen >= 7 && !memcmp(p + 1, sensor_addr, 6)) {
            s->le_accept_sensor = op == 0x2011;
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x2001:                                /* LE Set Event Mask */
        if (plen >= 8) {
            memcpy(s->le_evmask, p, 8);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x2005:                                /* LE Set Random Address */
        if (plen >= 6) {
            memcpy(s->le_rand, p, 6);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x2006:                                /* LE Set Advertising
                                                   Parameters: its interval
                                                   (the least), type, own
                                                   address's type */
        if (plen >= 6) {
            s->le_adv_int = lduw_le_p(p);
            s->le_adv_type = p[4];
            s->le_own_type = p[5];
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x2008:                                /* LE Set Advertising Data */
    case 0x2009:                                /* LE Set Scan Response Data */
        if (plen >= 1) {
            uint8_t n = MIN(MIN(p[0], 31), plen - 1);

            memcpy(op == 0x2008 ? s->le_adv_data : s->le_rsp_data, p + 1, n);
            *(op == 0x2008 ? &s->le_adv_len : &s->le_rsp_len) = n;
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x200a:                                /* LE Set Advertising Enable:
                                                   onto the air, if it is
                                                   on one */
        s->le_adv_on = plen && p[0];
        if (s->le_adv_on) {
            timer_mod(s->le_adv, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      SCALE_MS);
        } else {
            timer_del(s->le_adv);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0x2024:                                /* LE Write Suggested Default
                                                   Data Length */
    case 0x2027:                                /* LE Add Device To
                                                   Resolving List */
    case 0x2028:                                /* LE Remove Device From ... */
    case 0x2029:                                /* LE Clear Resolving List */
    case 0x202d:                                /* LE Set Address Resolution
                                                   Enable */
    case 0x202e:                                /* LE Set RPA Timeout */
    case 0x2031:                                /* LE Set Default PHY */
    case 0x204e:                                /* LE Set Privacy Mode */
        ev_cc_status(s, op, 0);
        break;

    /* ---- MediaTek's */
    case 0xfc1a:                                /* its BD_ADDR, set */
        if (plen >= 6) {
            memcpy(s->bdaddr, p, 6);
        }
        ev_cc_status(s, op, 0);
        break;
    case 0xfd98:                                /* ISO over interface 2's
                                                   interrupt endpoints, set */
        ev_cc_status(s, op, 0);
        break;
    default:
        qemu_log_mask(LOG_UNIMP | LOG_GUEST_ERROR, "mt7921: HCI command "
                      "0x%04x (%d bytes) not answered but as unknown\n",
                      op, plen);
        ev_cc_status(s, op, 0x01);              /* Unknown HCI Command */
        break;
    }
}

/* ------------------------------------------------------------ WMT */

static void wmt_reply(MT7921State *s, uint8_t op, uint8_t flag,
                      const uint8_t *data, int n)
{
    uint8_t *e = s->wmt;

    e[0] = HCI_EV_WMT;
    e[1] = 5 + n;
    e[2] = 2;                                   /* (the chip's to the host) */
    e[3] = op;
    stw_le_p(e + 4, 1 + n);
    e[6] = flag;
    memcpy(e + 7, data, n);
    s->wmt_len = 7 + n;
}

/* a WMT command (HCI command 0xfc6f's parameters): dir, op, dlen, flag,
 * its data */
static void wmt_command(MT7921State *s, const uint8_t *c, int len)
{
    uint8_t op, flag, st[2];

    if (len < 5) {
        return;
    }
    op = c[1];
    flag = c[4];
    switch (op) {
    case WMT_PATCH_DWNLD:
        if (!flag) {                            /* a section's query */
            wmt_reply(s, op, s->patched ? 2 : 0, NULL, 0);
        } else {                                /* its data: start,
                                                   continue, end */
            if (flag == 3) {
                s->dl_sections++;
            }
            wmt_reply(s, op, 0, NULL, 0);
        }
        break;
    case WMT_FUNC_CTRL:
        if (flag == 4) {                        /* a query */
            stw_be_p(st, s->bt_on ? 0x404 : 0x0);
            wmt_reply(s, op, 0, st, 2);
            break;
        }
        s->bt_on = len > 5 && c[5];
        if (s->bt_on && s->dl_sections) {
            s->patched = true;                  /* (its sections are in) */
        }
        wmt_reply(s, op, 0, NULL, 0);
        break;
    case WMT_SEMAPHORE:
        wmt_reply(s, op, s->patched ? 1 : 2, NULL, 0);
        break;
    default:
        qemu_log_mask(LOG_UNIMP | LOG_GUEST_ERROR, "mt7921: WMT op 0x%02x: "
                      "an empty answer\n", op);
        wmt_reply(s, op, 0, NULL, 0);
        break;
    }
}

/* ------------------------------------------------- the chip's registers */

static void wifi_reset(MT7921State *s);

static uint32_t reg_get(MT7921State *s, uint32_t a)
{
    return GPOINTER_TO_UINT(g_hash_table_lookup(s->regs,
                                                GUINT_TO_POINTER(a)));
}

/* MIB's busy time (SDR9) or other BSSs' airtime (RMAC's AIRTIME14), us
 * since it was last read, which clears it: while the sniffer is on, the
 * airtime of what it hears, and a share of the time from networks too far
 * to be heard (6 % on 2.4 GHz, 2 % on 5 GHz); else none */
static uint32_t air_mib(MT7921State *s, uint64_t *us, int64_t *at)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t v = *us;

    if (s->sniffing && *at) {
        v += (now - *at) / SCALE_US * (s->sniff_ch > 14 ? 2 : 6) / 100;
    }
    *us = 0;
    *at = now;
    return MIN(v, 0xffffff);
}

/* what a register reads: what was written, but for these */
static uint32_t mt7921_reg(MT7921State *s, uint32_t a)
{
    switch (a) {
    case 0x820e5000:                            /* RMAC's RFCR */
        return s->rfcr;
    case 0x820ed02c:                            /* MIB's SDR9: busy, us */
        return air_mib(s, &s->air_busy, &s->air_busy_at);
    case 0x820e53b8:                            /* RMAC's AIRTIME14: other
                                                   BSSs', us */
        return air_mib(s, &s->air_obss, &s->air_obss_at);
    case 0x70010200:                            /* its ID */
        return 0x7961;
    case 0x70010204:                            /* its revision */
        return 0x10;
    case 0x80021004:                            /* (Bluetooth's) its
                                                   firmware's version: _1_2 */
        return 0x00000001;
    case 0x70002510:                            /* MTK_BT_MISC: reset done */
        return 0x100;
    case 0x7c0600f0:                            /* CONN_ON_MISC */
        return s->conn_on_misc;
    case 0x7c024208:                            /* WFDMA's GLO_CFG: its DMA */
        return reg_get(s, a) & ~(BIT(1) | BIT(3));      /* never busy */
    case 0x74000018:                            /* UDMA's WLCFG_0: ... */
        return reg_get(s, a) & ~(BIT(30) | BIT(31));
    case 0x74000a20:                            /* WFSYS: its init done */
        return reg_get(s, a) | BIT(22);
    case 0x820d4230:                            /* WTBL update: never busy */
        return reg_get(s, a) & ~BIT(31);
    default: {
        uint32_t v;

        if (a >= 0x820d8000 && a < 0x820d8000 + 20 * 0x100 &&
            (a & 0xff) == 0x78) {               /* a WTBL's DW30: the ack's */
            return 0x8282;                      /* RCPI (-42 dBm) */
        }
        if (mt7921_sdr_read(s->sdr, a, &v)) {   /* (BirriaSDR's) */
            return v;
        }
        return reg_get(s, a);
    }
    }
}

static void mt7921_reg_write(MT7921State *s, uint32_t a, uint32_t v)
{
    uint32_t old = reg_get(s, a);

    g_hash_table_insert(s->regs, GUINT_TO_POINTER(a), GUINT_TO_POINTER(v));
    if (a == 0x70002600 && (old & 1) && !(v & 1)) {    /* WF_SUBSYS_RST, */
        wifi_reset(s);                                  /* pulsed */
    }
    if (a == 0x820e5000) {                      /* RMAC's RFCR */
        s->rfcr = v;
    }
    if (a == 0x7c0531c8) {                      /* the configuration */
        s->burst = v & 0xff;                    /* descriptor's RAM copy:
                                                   0x84's companion */
    }
    mt7921_sdr_write(s->sdr, a, v);
}

/* --------------------------------------------------- its Wi-Fi's MCU */

#define WIFI_Q_MAX      256                 /* transfers waiting, at most */
#define SCAN_NS         (1500 * SCALE_MS)   /* a scan's length */

/* the IN endpoint the MCU's events go to: 0x84 once WFDMA's HOST_CONFIG
 * says so (USB_RXEVT_EP4_EN), else 0x85 */
static int wifi_event_ep(MT7921State *s)
{
    return reg_get(s, 0x7c027030) & BIT(6) ? 4 : 5;
}

/* a transfer for IN 0x84 (@q 0) or 0x85 (1): a header, a body */
static void wifi_in(MT7921State *s, int q, const void *h, int hn,
                    const void *b, int bn)
{
    GByteArray *e;

    if (g_queue_get_length(&s->wq[q]) >= WIFI_Q_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "mt7921: Wi-Fi transfers not taken: "
                      "one dropped\n");
        return;
    }
    e = g_byte_array_sized_new(hn + bn);
    g_byte_array_append(e, h, hn);
    if (bn) {
        g_byte_array_append(e, b, bn);
    }
    g_queue_push_tail(&s->wq[q], e);
    usb_wakeup(usb_ep_get(USB_DEVICE(s), USB_TOKEN_IN, q ? 5 : 4), 0);
}

/* an event: its RXD (type 7, the exact length) and header (@28 eid, @29
 * the command's seq, @30 its option, @32 ext_eid, or a status), its
 * payload at @36 */
static void wifi_event_opt(MT7921State *s, uint8_t eid, uint8_t seq,
                           uint8_t option, uint8_t b32, const void *pl, int n)
{
    uint8_t h[36] = { 0 };

    stl_le_p(h, 0x38000000 | (36 + n));
    stw_le_p(h + 24, 36 + n - 24);
    h[28] = eid;
    h[29] = seq;
    h[30] = option;
    h[32] = b32;
    wifi_in(s, wifi_event_ep(s) == 4 ? 0 : 1, h, 36, pl, n);
}

static void wifi_event(MT7921State *s, uint8_t eid, uint8_t seq, uint8_t b32,
                       const void *pl, int n)
{
    wifi_event_opt(s, eid, seq, 0, b32, pl, n);
}

static void wifi_flush(MT7921State *s)
{
    GByteArray *e;

    for (int q = 0; q < 2; q++) {
        while ((e = g_queue_pop_head(&s->wq[q]))) {
            g_byte_array_free(e, true);
        }
    }
}

/* the WFSYS reset (a pulse on WF_SUBSYS_RST): its MCU back in its ROM,
 * with the ROM's patch still in (only a power cycle clears that) */
static void wifi_reset(MT7921State *s)
{
    s->conn_on_misc = 1;                        /* (powered, nothing on) */
    mt7921_sdr_reset(s->sdr, false);
    wifi_flush(s);
    timer_del(s->scan);
    timer_del(s->beacon);
    timer_del(s->ap_reply);
    timer_del(s->eapol);
    timer_del(s->air);
    timer_del(s->oap_beacon);
    s->sta_state = AP_NONE;
    s->sta_secure = false;
    s->sae_state = SAE_NONE;
    s->sniffing = false;
    s->oap_on = false;
    s->devs = 0;
    s->rfcr = 0;
}

static void scan_done(void *opaque)
{
    MT7921State *s = opaque;
    uint8_t done[476] = { 0 };                  /* (no network found) */

    wifi_event(s, 0x0d, 0, 0, done, sizeof(done));      /* SCAN_DONE */
}

/* ------------------------------------------------- the access point */

static bool ap_on(MT7921State *s)
{
    return s->nic && qemu_get_queue(s->nic)->peer;
}

/* its networks (AP_NETS): 0, open (2.4 GHz, 802.11n); 1, WPA2 beside it
 * (with a passphrase); 2, open on 5 GHz (802.11ax); 3, WPA3 beside that
 * (the same passphrase) */
#define AP_WPA2         1
#define AP_5G           2
#define AP_WPA3         3

/* (a network with a passphrase: its frames protected once its handshake
 * is done) */
static bool ap_secure(int i)
{
    return i == AP_WPA2 || i == AP_WPA3;
}

/* (on 5 GHz, 802.11ax) */
static bool ap_five(int i)
{
    return i == AP_5G || i == AP_WPA3;
}

static bool ap_net_on(MT7921State *s, int i)
{
    return !ap_secure(i) || (s->ap_psk && *s->ap_psk);
}

static const uint8_t *ap_bssid(MT7921State *s, int i)
{
    return i == AP_WPA3 ? s->bssid3 : i == AP_5G ? s->bssid5 :
           i == AP_WPA2 ? s->bssid2 : s->bssid;
}

static uint8_t ap_chan_of(MT7921State *s, int i)
{
    return ap_five(i) ? s->ap_chan5 : s->ap_chan;
}

/* its capability: ESS; on 2.4 GHz short preamble and slot; privacy */
static uint16_t ap_capab(int i)
{
    return (ap_five(i) ? 0x0001 : 0x0421) | (ap_secure(i) ? 0x0010 : 0);
}

/* the network whose BSSID @a is (a frame's addr1, or the AP's addr2), or
 * -1 */
static int ap_net_of(MT7921State *s, const uint8_t *a)
{
    for (int i = 0; i < AP_NETS; i++) {
        if (ap_net_on(s, i) && !memcmp(a, ap_bssid(s, i), 6)) {
            return i;
        }
    }
    return -1;
}

/* the station's frames may pass to the uplink, and back: associated, and
 * on the WPA2 network its handshake done */
static bool ap_port_open(MT7921State *s)
{
    return s->sta_state == AP_ASSOC &&
           (!ap_secure(s->sta_bss) || s->sta_secure);
}

/* ------------------------------------------------- WPA2's cryptography */

static void hmac_sha1(const uint8_t *key, int kn, const uint8_t *a, int an,
                      const uint8_t *b, int bn, uint8_t out[20])
{
    GHmac *h = g_hmac_new(G_CHECKSUM_SHA1, key, kn);
    gsize l = 20;

    g_hmac_update(h, a, an);
    if (bn) {
        g_hmac_update(h, b, bn);
    }
    g_hmac_get_digest(h, out, &l);
    g_hmac_unref(h);
}

/* PBKDF2 with HMAC-SHA1: WPA2's PMK, from the passphrase and the SSID */
static void pbkdf2_sha1(const char *pass, const char *salt, int iters,
                        uint8_t *out, int on)
{
    int pn = strlen(pass), sn = strlen(salt);
    uint8_t u[20], x[20], blk[4];

    for (int b = 1, pos = 0; pos < on; b++, pos += 20) {
        stl_be_p(blk, b);
        hmac_sha1((const uint8_t *)pass, pn, (const uint8_t *)salt, sn,
                  blk, 4, u);
        memcpy(x, u, 20);
        for (int i = 1; i < iters; i++) {
            hmac_sha1((const uint8_t *)pass, pn, u, 20, NULL, 0, u);
            for (int j = 0; j < 20; j++) {
                x[j] ^= u[j];
            }
        }
        memcpy(out + pos, x, MIN(20, on - pos));
    }
}

/* the PRF (IEEE 802.11's, HMAC-SHA1): @label, 0, @data, a counter */
static void wpa_prf(const uint8_t *key, const char *label,
                    const uint8_t *data, int dn, uint8_t *out, int on)
{
    uint8_t m[128], d[20];
    int ln = strlen(label) + 1;                 /* (its 0 too) */

    memcpy(m, label, ln);
    memcpy(m + ln, data, dn);
    for (int i = 0, pos = 0; pos < on; i++, pos += 20) {
        m[ln + dn] = i;
        hmac_sha1(key, 32, m, ln + dn + 1, NULL, 0, d);
        memcpy(out + pos, d, MIN(20, on - pos));
    }
}

/* AES-128-CMAC (RFC 4493): AKM 8's EAPOL-Key MICs */
static void aes_cmac(const uint8_t *key, const uint8_t *m, int n,
                     uint8_t out[16])
{
    uint8_t l[16] = { 0 }, k1[16], k2[16], x[16] = { 0 }, last[16];
    int nb = MAX((n + 15) / 16, 1);
    bool whole = n && n % 16 == 0;
    AES_KEY k;

    AES_set_encrypt_key(key, 128, &k);
    AES_encrypt(l, l, &k);
    for (int i = 0; i < 16; i++) {      /* the subkeys: L << 1, then K1 << 1 */
        k1[i] = l[i] << 1 | (i < 15 ? l[i + 1] >> 7 : 0);
    }
    k1[15] ^= l[0] & 0x80 ? 0x87 : 0;
    for (int i = 0; i < 16; i++) {
        k2[i] = k1[i] << 1 | (i < 15 ? k1[i + 1] >> 7 : 0);
    }
    k2[15] ^= k1[0] & 0x80 ? 0x87 : 0;
    for (int b = 0; b < nb - 1; b++) {
        for (int i = 0; i < 16; i++) {
            x[i] ^= m[16 * b + i];
        }
        AES_encrypt(x, x, &k);
    }
    memset(last, 0, 16);
    memcpy(last, m + 16 * (nb - 1), n - 16 * (nb - 1));
    if (!whole) {
        last[n - 16 * (nb - 1)] = 0x80;
    }
    for (int i = 0; i < 16; i++) {
        x[i] ^= last[i] ^ (whole ? k1[i] : k2[i]);
    }
    AES_encrypt(x, out, &k);
}

/* AES key wrap (RFC 3394) of @n bytes (a multiple of 8) with @kek */
static void aes_wrap(const uint8_t *kek, const uint8_t *in, int n,
                     uint8_t *out)
{
    AES_KEY k;
    uint8_t a[8], b[16], c[16];
    int blocks = n / 8;

    AES_set_encrypt_key(kek, 128, &k);
    memset(a, 0xa6, 8);
    memcpy(out + 8, in, n);
    for (int j = 0; j < 6; j++) {
        for (int i = 1; i <= blocks; i++) {
            uint64_t tt = (uint64_t)blocks * j + i;

            memcpy(b, a, 8);
            memcpy(b + 8, out + 8 * i, 8);
            AES_encrypt(b, c, &k);
            for (int x = 0; x < 8; x++) {
                a[x] = c[x] ^ (tt >> (8 * (7 - x)));
            }
            memcpy(out + 8 * i, c + 8, 8);
        }
    }
    memcpy(out, a, 8);
}

/* the rates, as P-RXV word 0 and TX status word 0 have them: OFDM 6
 * Mbit/s (mode 1, index 0xb); HT MCS 15 (mode 2: two streams, NSTS 1,
 * 20 MHz) with the short guard interval (RXV only; mt76 keeps its TX
 * rate's from what it set) */
#define RXV_OFDM6       0x0100000b
#define RXV_HT_MCS15    (0x02000000 | 1 << 15 | 1 << 7 | 15)
#define TXS_OFDM6       0x004b
#define TXS_HT_MCS15    (1 << 10 | 2 << 6 | 15)
/* ... and on 5 GHz HE-MCS 11 (mode 8, SU: two streams, 80 MHz (frame mode
 * 2; TXS0's BW 2), LDPC, the 0.8 us guard interval: 1201 Mbit/s) */
#define RXV_HE_MCS11    (0x08000000 | 2 << 12 | 1 << 11 | 1 << 7 | 11)
#define TXS_HE_MCS11    (2u << 29 | 1 << 10 | 8 << 6 | 11)
/* ... and the other clients' (the air, below): HT MCS 7 on one stream,
 * short GI (72.2 Mbit/s); HT MCS 4 (39); HE-MCS 9 and 7 on two streams at
 * 80 MHz (1080.6, 720.6) */
#define RXV_HT_MCS7     (0x02000000 | 1 << 15 | 7)
#define RXV_HT_MCS4     (0x02000000 | 4)
#define RXV_HE_MCS9     (0x08000000 | 2 << 12 | 1 << 11 | 1 << 7 | 9)
#define RXV_HE_MCS7     (0x08000000 | 2 << 12 | 1 << 11 | 1 << 7 | 7)

/* a frame's airtime, us: its preamble (legacy, HT, HE) and @n bytes at
 * @rxv's rate */
static uint32_t air_us(uint32_t rxv, int n)
{
    int mode = rxv >> 24 & 0xf;
    uint32_t kbps;

    switch (rxv) {
    case RXV_HT_MCS15:
        kbps = 144400;
        break;
    case RXV_HT_MCS7:
        kbps = 72200;
        break;
    case RXV_HT_MCS4:
        kbps = 39000;
        break;
    case RXV_HE_MCS11:
        kbps = 1201000;
        break;
    case RXV_HE_MCS9:
        kbps = 1080600;
        break;
    case RXV_HE_MCS7:
        kbps = 720600;
        break;
    default:                                    /* OFDM, 6 Mbit/s */
        kbps = 6000;
        break;
    }
    return (mode >= 8 ? 48 : mode >= 2 ? 36 : 20) +
           (uint64_t)n * 8000 / kbps;
}

/* ... counted, while the sniffer is on, as the channel busy */
static void air_count(MT7921State *s, uint32_t rxv, int n)
{
    if (s->sniffing) {
        s->air_busy += air_us(rxv, n);
        s->air_obss += air_us(rxv, n);
    }
}

/* a frame as the chip receives it, on 0x84: its RXD (type 2, group 3: the
 * rate, and RCPI 0x82 on two chains: -42 dBm), the channel of its
 * network (its addr2's), @addr_type (1: unicast to the station, 2:
 * multicast, 3: broadcast). Data to the station comes at HT MCS 15 (HE-MCS
 * 11 on 5 GHz), the rest at 6 Mbit/s */
static void ap_rx_sec(MT7921State *s, const uint8_t *f, int n, int addr_type,
                      bool decrypted)
{
    uint8_t h[32] = { 0 };
    bool data = n >= 2 && (f[0] & 0x0c) == 0x08;
    int net = n >= 16 ? MAX(ap_net_of(s, f + 10), 0) : 0;
    uint32_t rxv = !data || addr_type != 1 ? RXV_OFDM6 :
                   ap_five(net) ? RXV_HE_MCS11 : RXV_HT_MCS15;

    stl_le_p(h, 0x10000000 | (32 + n));
    stl_le_p(h + 4, BIT(13) | (decrypted ? 4 << 16 : 0));  /* (CCMP) */
    stl_le_p(h + 12, ap_chan_of(s, net) << 8 | addr_type << 16);
    stl_le_p(h + 24, rxv);
    stl_le_p(h + 28, 0x8282);
    air_count(s, rxv, n);
    wifi_in(s, 0, h, 32, f, n);
}

static void ap_rx(MT7921State *s, const uint8_t *f, int n, int addr_type)
{
    ap_rx_sec(s, f, n, addr_type, false);
}

static int ap_hdr(MT7921State *s, uint8_t *f, uint16_t fc, const uint8_t *a1,
                  const uint8_t *a2, const uint8_t *a3)
{
    stw_le_p(f, fc);
    stw_le_p(f + 2, 0);
    memcpy(f + 4, a1, 6);
    memcpy(f + 10, a2, 6);
    memcpy(f + 16, a3, 6);
    stw_le_p(f + 22, (s->ap_seq++ & 0xfff) << 4);
    return 24;
}

/* its rates: 1, 2, 5.5, 11 (basic), 6, 9, 12, 18; then 24, 36, 48, 54 */
static const uint8_t ap_rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96,
                                    0x0c, 0x12, 0x18, 0x24 };
static const uint8_t ap_xrates[] = { 50, 4, 0x30, 0x48, 0x60, 0x6c };
/* ... on 5 GHz: 6, 12, 24 (basic), 9, 18, 36, 48, 54 */
static const uint8_t ap_rates5[] = { 1, 8, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48,
                                     0x60, 0x6c };
static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* WPA3's: CCMP for groups and pairs, SAE; management frames protected,
 * as they must be, BIP-CMAC-128 for the group's */
static const uint8_t rsn3_ie[] = { 48, 26, 1, 0, 0x00, 0x0f, 0xac, 4,
                                   1, 0, 0x00, 0x0f, 0xac, 4,
                                   1, 0, 0x00, 0x0f, 0xac, 8,
                                   0xc0, 0, 0, 0, 0x00, 0x0f, 0xac, 6 };

/* WPA2's RSN element: CCMP for groups and pairs, PSK */
static const uint8_t rsn_ie[] = { 48, 20, 1, 0, 0x00, 0x0f, 0xac, 4,
                                  1, 0, 0x00, 0x0f, 0xac, 4,
                                  1, 0, 0x00, 0x0f, 0xac, 2, 0, 0 };

/* HT capabilities: LDPC, SM power save off, short GI at 20 MHz, TX STBC
 * and one stream of RX STBC, 20 MHz only; A-MPDUs to 64 KiB; MCS 0-15
 * both ways */
static const uint8_t ht_cap_ie[] = { 45, 26, 0xad, 0x01, 0x03,
                                     0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0, 0, 0x01, 0, 0, 0,
                                     0, 0, 0, 0, 0, 0, 0 };

/* WMM's parameters (the usual: best effort, background, video, voice) */
static const uint8_t wmm_ie[] = { 221, 24, 0x00, 0x50, 0xf2, 2, 1, 1, 0, 0,
                                  0x03, 0xa4, 0x00, 0x00,
                                  0x27, 0xa4, 0x00, 0x00,
                                  0x42, 0x43, 0x5e, 0x00,
                                  0x62, 0x32, 0x2f, 0x00 };

/* VHT capabilities: MPDUs to 11454 bytes, RX LDPC, short GI at 80 MHz,
 * TX STBC and one stream of RX STBC, A-MPDUs to 1 MiB, its antenna
 * patterns fixed; VHT-MCS 0-9 on two streams both ways (780 Mbit/s with
 * the long guard interval) */
static const uint8_t vht_cap_ie[] = { 191, 12, 0xb2, 0x01, 0x80, 0x33,
                                      0xfa, 0xff, 0x0c, 0x03,
                                      0xfa, 0xff, 0x0c, 0x03 };

/* HE capabilities: its MAC's none; its PHY's 40 and 80 MHz on 5 GHz and
 * LDPC; HE-MCS 0-11 on two streams both ways, to 80 MHz */
static const uint8_t he_cap_ie[] = { 255, 22, 35,
                                     0, 0, 0, 0, 0, 0,
                                     0x04, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                     0xfa, 0xff, 0xfa, 0xff };

/* HE operation: a default PE of 16 us, no TXOP RTS threshold; BSS colour
 * 1; HE-MCS 0-7 on one stream basic */
static const uint8_t he_op_ie[] = { 255, 7, 36, 0xf4, 0x3f, 0x00, 0x01,
                                    0xfc, 0xff };

/* HT capabilities, HT operation (the network's channel, no protection)
 * and WMM: what an 802.11n AP adds, at @f; on 5 GHz 40 MHz (the
 * secondary channel the other of its pair), and VHT's and HE's elements
 * (80 MHz: its centre channel, 42 or 155) */
static int ap_ht_ies(MT7921State *s, int net, uint8_t *f)
{
    uint8_t ch = ap_chan_of(s, net);
    int n = 0;

    memcpy(f, ht_cap_ie, sizeof(ht_cap_ie));
    if (ap_five(net)) {
        stw_le_p(f + 2, 0x01ef);                /* (20/40 MHz, short GI at
                                                   both) */
    }
    n += sizeof(ht_cap_ie);
    f[n++] = 61;
    f[n++] = 22;
    f[n++] = ch;
    memset(f + n, 0, 21);
    if (ap_five(net)) {                         /* its secondary above
                                                   (below), any width */
        f[n] = (ch - (ch >= 149 ? 149 : 36)) / 4 % 2 ? 0x07 : 0x05;
    }
    n += 21;
    if (ap_five(net)) {
        memcpy(f + n, vht_cap_ie, sizeof(vht_cap_ie));
        n += sizeof(vht_cap_ie);
        f[n++] = 192;                           /* VHT operation: 80 MHz */
        f[n++] = 5;
        f[n++] = 1;
        f[n++] = ch >= 149 ? 155 : 42;
        f[n++] = 0;
        f[n++] = 0xfc;                          /* (VHT-MCS 0-7, one
                                                   stream, basic) */
        f[n++] = 0xff;
        memcpy(f + n, he_cap_ie, sizeof(he_cap_ie));
        n += sizeof(he_cap_ie);
        memcpy(f + n, he_op_ie, sizeof(he_op_ie));
        n += sizeof(he_op_ie);
    }
    memcpy(f + n, wmm_ie, sizeof(wmm_ie));
    return n + sizeof(wmm_ie);
}

/* a network's beacon (on 5 GHz without 2.4 GHz's DS parameters, ERP and
 * CCK rates, as hostapd's) */
static void ap_beacon_of(MT7921State *s, int net)
{
    const char *ssid = net == AP_WPA3 ? s->ssid3 : net == AP_5G ? s->ssid5 :
                       net ? s->ssid2 : s->ap_ssid;
    bool five = ap_five(net);
    uint8_t f[320];
    int n, l = MIN(strlen(ssid), 32);

    n = ap_hdr(s, f, 0x0080, bcast, ap_bssid(s, net), ap_bssid(s, net));
    stq_le_p(f + n, qemu_clock_get_us(QEMU_CLOCK_VIRTUAL));
    stw_le_p(f + n + 8, 100);                   /* every 100 TU */
    stw_le_p(f + n + 10, ap_capab(net));
    n += 12;
    f[n++] = 0;                                 /* its SSID */
    f[n++] = l;
    memcpy(f + n, ssid, l);
    n += l;
    memcpy(f + n, five ? ap_rates5 : ap_rates, sizeof(ap_rates));
    n += sizeof(ap_rates);
    if (!five) {
        f[n++] = 3;                             /* its channel */
        f[n++] = 1;
        f[n++] = s->ap_chan;
    }
    f[n++] = 5;                                 /* TIM: none buffered */
    f[n++] = 4;
    f[n++] = 0, f[n++] = 1, f[n++] = 0, f[n++] = 0;
    if (!five) {
        f[n++] = 42;                            /* ERP: nothing to protect */
        f[n++] = 1;
        f[n++] = 0;
    }
    if (net == AP_WPA2) {
        memcpy(f + n, rsn_ie, sizeof(rsn_ie));
        n += sizeof(rsn_ie);
    } else if (net == AP_WPA3) {
        memcpy(f + n, rsn3_ie, sizeof(rsn3_ie));
        n += sizeof(rsn3_ie);
    }
    if (!five) {
        memcpy(f + n, ap_xrates, sizeof(ap_xrates));
        n += sizeof(ap_xrates);
    }
    n += ap_ht_ies(s, net, f + n);
    ap_rx(s, f, n, 3);
}

/* the beacons a scan finds: of the networks on its channels */
static void ap_beacon(void *opaque)
{
    MT7921State *s = opaque;

    for (int i = 0; i < AP_NETS; i++) {
        if (s->scan_nets & BIT(i)) {
            ap_beacon_of(s, i);
        }
    }
}

/* ------------------------------------------- the air, as a monitor hears */

/*
 * In monitor mode (the firmware's sniffer, on the channel its config
 * gives) the radio hears all that is on that channel, not only what is
 * the station's: each network's beacon, every 102.4 ms, and the networks'
 * clients at their work, as a monitor beside them would hear them. Each
 * client has its own address (locally administered, as phones' are),
 * signal and rate, and says what it is in its probes (WPS's element: its
 * name, maker, model and kind; the TV's Wi-Fi Direct's):
 *   - on the open 2.4 GHz network a phone streams video (the AP's bursts,
 *     its Block Acks, its TCP ACKs), and a laptop browses, asleep between
 *     pages (power save: null data), its mDNS to the network; it joins
 *     (authentication, association) 15 s after the sniffer comes on and
 *     leaves (disassociation) at 100 s, every two minutes;
 *   - on the WPA2 one a speaker plays (video-class data; one in eight of
 *     the AP's frames sent again);
 *   - on the 5 GHz one a tablet downloads (HE-MCS 9, 80 MHz);
 *   - on the WPA3 one a TV sleeps, waking every 30 s.
 * Data on a network with a passphrase is protected: CCMP's header, then
 * what passes for ciphertext. The AP's frames come at its signal (-42
 * dBm). None of it comes while the sniffer is off (its SNIFFER command
 * says so, or the driver has no device left: mt76 sends no SNIFFER off
 * when the last monitor goes), and what the host is not taking (half the
 * queue waiting) is not heard.
 *
 * The RX filter (RMAC's RFCR, 0x820e5000) is set up as a station's when
 * the RAM firmware starts. SET_RX_FILTER's flags let in what they name
 * (FCS failures, control frames, other BSSs) and its bit operations set
 * and clear bits; a scan sets DROP_OTHER_UC (bit 18), which no flag
 * clears. While it is set, unicast to other stations is dropped, the
 * clients' to their AP and its to them: a register write clears it
 * (FlipCTL's wifi-monitor claim does, through mt76's debugfs). Of its
 * bits only that one is applied.
 */
#define AIR_TICK_NS     (10 * SCALE_MS)
#define BEACON_NS       (102400 * SCALE_US)     /* 100 TU */
#define RFCR_DROP_OTHER_UC BIT(18)
/* a station's filter: STBC multicast, FCS failures, other versions, probe
 * requests, filtered multicast, others' (by A3, A3 and A2 as BSSID),
 * frame reports, reserved control frames, CTS, RTS, duplicates, other
 * BSSs, other stations' unicast, other BSSs' TIMs, NDPAs, unwanted control
 * frames: dropped */
#define RFCR_STATION    (BIT(0) | BIT(1) | BIT(3) | BIT(4) | BIT(7) |      \
                         BIT(8) | BIT(9) | BIT(10) | BIT(12) | BIT(13) |   \
                         BIT(14) | BIT(15) | BIT(16) | BIT(17) |           \
                         RFCR_DROP_OTHER_UC | BIT(19) | BIT(20) | BIT(21))

/* SET_RX_FILTER: mode 1, its flags (FCSFAIL, CONTROL, OTHER_BSS: what each
 * names let in, else dropped); mode 2, bits set (operation 1) or cleared
 * (2) */
static void rx_filter(MT7921State *s, const uint8_t *pl, int n)
{
    static const struct {
        uint32_t fif, drops;
    } let[] = {
        { BIT(2), BIT(1) },
        { BIT(5), BIT(13) | BIT(14) | BIT(15) | BIT(20) | BIT(21) },
        { BIT(6), BIT(8) | BIT(9) | BIT(10) | BIT(17) | BIT(19) },
    };

    if (n < 17) {
        return;
    }
    if (pl[4] == 1) {
        for (int i = 0; i < ARRAY_SIZE(let); i++) {
            if (ldl_le_p(pl + 8) & let[i].fif) {
                s->rfcr &= ~let[i].drops;
            } else {
                s->rfcr |= let[i].drops;
            }
        }
    } else if (pl[4] == 2 && pl[16] == 1) {
        s->rfcr |= ldl_le_p(pl + 12);
    } else if (pl[4] == 2 && pl[16] == 2) {
        s->rfcr &= ~ldl_le_p(pl + 12);
    }
}

enum { AIR_PHONE, AIR_LAPTOP, AIR_SPEAKER, AIR_TABLET, AIR_TV };
enum { AIR_UP = 1, AIR_GROUP = 2, AIR_RETRY = 4 };

typedef struct AirSta {
    uint8_t mac[6];
    int8_t net;                         /* its network */
    int8_t dbm;                         /* its signal here */
    uint32_t rxv;                       /* its frames' rate, and the AP's
                                           to it */
    uint16_t cat, sub;                  /* its kind: WPS's primary device
                                           type */
    const char *model;
    int every_ms;                       /* how often it does something */
} AirSta;

static const AirSta air_stas[AIR_STAS] = {
    [AIR_PHONE]   = { { 0x0a, 0x46, 0x4f, 0x45, 0x00, 0x01 }, 0, -55,
                      RXV_HT_MCS7, 10, 5, "Phone", 200 },
    [AIR_LAPTOP]  = { { 0x0a, 0x46, 0x4f, 0x45, 0x00, 0x02 }, 0, -63,
                      RXV_HT_MCS15, 1, 5, "Laptop", 1000 },
    [AIR_SPEAKER] = { { 0x0a, 0x46, 0x4f, 0x45, 0x00, 0x03 }, AP_WPA2, -71,
                      RXV_HT_MCS4, 11, 2, "Speaker", 40 },
    [AIR_TABLET]  = { { 0x0a, 0x46, 0x4f, 0x45, 0x00, 0x04 }, AP_5G, -58,
                      RXV_HE_MCS9, 1, 9, "Tablet", 200 },
    [AIR_TV]      = { { 0x0a, 0x46, 0x4f, 0x45, 0x00, 0x05 }, AP_WPA3, -66,
                      RXV_HE_MCS7, 7, 1, "TV", 1000 },
};

/* extended capabilities, as a client's: BSS transition, interworking,
 * operating mode notification */
static const uint8_t air_ext_caps[] = { 127, 8, 0x04, 0, 0x08, 0x80, 0, 0,
                                        0, 0x40 };

/* network @i is on the sniffer's channel */
static bool air_here(MT7921State *s, int i)
{
    return ap_on(s) && ap_net_on(s, i) && ap_chan_of(s, i) == s->sniff_ch;
}

static uint8_t air_byte(MT7921State *s)
{
    s->air_rand = s->air_rand * 1103515245 + 12345;
    return s->air_rand >> 16;
}

/* a frame's header (no duration), @seq's next number */
static int air_hdr(uint8_t *f, uint16_t fc, const uint8_t *a1,
                   const uint8_t *a2, const uint8_t *a3, uint16_t *seq)
{
    stw_le_p(f, fc);
    stw_le_p(f + 2, 0);
    memcpy(f + 4, a1, 6);
    memcpy(f + 10, a2, 6);
    memcpy(f + 16, a3, 6);
    stw_le_p(f + 22, (*seq)++ << 4);
    return 24;
}

/* a frame the sniffer hears, at @rxv's rate and about @dbm (a decibel or
 * two either way; on two chains, which mt76 makes 3 dB more), its address
 * type addr1's (0: unicast to another station) */
static void air_rx(MT7921State *s, const uint8_t *f, int n, uint32_t rxv,
                   int dbm)
{
    uint8_t h[32] = { 0 };
    int type = !(f[4] & 1) ?
               (!memcmp(f + 4, s->wifi_mac, 6) ||
                (s->oap_on && !memcmp(f + 4, s->oap_bssid, 6))) :
               memcmp(f + 4, bcast, 6) ? 2 : 3;
    uint8_t rxch = s->sniffing ? s->sniff_ch : s->oap_ch;
    int rcpi = 2 * (dbm + air_byte(s) % 5 - 2 - 3) + 220;

    air_count(s, rxv, n);
    if (!type && (s->rfcr & RFCR_DROP_OTHER_UC)) {
        return;                                 /* (filtered out) */
    }
    stl_le_p(h, 0x10000000 | (32 + n));
    stl_le_p(h + 4, BIT(13));
    stl_le_p(h + 12, rxch << 8 | type << 16);
    stl_le_p(h + 24, rxv);
    stl_le_p(h + 28, rcpi << 8 | rcpi);
    wifi_in(s, 0, h, 32, f, n);
}

/* ----------------------------------------- the shared Wi-Fi air (socket)
 *
 * When the "air" chardev is set (scripts/wifi_air.py, and other emulated
 * Flipper Ones through it), the chip is on a shared medium. Each frame it
 * transmits is written as one JSON line {"tx": {ch, band, dbm, payload}};
 * the medium relays it to the others as {"rx": ...}, which a chip sniffing
 * that channel hears (air_rx). JSON lines, as the LoRa air has it. */
static void wifi_air_send(MT7921State *s, uint8_t ch, const uint8_t *f,
                          int n, int dbm)
{
    g_autoptr(GString) j = NULL;

    if (!qemu_chr_fe_backend_connected(&s->air_chr) || n <= 0) {
        return;
    }
    j = g_string_new(NULL);
    g_string_append_printf(j, "{\"tx\": {\"ch\": %u, \"band\": %u, "
                           "\"dbm\": %d, \"payload\": \"",
                           ch, ch > 14 ? 2 : 1, dbm);
    for (int i = 0; i < n; i++) {
        g_string_append_printf(j, "%02x", f[i]);
    }
    g_string_append(j, "\"}}\n");
    qemu_chr_fe_write_all(&s->air_chr, (uint8_t *)j->str, j->len);
}

/* a frame the air brings (one of the medium's {"rx": ...} lines): heard if
 * the chip is sniffing that channel and the host is taking frames */
static void wifi_air_heard(MT7921State *s, QDict *rx)
{
    const char *hex = qdict_get_try_str(rx, "payload");
    int ch = qdict_get_try_int(rx, "ch", 0);
    int dbm = qdict_get_try_int(rx, "dbm", -42);
    uint8_t f[2048];
    int n = hex ? strlen(hex) / 2 : 0;
    bool sniff = s->sniffing && s->sniff_ch == ch && !s->air_deaf;
    bool ap = s->oap_on && s->oap_ch == ch;

    if (n < 10 || n > (int)sizeof(f) || !(sniff || ap)) {
        return;
    }
    for (int i = 0; i < n; i++) {
        unsigned v;

        if (sscanf(hex + 2 * i, "%2x", &v) != 1) {
            return;
        }
        f[i] = v;
    }
    air_rx(s, f, n, RXV_OFDM6, MAX(MIN(dbm, 0), -110));
}

static int wifi_air_can_receive(void *opaque)
{
    return AIR_LINE_MAX;
}

static void wifi_air_receive(void *opaque, const uint8_t *buf, int size)
{
    MT7921State *s = opaque;

    for (int i = 0; i < size; i++) {
        if (buf[i] != '\n') {
            if (s->air_line_len < AIR_LINE_MAX - 1) {
                s->air_line[s->air_line_len++] = buf[i];
            }
            continue;
        }
        s->air_line[s->air_line_len] = 0;
        s->air_line_len = 0;
        {
            QObject *o = qobject_from_json(s->air_line, NULL);
            QDict *d = qobject_to(QDict, o);
            QDict *rx = d ? qdict_get_qdict(d, "rx") : NULL;

            if (rx) {
                wifi_air_heard(s, rx);
            }
            qobject_unref(o);
        }
    }
}

/* ------------------------------------------- the device as an access point
 *
 * When the host runs an AP on the chip (hostapd, or wpa_supplicant's AP
 * mode), mt76 offloads the beacon to the firmware: a BSS_INFO_UPDATE with a
 * BCN_CONTENT element, the beacon frame behind a TX descriptor. The firmware
 * then beacons on its own. We do the same: keep the beacon, and put it on
 * the shared air on the BSS's channel every 100 TU, its TSF and sequence
 * number moving. The clients that answer it (another Flipper's radio, or
 * scripts/wifi_air.py's) reach the chip through the air (wifi_air_heard,
 * on the AP's channel), go up to the host, and the host's answers
 * (authentication, association, data) go back out through wifi_tx. The
 * association itself is the host's (hostapd's); the chip only carries the
 * frames. Its data comes from mt76 as 802.3 (oap_tx_8023: made 802.11 for
 * the air), ciphered with the CCMP keys the host installs (STA_REC_UPDATE's
 * KEY_V2); what it hears ciphered goes up as heard, and mac80211 deciphers
 * it with its own copy of the key. */
static void oap_beacon_tick(void *opaque)
{
    MT7921State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->oap_on || s->oap_bcn_len < 36) {
        return;
    }
    s->oap_seq = (s->oap_seq + 1) & 0xfff;
    stw_le_p(s->oap_bcn + 22, s->oap_seq << 4);
    stq_le_p(s->oap_bcn + 24, qemu_clock_get_us(QEMU_CLOCK_VIRTUAL));
    wifi_air_send(s, s->oap_ch, s->oap_bcn, s->oap_bcn_len, -40);
    timer_mod(s->oap_beacon, now + BEACON_NS);
}

static void oap_stop(MT7921State *s)
{
    if (s->oap_on) {
        qemu_log("mt7921: the access point off\n");
    }
    s->oap_on = false;
    timer_del(s->oap_beacon);
    memset(s->oap_tk_on, 0, sizeof(s->oap_tk_on));
}

/* the beacon the firmware was handed (its frame, @n bytes): keep it, and
 * from it the BSSID (its address 3) and the channel (its DS parameter), and
 * start beaconing */
static void oap_start(MT7921State *s, const uint8_t *bcn, int n)
{
    int ch = 0;

    if (n < 36 || n > (int)sizeof(s->oap_bcn) || bcn[0] != 0x80) {
        return;
    }
    memcpy(s->oap_bcn, bcn, n);
    s->oap_bcn_len = n;
    memcpy(s->oap_bssid, bcn + 16, 6);
    for (int i = 36; i + 2 <= n;) {             /* the DS parameter set */
        if (bcn[i] == 3 && i + 3 <= n) {
            ch = bcn[i + 2];
            break;
        }
        i += 2 + bcn[i + 1];
    }
    if (ch) {
        s->oap_ch = ch;
    }
    if (!s->oap_on) {
        qemu_log("mt7921: an access point up on channel %d, BSSID "
                 "%02x:%02x:%02x:%02x:%02x:%02x\n", s->oap_ch,
                 s->oap_bssid[0], s->oap_bssid[1], s->oap_bssid[2],
                 s->oap_bssid[3], s->oap_bssid[4], s->oap_bssid[5]);
    }
    s->oap_on = true;
    timer_mod(s->oap_beacon, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              BEACON_NS);
}

/* an MSDU on an open network, @len bytes: IPv4 in LLC/SNAP, TCP between
 * client @c (192.168.46.10 on) and a server (203.0.113.80, of the
 * documentation's range), or (@group) the client's mDNS to its group */
static int air_msdu(int c, uint8_t *p, int len, bool up, bool group)
{
    static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x08, 0 };
    const uint8_t me[4] = { 192, 168, 46, 10 + c };
    const uint8_t server[4] = { 203, 0, 113, 80 };
    const uint8_t mdns[4] = { 224, 0, 0, 251 };
    int ip = MAX(len, 48) - 8;
    uint8_t *q = p + 8;
    uint32_t sum = 0;

    memset(p, 0, ip + 8);
    memcpy(p, snap, 8);
    q[0] = 0x45;
    stw_be_p(q + 2, ip);
    q[8] = group ? 255 : 64;
    q[9] = group ? 17 : 6;
    memcpy(q + 12, up || group ? me : server, 4);
    memcpy(q + 16, group ? mdns : up ? server : me, 4);
    for (int i = 0; i < 20; i += 2) {
        sum += lduw_be_p(q + i);
    }
    sum = (sum & 0xffff) + (sum >> 16);
    stw_be_p(q + 10, ~(sum + (sum >> 16)));
    if (group) {
        stw_be_p(q + 20, 5353);
        stw_be_p(q + 22, 5353);
        stw_be_p(q + 24, ip - 20);
    } else {
        stw_be_p(q + 20, up ? 50000 + c : 443);
        stw_be_p(q + 22, up ? 443 : 50000 + c);
        q[32] = 0x50;
        q[33] = 0x10;                           /* (ACK) */
        stw_be_p(q + 34, 0xffff);
    }
    return ip + 8;
}

/* QoS data (@tid's) of client @c's: to its AP (AIR_UP) or from it; to a
 * group (AIR_GROUP: its mDNS, the AP's relay of it); or sent again
 * (AIR_RETRY: the last, its Retry bit set). Its MSDU @len bytes, on a
 * network with a passphrase protected */
static void air_data(MT7921State *s, int c, int how, int len, int tid)
{
    static const uint8_t mdns[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };
    const AirSta *a = &air_stas[c];
    const uint8_t *bssid = ap_bssid(s, a->net);
    bool up = how & AIR_UP, group = how & AIR_GROUP;
    uint16_t *seq = up ? &s->air_seq[c] : &s->ap_seq;
    uint8_t f[1600];
    int n;

    if (how & AIR_RETRY) {
        (*seq)--;
    }
    n = up ? air_hdr(f, 0x0188, bssid, a->mac, group ? mdns : bssid, seq) :
        air_hdr(f, 0x0288, group ? mdns : a->mac, bssid,
                group ? a->mac : bssid, seq);
    f[1] |= how & AIR_RETRY ? 0x08 : 0;
    stw_le_p(f + n, tid);                       /* its QoS control */
    n += 2;
    len = MIN(len, 1500);
    if (ap_secure(a->net)) {
        uint64_t pn = how & AIR_RETRY ? s->air_pn[c] : ++s->air_pn[c];

        f[1] |= 0x40;
        f[n] = pn;
        f[n + 1] = pn >> 8;
        f[n + 2] = 0;
        f[n + 3] = 0x20;                        /* (ExtIV, key 0) */
        stl_le_p(f + n + 4, pn >> 16);
        n += 8;
        for (int i = 0; i < len + 8; i++) {     /* (and its MIC) */
            f[n++] = air_byte(s);
        }
    } else {
        n += air_msdu(c, f + n, len, up, group);
    }
    air_rx(s, f, n, group && !up ? RXV_OFDM6 : a->rxv, up ? a->dbm : -42);
}

/* a Block Ack (compressed, @tid's) of client @c's to its AP (@up), or of
 * the AP's to it */
static void air_ba(MT7921State *s, int c, bool up, int tid)
{
    const AirSta *a = &air_stas[c];
    const uint8_t *bssid = ap_bssid(s, a->net);
    uint8_t f[28] = { 0x94 };

    memcpy(f + 4, up ? bssid : a->mac, 6);
    memcpy(f + 10, up ? a->mac : bssid, 6);
    stw_le_p(f + 16, tid << 12 | BIT(2));
    stw_le_p(f + 18, (uint16_t)((up ? s->ap_seq : s->air_seq[c]) - 8) << 4);
    memset(f + 20, 0xff, 8);
    air_rx(s, f, sizeof(f), RXV_OFDM6, up ? a->dbm : -42);
}

/* client @c's null data: awake, or asleep from now on (its power
 * management bit) */
static void air_null(MT7921State *s, int c, bool asleep)
{
    const AirSta *a = &air_stas[c];
    const uint8_t *bssid = ap_bssid(s, a->net);
    uint8_t f[24];

    air_hdr(f, 0x0148 | (asleep ? 0x1000 : 0), bssid, a->mac, bssid,
            &s->air_seq[c]);
    air_rx(s, f, sizeof(f), RXV_OFDM6, a->dbm);
}

/* a WPS attribute: a string */
static int air_wps_str(uint8_t *e, uint16_t type, const char *str)
{
    int l = strlen(str);

    stw_be_p(e, type);
    stw_be_p(e + 2, l);
    memcpy(e + 4, str, l);
    return 4 + l;
}

/* WPS's element, as a client's probe or association request has it: its
 * name ("FlipperOneEmu" and its model), maker, model and kind */
static int air_wps(const AirSta *a, bool five, uint8_t *e)
{
    static const uint8_t head[] = {
        221, 0, 0x00, 0x50, 0xf2, 0x04,
        0x10, 0x4a, 0, 1, 0x10,                 /* version 1.0 */
        0x10, 0x3a, 0, 1, 0x00,                 /* an enrollee, asking */
        0x10, 0x08, 0, 2, 0x00, 0x80,           /* push button */
        0x10, 0x02, 0, 2, 0, 0,                 /* not associated */
        0x10, 0x09, 0, 2, 0, 0,                 /* no error */
        0x10, 0x12, 0, 2, 0, 0,                 /* the default password */
    };
    char name[32];
    int n = sizeof(head);

    memcpy(e, head, n);
    stw_be_p(e + n, 0x1054);                    /* its primary device type */
    stw_be_p(e + n + 2, 8);
    stw_be_p(e + n + 4, a->cat);
    memcpy(e + n + 6, (const uint8_t[]){ 0x00, 0x50, 0xf2, 0x04 }, 4);
    stw_be_p(e + n + 10, a->sub);
    n += 12;
    stw_be_p(e + n, 0x103c);                    /* its band */
    stw_be_p(e + n + 2, 1);
    e[n + 4] = five ? 2 : 1;
    n += 5;
    snprintf(name, sizeof(name), "FlipperOneEmu %s", a->model);
    n += air_wps_str(e + n, 0x1021, "FlipperOneEmu");
    n += air_wps_str(e + n, 0x1023, a->model);
    n += air_wps_str(e + n, 0x1024, "1");
    n += air_wps_str(e + n, 0x1011, name);
    e[1] = n - 2;
    return n;
}

/* Wi-Fi Direct's element, as the TV's probe has it: its capability, and
 * its device info (its address, config methods, kind and name) */
static int air_p2p(const AirSta *a, uint8_t *e)
{
    char name[32];
    int l = snprintf(name, sizeof(name), "FlipperOneEmu %s", a->model);
    int n = 6;

    memcpy(e, (const uint8_t[]){ 221, 0, 0x50, 0x6f, 0x9a, 0x09 }, 6);
    e[n++] = 2;                                 /* capability: the device's, */
    stw_le_p(e + n, 2);                         /* the group's */
    e[n + 2] = 0x25;
    e[n + 3] = 0x00;
    n += 4;
    e[n++] = 13;                                /* device info */
    stw_le_p(e + n, 6 + 2 + 8 + 1 + 4 + l);
    n += 2;
    memcpy(e + n, a->mac, 6);
    stw_be_p(e + n + 6, 0x0188);                /* (display, PBC, keypad) */
    stw_be_p(e + n + 8, a->cat);
    memcpy(e + n + 10, (const uint8_t[]){ 0x00, 0x50, 0xf2, 0x04 }, 4);
    stw_be_p(e + n + 14, a->sub);
    e[n + 16] = 0;                              /* (no secondary kinds) */
    n += 17;
    n += air_wps_str(e + n, 0x1011, name);
    e[1] = n - 2;
    return n;
}

/* client @c's probe request (for @ssid, or any network): its rates and
 * capabilities, and what it is (WPS's element; the TV's Wi-Fi Direct's) */
static void air_probe(MT7921State *s, int c, const char *ssid)
{
    const AirSta *a = &air_stas[c];
    bool five = ap_five(a->net);
    int l = ssid ? MIN(strlen(ssid), 32) : 0;
    uint8_t f[512];
    int n = air_hdr(f, 0x0040, bcast, a->mac, bcast, &s->air_seq[c]);

    f[n++] = 0;
    f[n++] = l;
    if (l) {
        memcpy(f + n, ssid, l);
        n += l;
    }
    memcpy(f + n, five ? ap_rates5 : ap_rates, sizeof(ap_rates));
    n += sizeof(ap_rates);
    if (!five) {
        memcpy(f + n, ap_xrates, sizeof(ap_xrates));
        n += sizeof(ap_xrates);
        f[n++] = 3;                             /* its channel */
        f[n++] = 1;
        f[n++] = s->sniff_ch;
    }
    memcpy(f + n, ht_cap_ie, sizeof(ht_cap_ie));
    n += sizeof(ht_cap_ie);
    if (five) {
        memcpy(f + n, vht_cap_ie, sizeof(vht_cap_ie));
        n += sizeof(vht_cap_ie);
    }
    memcpy(f + n, air_ext_caps, sizeof(air_ext_caps));
    n += sizeof(air_ext_caps);
    n += c == AIR_TV ? air_p2p(a, f + n) : air_wps(a, five, f + n);
    air_rx(s, f, n, RXV_OFDM6, a->dbm);
}

/* the laptop joining the open 2.4 GHz network: authentication (open
 * system) and the AP's answer, its association request (its rates and
 * capabilities, WMM's, WPS's element) and the AP's answer; or leaving it
 * (disassociated: leaving) */
static void air_join(MT7921State *s, int c, bool join)
{
    static const uint8_t wmm_info[] = { 221, 7, 0x00, 0x50, 0xf2, 2, 0, 1,
                                        0 };
    const AirSta *a = &air_stas[c];
    const uint8_t *bssid = ap_bssid(s, a->net);
    int l = MIN(strlen(s->ap_ssid), 32);
    uint8_t f[512];
    int n;

    if (!join) {
        n = air_hdr(f, 0x00a0, bssid, a->mac, bssid, &s->air_seq[c]);
        stw_le_p(f + n, 8);
        air_rx(s, f, n + 2, RXV_OFDM6, a->dbm);
        return;
    }
    for (int i = 0; i < 2; i++) {               /* open system: 1, 2 */
        n = i ? air_hdr(f, 0x00b0, a->mac, bssid, bssid, &s->ap_seq) :
                air_hdr(f, 0x00b0, bssid, a->mac, bssid, &s->air_seq[c]);
        stw_le_p(f + n, 0);
        stw_le_p(f + n + 2, i + 1);
        stw_le_p(f + n + 4, 0);
        air_rx(s, f, n + 6, RXV_OFDM6, i ? -42 : a->dbm);
    }
    n = air_hdr(f, 0x0000, bssid, a->mac, bssid, &s->air_seq[c]);
    stw_le_p(f + n, ap_capab(a->net));
    stw_le_p(f + n + 2, 10);                    /* its listen interval */
    n += 4;
    f[n++] = 0;
    f[n++] = l;
    memcpy(f + n, s->ap_ssid, l);
    n += l;
    memcpy(f + n, ap_rates, sizeof(ap_rates));
    n += sizeof(ap_rates);
    memcpy(f + n, ap_xrates, sizeof(ap_xrates));
    n += sizeof(ap_xrates);
    memcpy(f + n, ht_cap_ie, sizeof(ht_cap_ie));
    n += sizeof(ht_cap_ie);
    memcpy(f + n, air_ext_caps, sizeof(air_ext_caps));
    n += sizeof(air_ext_caps);
    memcpy(f + n, wmm_info, sizeof(wmm_info));
    n += sizeof(wmm_info);
    n += air_wps(a, false, f + n);
    air_rx(s, f, n, RXV_OFDM6, a->dbm);
    n = air_hdr(f, 0x0010, a->mac, bssid, bssid, &s->ap_seq);
    stw_le_p(f + n, ap_capab(a->net));
    stw_le_p(f + n + 2, 0);                     /* success */
    stw_le_p(f + n + 4, 0xc000 | (c + 2));      /* its AID */
    n += 6;
    memcpy(f + n, ap_rates, sizeof(ap_rates));
    n += sizeof(ap_rates);
    memcpy(f + n, ap_xrates, sizeof(ap_xrates));
    n += sizeof(ap_xrates);
    n += ap_ht_ies(s, a->net, f + n);
    air_rx(s, f, n, RXV_OFDM6, -42);
}

/* what client @c does, the @k-th time (every_ms apart) */
static void air_do(MT7921State *s, int c, uint32_t k)
{
    uint32_t t;

    switch (c) {
    case AIR_PHONE:             /* video, every 200 ms: the AP's burst, its
                                   Block Ack, two TCP ACKs, the AP's; a
                                   probe every 10 s, the first at 5 s */
        for (int i = 0; i < 6; i++) {
            air_data(s, c, 0, 1460, 0);
        }
        air_ba(s, c, true, 0);
        air_data(s, c, AIR_UP, 60, 0);
        air_data(s, c, AIR_UP, 60, 0);
        air_ba(s, c, false, 0);
        if (k % 50 == 25) {
            air_probe(s, c, NULL);
        }
        break;
    case AIR_LAPTOP:            /* every second, two minutes round: joined
                                   from 15 s to 100 s, probing else; a page
                                   every 4 s (awake, its requests, the
                                   AP's answer in two bursts, asleep a
                                   second later), its mDNS every 10 s */
        t = k % 120;
        if (t == 15 || t == 100) {
            air_join(s, c, t == 15);
        } else if (t < 15 || t > 100) {
            if (t % 5 == 0 || t == 13) {
                air_probe(s, c, t == 13 ? s->ap_ssid : NULL);
            }
            break;
        }
        if (t % 4 == 3) {
            air_null(s, c, false);
            air_data(s, c, AIR_UP, 420, 0);
            air_data(s, c, AIR_UP, 380, 0);
            for (int b = 0; b < 2; b++) {
                for (int i = 0; i < 8; i++) {
                    air_data(s, c, 0, 1460, 0);
                }
                air_ba(s, c, true, 0);
            }
            air_data(s, c, AIR_UP, 60, 0);
            air_ba(s, c, false, 0);
        } else if (t % 4 == 0) {
            air_null(s, c, true);
        }
        if (t % 10 == 5) {
            air_data(s, c, AIR_UP | AIR_GROUP, 180, 0);
            air_data(s, c, AIR_GROUP, 180, 0);
        }
        break;
    case AIR_SPEAKER:           /* music, every 40 ms: the AP's frame (one
                                   in eight sent again), its Block Ack
                                   every fifth, its own every tenth; a
                                   probe every 10 s, the first at 7 s */
        air_data(s, c, 0, 640, 5);
        if (k % 8 == 7) {
            air_data(s, c, AIR_RETRY, 640, 5);
        }
        if (k % 5 == 4) {
            air_ba(s, c, true, 5);
        }
        if (k % 10 == 9) {
            air_data(s, c, AIR_UP, 120, 5);
        }
        if (k % 250 == 175) {
            air_probe(s, c, NULL);
        }
        break;
    case AIR_TABLET:            /* a download, every 200 ms: the AP's burst
                                   of ten, its Block Ack, three TCP ACKs,
                                   the AP's; a probe every 10 s, the first
                                   at 8 s */
        for (int i = 0; i < 10; i++) {
            air_data(s, c, 0, 1460, 0);
        }
        air_ba(s, c, true, 0);
        for (int i = 0; i < 3; i++) {
            air_data(s, c, AIR_UP, 60, 0);
        }
        air_ba(s, c, false, 0);
        if (k % 50 == 40) {
            air_probe(s, c, NULL);
        }
        break;
    case AIR_TV:                /* asleep, every 30 s awake (the first at
                                   4 s): the AP's four frames, its Block
                                   Ack, one of its own, asleep again; its
                                   probe 5 s later */
        t = k % 30;
        if (t == 4) {
            air_null(s, c, false);
            for (int i = 0; i < 4; i++) {
                air_data(s, c, 0, 1200, 0);
            }
            air_ba(s, c, true, 0);
            air_data(s, c, AIR_UP, 200, 0);
            air_null(s, c, true);
        } else if (t == 9) {
            air_probe(s, c, NULL);
        }
        break;
    }
}

static void air_tick(void *opaque)
{
    MT7921State *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool heard = g_queue_get_length(&s->wq[0]) < WIFI_Q_MAX / 2;

    if (heard == s->air_deaf) {
        qemu_log("mt7921: the sniffer's frames %s (%u waiting)\n",
                 heard ? "taken again" : "not taken: none heard until they are",
                 g_queue_get_length(&s->wq[0]));
        s->air_deaf = !heard;
    }
    for (int i = 0; i < AP_NETS; i++) {
        if (air_here(s, i) && now >= s->air_beacon[i]) {
            if (heard) {
                ap_beacon_of(s, i);
            }
            s->air_beacon[i] = MAX(s->air_beacon[i] + BEACON_NS, now);
        }
    }
    for (int c = 0; c < AIR_STAS; c++) {
        if (now >= s->air_next[c]) {
            if (heard && air_here(s, air_stas[c].net)) {
                air_do(s, c, s->air_n[c]);
            }
            s->air_n[c]++;
            s->air_next[c] = MAX(s->air_next[c] +
                                 air_stas[c].every_ms * SCALE_MS, now);
        }
    }
    timer_mod(s->air, now + AIR_TICK_NS);
}

/* the sniffer on or off, or on another channel: its air on (the clients
 * from the start, the first time) or off */
static void air_update(MT7921State *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->sniffing || !s->sniff_ch || !ap_on(s)) {
        timer_del(s->air);
        return;
    }
    for (int i = 0; i < AP_NETS; i++) {         /* (each in its own time) */
        s->air_beacon[i] = now + (11 + 23 * i) * SCALE_MS;
    }
    if (!timer_pending(s->air)) {
        for (int c = 0; c < AIR_STAS; c++) {
            s->air_next[c] = now + (3 + 7 * c) * SCALE_MS;
            s->air_n[c] = 0;
        }
        s->air_busy_at = s->air_obss_at = now;
        timer_mod(s->air, now + AIR_TICK_NS);
    }
}

/* an EAPOL-Key message to the station (RSN: on WPA2 version 2, HMAC-SHA1
 * MICs; on WPA3 version 0, AKM 8's AES-CMAC ones; AES-wrapped key data):
 * @info, the replay counter, the ANonce, @kd */
static void eapol_send(MT7921State *s, uint16_t info, const uint8_t *kd,
                       int kn, bool mic)
{
    static const uint8_t snap[8] = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e };
    const uint8_t *bssid = ap_bssid(s, s->sta_bss);
    uint8_t f[400], d[20], *e, *k;
    int n;

    n = ap_hdr(s, f, 0x0208, s->sta, bssid, bssid);
    memcpy(f + n, snap, 8);
    e = f + n + 8;
    memset(e, 0, 4 + 95 + kn);
    e[0] = 2;                                   /* 802.1X-2004, Key */
    e[1] = 3;
    stw_be_p(e + 2, 95 + kn);
    k = e + 4;
    k[0] = 2;                                   /* RSN */
    stw_be_p(k + 1, info);
    stw_be_p(k + 3, 16);                        /* (CCMP's key) */
    stq_be_p(k + 5, ++s->replay);
    memcpy(k + 13, s->anonce, 32);
    stw_be_p(k + 93, kn);
    memcpy(k + 95, kd, kn);
    if (mic && s->sta_bss == AP_WPA3) {
        aes_cmac(s->kck, e, 4 + 95 + kn, k + 77);
    } else if (mic) {
        hmac_sha1(s->kck, 16, e, 4 + 95 + kn, NULL, 0, d);
        memcpy(k + 77, d, 16);
    }
    ap_rx(s, f, n + 8 + 4 + 95 + kn, 1);
}

static void eapol_msg1(void *opaque)
{
    MT7921State *s = opaque;

    if (s->sta_state != AP_ASSOC || !ap_secure(s->sta_bss)) {
        return;
    }
    qemu_guest_getrandom_nofail(s->anonce, 32);
    eapol_send(s, s->sta_bss == AP_WPA3 ? 0x0088 : 0x008a, NULL, 0,
               false);                          /* pairwise, ack */
}

/* the station's message: 2 (its SNonce: the PTK; its MIC, the passphrase
 * right: message 3), or 4 (done). On WPA3 the PMK is SAE's, the PTK
 * KDF-SHA256's, the MICs AES-CMAC's, and message 3 has the IGTK too */
static void eapol_rx(MT7921State *s, const uint8_t *e, int n)
{
    bool wpa3 = s->sta_bss == AP_WPA3;
    uint8_t ptk[48], b[76], m[400], d[20], kd[88], wrapped[96];
    const uint8_t *k = e + 4, *aa = ap_bssid(s, s->sta_bss), *spa = s->sta;
    uint16_t info;
    int len, kn;

    if (!ap_secure(s->sta_bss) || s->sta_state != AP_ASSOC || n < 4 + 95 ||
        e[1] != 3 || k[0] != 2) {
        return;
    }
    info = lduw_be_p(k + 1);
    len = MIN(4 + lduw_be_p(e + 2), MIN(n, (int)sizeof(m)));
    if (!(info & 0x0100) || (info & 0x0080)) {  /* a MIC, no ack: ours */
        return;
    }
    if (!(info & 0x0200)) {                     /* message 2: the PTK */
        bool lo = memcmp(aa, spa, 6) < 0;
        bool nlo = memcmp(s->anonce, k + 13, 32) < 0;

        memcpy(b, lo ? aa : spa, 6);
        memcpy(b + 6, lo ? spa : aa, 6);
        memcpy(b + 12, nlo ? s->anonce : k + 13, 32);
        memcpy(b + 44, nlo ? k + 13 : s->anonce, 32);
        if (wpa3) {
            sae_kdf_sha256(s->sae.pmk, 32, "Pairwise key expansion", b, 76,
                           ptk, 384);
        } else {
            wpa_prf(s->pmk, "Pairwise key expansion", b, 76, ptk, 48);
        }
        memcpy(s->kck, ptk, 16);
        memcpy(s->kek, ptk + 16, 16);
    }
    memcpy(m, e, len);                          /* its MIC, checked */
    memset(m + 4 + 77, 0, 16);
    if (wpa3) {
        aes_cmac(s->kck, m, len, d);
    } else {
        hmac_sha1(s->kck, 16, m, len, NULL, 0, d);
    }
    if (memcmp(d, k + 77, 16)) {                /* the passphrase wrong */
        uint8_t f[26];
        int h = ap_hdr(s, f, 0x00c0, s->sta, aa, aa);

        stw_le_p(f + h, 15);                    /* 4-way handshake timeout */
        ap_rx(s, f, h + 2, 1);
        s->sta_state = AP_NONE;
        return;
    }
    if (info & 0x0200) {                        /* message 4: done */
        s->sta_secure = true;
        return;
    }
    /* message 3: its RSN element, the GTK (key 1), on WPA3 the IGTK (key
     * 4, its IPN 0), padded to 8, wrapped */
    kn = wpa3 ? sizeof(rsn3_ie) : sizeof(rsn_ie);
    memcpy(kd, wpa3 ? rsn3_ie : rsn_ie, kn);
    memcpy(kd + kn, (uint8_t[]){ 0xdd, 22, 0x00, 0x0f, 0xac, 1, 1, 0 }, 8);
    memcpy(kd + kn + 8, s->gtk, 16);
    kn += 24;
    if (wpa3) {
        memcpy(kd + kn, (uint8_t[]){ 0xdd, 28, 0x00, 0x0f, 0xac, 9, 4, 0,
                                     0, 0, 0, 0, 0, 0 }, 14);
        memcpy(kd + kn + 14, s->igtk, 16);
        kn += 30;
    }
    kd[kn++] = 0xdd;
    while (kn % 8) {
        kd[kn++] = 0;
    }
    aes_wrap(s->kek, kd, kn, wrapped);
    eapol_send(s, wpa3 ? 0x13c8 : 0x13ca, wrapped, kn + 8,
               true);                           /* install, ack, MIC,
                                                   secure, encrypted */
}

/* the AP's answer, a moment after the TX status of what it answers */
static void ap_reply_now(void *opaque)
{
    MT7921State *s = opaque;

    if (s->ap_pending && s->ap_pending->len) {
        ap_rx_sec(s, s->ap_pending->data, s->ap_pending->len, 1,
                  s->ap_pending_sec);
        g_byte_array_set_size(s->ap_pending, 0);
    }
}

static void ap_reply(MT7921State *s, const uint8_t *f, int n)
{
    g_byte_array_set_size(s->ap_pending, 0);
    g_byte_array_append(s->ap_pending, f, n);
    s->ap_pending_sec = n >= 2 && (f[1] & 0x40);   /* (its Protected bit) */
    timer_mod(s->ap_reply, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              30 * SCALE_MS);
}

/* an Ethernet frame of the station's, to the uplink */
static void ap_uplink(MT7921State *s, const uint8_t *eth, int n)
{
    if (n >= 14 && lduw_be_p(eth + 12) == 0x888e) {
        eapol_rx(s, eth + 14, n - 14);          /* (EAPOL: the AP's) */
    } else if (ap_port_open(s) && n >= 14 && ap_on(s)) {
        qemu_send_packet(qemu_get_queue(s->nic), eth, n);
    }
}

/*
 * SAE, on the WPA3 network: the station's commit (transaction 1) is
 * answered with the AP's; its confirm (2), checked, with the AP's, and
 * the station is then authenticated, the PMK SAE's. Group 19 only (others:
 * status 77), hunting and pecking only; a wrong confirm, the passphrase
 * wrong: status 15.
 */
static void ap_sae(MT7921State *s, int net, const uint8_t *f, int n)
{
    uint16_t seq = lduw_le_p(f + 26), status = lduw_le_p(f + 28);
    const uint8_t *b = f + 30;
    uint8_t r[24 + 8 + 96], c[96], rnd[32], mask[32];
    int m;

    m = ap_hdr(s, r, 0x00b0, f + 10, ap_bssid(s, net), ap_bssid(s, net));
    stw_le_p(r + m, 3);                         /* SAE */
    stw_le_p(r + m + 2, seq);
    if (seq == 1) {
        if (status != 0 || n < 30 + 2 + 96 || lduw_le_p(b) != SAE_GROUP) {
            stw_le_p(r + m + 4, status ? 1 : 77);
            stw_le_p(r + m + 6, n >= 32 ? lduw_le_p(b) : 0);
            ap_reply(s, r, m + 8);
            return;
        }
        memcpy(s->sta, f + 10, 6);
        s->sta_state = AP_NONE;
        s->sta_bss = net;
        s->sta_secure = false;
        s->sae_state = SAE_NONE;
        if (!sae_pwe(&s->sae, s->ap_psk, ap_bssid(s, net), s->sta)) {
            return;
        }
        do {
            qemu_guest_getrandom_nofail(rnd, 32);
            qemu_guest_getrandom_nofail(mask, 32);
        } while (!sae_commit(&s->sae, rnd, mask, c));
        if (!sae_peer_commit(&s->sae, b + 2)) {
            return;                             /* (not a valid commit) */
        }
        s->sae_state = SAE_COMMITTED;
        stw_le_p(r + m + 4, 0);
        stw_le_p(r + m + 6, SAE_GROUP);
        memcpy(r + m + 8, c, 96);
        ap_reply(s, r, m + 8 + 96);
    } else if (seq == 2 && s->sae_state == SAE_COMMITTED && status == 0 &&
               n >= 30 + 2 + 32 && !memcmp(f + 10, s->sta, 6)) {
        sae_confirm(&s->sae, lduw_le_p(b), false, c);
        if (memcmp(c, b + 2, 32)) {
            s->sae_state = SAE_NONE;
            stw_le_p(r + m + 4, 15);            /* (challenge failure) */
            ap_reply(s, r, m + 6);
            return;
        }
        sae_confirm(&s->sae, 1, true, c);
        s->sae_state = SAE_ACCEPTED;
        s->sta_state = AP_AUTH;
        stw_le_p(r + m + 4, 0);
        stw_le_p(r + m + 6, 1);                 /* (its send-confirm) */
        memcpy(r + m + 8, c, 32);
        ap_reply(s, r, m + 8 + 32);
    }
}

/* an 802.11 frame the station sent: to the AP, or through it */
static void ap_frame(MT7921State *s, const uint8_t *f, int n)
{
    static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0, 0, 0 };
    uint8_t r[256], eth[2400];
    uint16_t fc;
    int h, m, net;

    if (n < 24 || !ap_on(s) || (net = ap_net_of(s, f + 4)) < 0) {
        return;                                 /* (addr1: not an AP) */
    }
    fc = lduw_le_p(f);
    switch (fc & 0xfc) {
    case 0xb0:                                  /* authentication: open, */
        if (n >= 30 && net == AP_WPA3) {        /* or on WPA3 SAE */
            if (lduw_le_p(f + 24) == 3) {
                ap_sae(s, net, f, n);
            } else {
                m = ap_hdr(s, r, 0x00b0, f + 10, ap_bssid(s, net),
                           ap_bssid(s, net));
                stw_le_p(r + m, lduw_le_p(f + 24));
                stw_le_p(r + m + 2, 2);
                stw_le_p(r + m + 4, 13);        /* (not its algorithm) */
                ap_reply(s, r, m + 6);
            }
            break;
        }
        if (n < 30 || lduw_le_p(f + 24) != 0 || lduw_le_p(f + 26) != 1) {
            break;
        }
        memcpy(s->sta, f + 10, 6);
        s->sta_state = AP_AUTH;
        s->sta_bss = net;
        s->sta_secure = false;
        m = ap_hdr(s, r, 0x00b0, s->sta, ap_bssid(s, net), ap_bssid(s, net));
        stw_le_p(r + m, 0);                     /* open, 2, success */
        stw_le_p(r + m + 2, 2);
        stw_le_p(r + m + 4, 0);
        ap_reply(s, r, m + 6);
        break;
    case 0x00:                                  /* (re)association */
    case 0x20:
        if (s->sta_state == AP_NONE || net != s->sta_bss ||
            memcmp(f + 10, s->sta, 6)) {
            break;
        }
        s->sta_state = AP_ASSOC;
        s->sta_secure = false;
        m = ap_hdr(s, r, (fc & 0xfc) + 0x10, s->sta, ap_bssid(s, net),
                   ap_bssid(s, net));
        stw_le_p(r + m, ap_capab(net));         /* its capability */
        stw_le_p(r + m + 2, 0);                 /* success */
        stw_le_p(r + m + 4, 0xc001);            /* AID 1 */
        m += 6;
        memcpy(r + m, ap_five(net) ? ap_rates5 : ap_rates, sizeof(ap_rates));
        m += sizeof(ap_rates);
        if (!ap_five(net)) {
            memcpy(r + m, ap_xrates, sizeof(ap_xrates));
            m += sizeof(ap_xrates);
        }
        m += ap_ht_ies(s, net, r + m);
        ap_reply(s, r, m);
        if (ap_secure(net)) {                   /* then the handshake */
            timer_mod(s->eapol, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      80 * SCALE_MS);
        }
        break;
    case 0xd0:                                  /* action: an ADDBA Request */
        h = (fc & 0x4000) && n >= 41 && !(f[24] == 3 && f[25] == 0) ?
            32 : 24;                            /* (room for CCMP's header) */
        if (n < h + 9 || f[h] != 3 || f[h + 1] != 0 ||
            s->sta_state != AP_ASSOC || memcmp(f + 10, s->sta, 6)) {
            break;
        }
        {
            uint16_t ba = lduw_le_p(f + h + 3), size = ba >> 6;
            bool mfp = net == AP_WPA3 && s->sta_secure;

            /* accepted: its TID, immediate, its buffer up to 64; on WPA3
             * protected, as a robust action frame must be */
            ba = (ba & 0x3c) | 0x02 | (size && size < 64 ? size : 64) << 6;
            m = ap_hdr(s, r, mfp ? 0x40d0 : 0x00d0, s->sta, ap_bssid(s, net),
                       ap_bssid(s, net));
            r[m++] = 3;                         /* Block Ack: ADDBA Response */
            r[m++] = 1;
            r[m++] = f[h + 2];                  /* (its dialog token) */
            stw_le_p(r + m, 0);                 /* success */
            stw_le_p(r + m + 2, ba);
            stw_le_p(r + m + 4, lduw_le_p(f + h + 5));  /* (its timeout) */
            ap_reply(s, r, m + 6);
        }
        break;
    case 0xa0:                                  /* disassociation */
    case 0xc0:                                  /* deauthentication */
        if (!memcmp(f + 10, s->sta, 6)) {
            s->sta_state = AP_NONE;
            s->sta_secure = false;
            s->sae_state = SAE_NONE;
        }
        break;
    case 0x08:                                  /* data (ToDS), QoS too */
    case 0x88:
        h = 24 + ((fc & 0xfc) == 0x88 ? 2 : 0) +
            ((fc & 0x88) == 0x88 && (fc & 0x8000) ? 4 : 0);
        if ((fc & 0x4000) && n >= h + 16 && memcmp(f + h, snap, 6) &&
            !memcmp(f + h + 8, snap, 6)) {
            h += 8;                             /* (the room for CCMP's
                                                   header, the chip's) */
        }
        if (!(fc & 0x0100) || n < h + 8 || memcmp(f + h, snap, 6) ||
            n - h - 6 + 12 > (int)sizeof(eth)) {
            break;
        }
        if (lduw_be_p(f + h + 6) == 0x888e) {   /* EAPOL: the AP's */
            eapol_rx(s, f + h + 8, n - h - 8);
            break;
        }
        memcpy(eth, f + 16, 6);                 /* DA: addr3 */
        memcpy(eth + 6, f + 10, 6);             /* SA: addr2 */
        memcpy(eth + 12, f + h + 6, n - h - 6); /* EtherType, payload */
        ap_uplink(s, eth, n - h - 6 + 12);
        break;
    default:                                    /* (null data, actions) */
        break;
    }
}

/* the uplink's frame: to the station, if it is associated (unicast to it,
 * multicast, broadcast) */
static bool ap_can_receive(NetClientState *nc)
{
    return true;
}

static ssize_t ap_receive(NetClientState *nc, const uint8_t *buf, size_t size)
{
    MT7921State *s = qemu_get_nic_opaque(nc);
    static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0, 0, 0 };
    uint8_t f[2400];
    bool group = buf[0] & 1;
    int n;

    if (!ap_port_open(s) || size < 14 || size - 12 + 30 > sizeof(f) ||
        (!group && memcmp(buf, s->sta, 6))) {
        return size;
    }
    n = ap_hdr(s, f, ap_secure(s->sta_bss) ? 0x4208 : 0x0208, buf, /* data, */
               ap_bssid(s, s->sta_bss), buf + 6);   /* FromDS, (protected) */
    memcpy(f + n, snap, 6);
    memcpy(f + n + 6, buf + 12, size - 12);
    ap_rx_sec(s, f, n + 6 + size - 12,
              !group ? 1 : memcmp(buf, bcast, 6) ? 2 : 3,
              ap_secure(s->sta_bss));
    return size;
}

static NetClientInfo ap_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = ap_can_receive,
    .receive = ap_receive,
};

/* a TX status, acked at @rate (TXS_*), for @wcid's frame @pid: a packet of
 * type 0 on 0x84, one record */
static void wifi_txs(MT7921State *s, uint16_t wcid, uint8_t pid,
                     uint32_t rate)
{
    uint8_t r[40] = { 0 };

    stl_le_p(r, 40);
    stl_le_p(r + 8, rate | BIT(15));
    stl_le_p(r + 16, (uint32_t)(wcid & 0x3ff) << 16);
    stl_le_p(r + 20, (uint32_t)pid << 24);
    stl_le_p(r + 24, (uint32_t)qemu_clock_get_us(QEMU_CLOCK_VIRTUAL));
    wifi_in(s, 0, r, 40, NULL, 0);
}

/* CCMP (IEEE 802.11 12.5.3) of a data frame of three addresses (@n bytes,
 * its header 26 with QoS, 24 without: a group frame's) under @tk (its index
 * @keyid) at packet number @pn, into @out: the frame with its Protected
 * bit, CCMP's header, the ciphertext and its 8-byte MIC. Its length */
static int ccmp_seal(const uint8_t *tk, int keyid, uint64_t pn,
                     const uint8_t *f, int n, uint8_t *out)
{
    AES_KEY k;
    uint8_t nonce[13], blk[32] = { 0 }, x[16], a[16], ks[16];
    bool qos = f[0] & 0x80;
    int hl = qos ? 26 : 24, pl = n - hl;

    AES_set_encrypt_key(tk, 128, &k);
    nonce[0] = qos ? f[24] & 0x0f : 0;          /* its priority (TID) */
    memcpy(nonce + 1, f + 10, 6);               /* A2 */
    for (int i = 0; i < 6; i++) {               /* PN5 ... PN0 */
        nonce[7 + i] = pn >> (8 * (5 - i));
    }
    memcpy(out, f, hl);
    out[1] |= 0x40;
    out[hl] = pn;
    out[hl + 1] = pn >> 8;
    out[hl + 2] = 0;
    out[hl + 3] = 0x20 | keyid << 6;            /* ExtIV, its key */
    for (int i = 0; i < 4; i++) {
        out[hl + 4 + i] = pn >> (16 + 8 * i);
    }
    /* the MIC: CBC-MAC over B0, the AAD (FC masked, A1-A3, the fragment
     * number, with QoS the TID), the plaintext */
    x[0] = 0x59;                                /* Adata, M 8, L 2 */
    memcpy(x + 1, nonce, 13);
    x[14] = pl >> 8;
    x[15] = pl;
    AES_encrypt(x, x, &k);
    blk[1] = qos ? 24 : 22;
    blk[2] = f[0] & 0x8f;
    blk[3] = (f[1] & 0x47) | 0x40;
    memcpy(blk + 4, f + 4, 18);
    blk[22] = f[22] & 0x0f;
    blk[24] = qos ? f[24] & 0x0f : 0;
    for (int j = 0; j < 32; j += 16) {
        for (int i = 0; i < 16; i++) {
            x[i] ^= blk[j + i];
        }
        AES_encrypt(x, x, &k);
    }
    for (int j = 0; j < pl; j += 16) {
        for (int i = 0; i < 16 && j + i < pl; i++) {
            x[i] ^= f[hl + j + i];
        }
        AES_encrypt(x, x, &k);
    }
    /* CTR: counter 1 on for the data, 0 for the MIC */
    a[0] = 0x01;
    memcpy(a + 1, nonce, 13);
    for (int j = 0, c = 1; j < pl; j += 16, c++) {
        a[14] = c >> 8;
        a[15] = c;
        AES_encrypt(a, ks, &k);
        for (int i = 0; i < 16 && j + i < pl; i++) {
            out[hl + 8 + j + i] = f[hl + j + i] ^ ks[i];
        }
    }
    a[14] = a[15] = 0;
    AES_encrypt(a, ks, &k);
    for (int i = 0; i < 8; i++) {
        out[hl + 8 + pl + i] = x[i] ^ ks[i];
    }
    return hl + 8 + pl + 8;
}

/* an 802.3 frame the host sends while the chip is an AP on the shared air
 * (mt76's 802.3 encapsulation offload, to a station it serves, its WLAN
 * index @wcid): onto the air as the chip makes it, a QoS data frame from the
 * DS (addr1 the frame's destination, addr2 the BSSID, addr3 its source),
 * LLC/SNAP and the ethertype before its payload; EAPOL at TID 7, as
 * mac80211 sends it; ciphered (CCMP) once the host has given that index a
 * key */
static void oap_tx_8023(MT7921State *s, int wcid, const uint8_t *e, int n)
{
    uint8_t f[2400], sealed[2400 + 16];
    uint16_t etype;

    if (n < 14 || n - 14 + 34 > (int)sizeof(f)) {
        return;
    }
    etype = lduw_be_p(e + 12);
    f[0] = 0x88;                                /* QoS data */
    f[1] = 0x02;                                /* from the DS */
    f[2] = f[3] = 0;
    memcpy(f + 4, e, 6);
    memcpy(f + 10, s->oap_bssid, 6);
    memcpy(f + 16, e + 6, 6);
    stw_le_p(f + 22, (s->oap_seq++ & 0xfff) << 4);
    stw_le_p(f + 24, etype == 0x888e ? 7 : 0);
    memcpy(f + 26, "\xaa\xaa\x03\x00\x00\x00", 6);
    stw_be_p(f + 32, etype);
    memcpy(f + 34, e + 14, n - 14);
    if (wcid < OAP_WCIDS && s->oap_tk_on[wcid]) {
        wifi_air_send(s, s->oap_ch, sealed,
                      ccmp_seal(s->oap_tk[wcid], s->oap_keyid[wcid],
                                ++s->oap_pn[wcid], f, n - 14 + 34, sealed),
                      -40);
        return;
    }
    wifi_air_send(s, s->oap_ch, f, n - 14 + 34, -40);
}

/* a frame the host sends: a 4-byte length, the TXD (16 words: DW0 its
 * length + 64, DW1 the WLAN index and the header's format, 0 802.3 or 2
 * 802.11; DW3 NO_ACK; DW5 the PID and TX_STATUS_HOST), the frame at 68 */
static void wifi_tx(MT7921State *s, const uint8_t *b, int len)
{
    uint32_t txd0, txd1, txd5;
    int n;

    if (len < 68 + 14) {
        return;
    }
    txd0 = ldl_le_p(b + 4);
    txd1 = ldl_le_p(b + 8);
    txd5 = ldl_le_p(b + 24);
    n = MIN((int)(txd0 & 0xffff) - 64, len - 68);
    if (n < 14) {
        return;
    }
    if ((txd5 & BIT(10)) && (txd5 & 0xff) >= 3) {
        /* (data, 802.3 or 802.11, at HT MCS 15, on 5 GHz HE-MCS 11;
         * management at 6 Mbit/s) */
        bool eth = ((txd1 >> 16) & 3) == 0;
        bool data = eth || (b[68] & 0x0c) == 0x08;
        int net = eth ? s->sta_bss : ap_net_of(s, b + 68 + 4);

        wifi_txs(s, txd1 & 0x3ff, txd5 & 0xff, !data ? TXS_OFDM6 :
                 ap_five(net) ? TXS_HE_MCS11 : TXS_HT_MCS15);
    }
    if (((txd1 >> 16) & 3) == 0) {             /* 802.3: as it is */
        if (s->oap_on) {                        /* (an AP: to its station,
                                                   on the air) */
            oap_tx_8023(s, txd1 & 0x3ff, b + 68, n);
        } else {
            ap_uplink(s, b + 68, n);
        }
    } else {
        int wcid = txd1 & 0x3ff, hl = b[68] & 0x80 ? 26 : 24;
        uint8_t sealed[2400 + 16];

        /* an AP's data frame the host has the chip cipher (TXD3's
         * PROTECT_FRAME: mac80211 hands it over without CCMP's header) —
         * its broadcasts and multicasts, which skip the 802.3 path: under
         * that index's key, a group frame's the GTK */
        if (s->oap_on && (ldl_le_p(b + 16) & BIT(1)) &&
            (b[68] & 0x0c) == 0x08 && wcid < OAP_WCIDS &&
            s->oap_tk_on[wcid] && n >= hl && n <= 2400) {
            wifi_air_send(s, s->oap_ch, sealed,
                          ccmp_seal(s->oap_tk[wcid], s->oap_keyid[wcid],
                                    ++s->oap_pn[wcid], b + 68, n, sealed),
                          -40);
            return;
        }
        /* onto the shared air too (the channel it is on): other Flippers
         * and the medium hear what this one transmits */
        wifi_air_send(s, s->sniffing ? s->sniff_ch :
                      s->oap_on ? s->oap_ch : s->ap_chan, b + 68, n, -40);
        ap_frame(s, b + 68, n);
    }
}

/* does the scan (START_HW_SCAN's request) look on channel @ch? (@158
 * channel_type 0: all of them; else @159 channels_num, @160 {band (1 2.4
 * GHz, 2 5 GHz), channel}, and past 32 @826 ext_channels_num, @830 the
 * rest) */
static bool scan_has_chan(const uint8_t *pl, int n, uint8_t ch)
{
    uint8_t band = ch > 14 ? 2 : 1;
    int num, ext;

    if (n < 160 || pl[158] == 0) {
        return true;
    }
    num = MIN(pl[159], 32);
    for (int i = 0; i < num && 161 + 2 * i < n; i++) {
        if (pl[160 + 2 * i] == band && pl[161 + 2 * i] == ch) {
            return true;
        }
    }
    ext = n > 826 ? pl[826] : 0;
    for (int i = 0; i < ext && 831 + 2 * i < n; i++) {
        if (pl[830 + 2 * i] == band && pl[831 + 2 * i] == ch) {
            return true;
        }
    }
    return false;
}

/* its NIC's capabilities: its MAC address; two streams, HT, VHT and HE, 80
 * MHz, LDPC and STBC, 2.4 and 5 GHz */
static void wifi_nic_capab(MT7921State *s, uint8_t seq)
{
    uint8_t pl[4 + 8 + 8 + 8 + 12] = { 2 };     /* two elements */
    static const uint8_t phy[12] = { 1, 1, 1, 2, 2, 0, 1, 1, 1, 1, 3, 1 };

    stl_le_p(pl + 4, 0x07);                     /* MAC_ADDR */
    stl_le_p(pl + 8, 8);
    memcpy(pl + 12, s->wifi_mac, 6);
    stl_le_p(pl + 20, 0x08);                    /* PHY */
    stl_le_p(pl + 24, 12);
    memcpy(pl + 28, phy, 12);
    wifi_event(s, 0x01, seq, 0, pl, sizeof(pl));
}

static void wifi_unknown(const char *kind, unsigned id, int n)
{
    qemu_log_mask(LOG_UNIMP | LOG_GUEST_ERROR, "mt7921: Wi-Fi %s command "
                  "0x%02x (%d bytes): answered as done\n", kind, id, n);
}

/* a legacy (the ROM's) command: the patch, the RAM firmware, its start */
static void wifi_legacy(MT7921State *s, uint8_t cid, uint8_t seq,
                        const uint8_t *pl, int n)
{
    switch (cid) {
    case 0x04:                                  /* NIC_POWER_CTRL */
        s->conn_on_misc = (s->conn_on_misc & ~7) | 1;
        break;
    case 0x10:                                  /* PATCH_SEM_CONTROL: get, */
        wifi_event(s, 0x04, seq, n >= 4 && ldl_le_p(pl) ?   /* release */
                   (s->wifi_patched ? 1 : 2) : 3, NULL, 0);
        break;
    case 0x01:                                  /* TARGET_ADDRESS_LEN_REQ */
    case 0x05:                                  /* PATCH_START_REQ */
        if (n >= 12) {                          /* (address, length, mode) */
            mt7921_sdr_target(s->sdr, ldl_le_p(pl), ldl_le_p(pl + 4),
                              ldl_le_p(pl + 8));
        }
        wifi_event(s, 0x01, seq, 0, NULL, 0);   /* (its data: FW_SCATTER) */
        break;
    case 0x07:                                  /* PATCH_FINISH_REQ */
        s->wifi_patched = true;
        wifi_event(s, 0x01, seq, 0, NULL, 0);   /* (eid 0x01: 0x07 is an
                                                   event's own) */
        break;
    case 0x02:                                  /* FW_START_REQ: running */
        if (n >= 8 && mt7921_sdr_start(s->sdr, ldl_le_p(pl),
                                       ldl_le_p(pl + 4))) {
            uint8_t ack[40] = { 0 };            /* BirriaSDR's program: the
                                                   ROM's ACK (RXD0 and its
                                                   4-byte trailer), no more */
            stl_le_p(ack, 0x38000024);
            ack[28] = 0x01;
            ack[29] = seq;
            wifi_in(s, wifi_event_ep(s) == 4 ? 0 : 1, ack, sizeof(ack),
                    NULL, 0);
            break;
        }
        wifi_event(s, 0x01, seq, 0, NULL, 0);
        s->conn_on_misc = (s->conn_on_misc & ~3) | 3;
        s->rfcr = RFCR_STATION;
        break;
    default:
        wifi_unknown("legacy", cid, n);
        wifi_event(s, 0x01, seq, 0, NULL, 0);
        break;
    }
}

/* a CE command (the RAM firmware's) */
static void wifi_ce(MT7921State *s, uint8_t cid, bool set, uint8_t seq,
                    const uint8_t *pl, int n)
{
    uint8_t r[8] = { 0 };

    switch (cid) {
    case 0x8a:                                  /* GET_NIC_CAPAB */
        wifi_nic_capab(s, seq);
        break;
    case 0xc0:                                  /* REG_READ, REG_WRITE */
        if (!set) {
            memcpy(r, pl, MIN(n, 4));           /* {reg, val 0} */
            wifi_event(s, 0x01, seq, 0, r, 8);
        }
        break;
    case 0x03:                                  /* START_HW_SCAN: the */
        s->rfcr |= RFCR_DROP_OTHER_UC;          /* (the RX filter as it
                                                   leaves it) */
        s->scan_nets = 0;                       /* beacons in it of the */
        for (int i = 0; i < AP_NETS; i++) {     /* networks on its channels */
            if (ap_on(s) && ap_net_on(s, i) &&
                scan_has_chan(pl, n, ap_chan_of(s, i))) {
                s->scan_nets |= BIT(i);
            }
        }
        if (s->scan_nets) {
            timer_mod(s->beacon, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      SCAN_NS / 4);
        }
        timer_mod(s->scan, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + SCAN_NS);
        break;
    case 0x1b:                                  /* CANCEL_HW_SCAN (the
                                                   driver completes it) */
        timer_del(s->scan);
        break;
    case 0x0a:                                  /* SET_RX_FILTER */
        rx_filter(s, pl, n);
        break;
    case 0x0f:                                  /* SET_CHAN_DOMAIN */
    case 0x17:                                  /* SET_BSS_ABORT */
    case 0x1d:                                  /* SET_EDCA_PARMS */
    case 0x5d:                                  /* SET_RATE_TX_POWER */
    case 0x61:                                  /* SCHED_SCAN_ENABLE */
    case 0x62:                                  /* SCHED_SCAN_REQ */
    case 0xc5:                                  /* FWLOG_2_HOST */
    case 0xca:                                  /* CHIP_CONFIG */
        break;                                  /* (none waits) */
    default:
        wifi_unknown("CE", cid, n);
        wifi_event(s, 0x01, seq, 0, NULL, 0);
        break;
    }
}

/* an EXT command (cid 0xed) */
static void wifi_ext(MT7921State *s, uint8_t ext, uint8_t seq,
                     const uint8_t *pl, int n)
{
    uint8_t r[8] = { 0 };

    switch (ext) {
    case 0x2c:                                  /* THERMAL_CTRL: °C @40 */
        stl_le_p(r + 4, 45);
        wifi_event(s, 0xed, seq, ext, r, 8);
        break;
    case 0xbd:                                  /* WF_RF_PIN_CTRL: */
        if (n >= 1 && pl[0] == 1) {             /* not blocked */
            r[0] = 1;
            wifi_event(s, 0xed, seq, ext, r, 4);
        }
        break;
    case 0x08:                                  /* CHANNEL_SWITCH */
    case 0x21:                                  /* EFUSE_BUFFER_MODE */
    case 0x3e:                                  /* PROTECT_CTRL */
    case 0x46:                                  /* MAC_INIT_CTRL */
    case 0x4e:                                  /* SET_RX_PATH */
        wifi_event(s, 0xed, seq, ext, NULL, 0);
        break;
    default:
        wifi_unknown("EXT", ext, n);
        wifi_event(s, 0xed, seq, ext, NULL, 0);
        break;
    }
}

/* a UNI command: its answer names it, status 0 */
static void wifi_uni(MT7921State *s, uint16_t cid, uint8_t seq,
                     const uint8_t *pl, int n)
{
    uint8_t r[8] = { cid }, g[24] = { 0 };

    switch (cid) {
    case 0x27:                                  /* ROC: an acquire (its */
        if (n >= 28 && lduw_le_p(pl + 4) == 0) {        /* tag 0) granted */
            stw_le_p(g + 4, 0);                 /* (UNI_EVENT_ROC_GRANT) */
            stw_le_p(g + 6, 20);
            g[8] = pl[8];                       /* bss_idx, tokenid */
            g[9] = pl[9];
            g[11] = pl[10];                     /* the channel, sco, band, */
            g[12] = pl[11];                     /* width, centres */
            g[13] = pl[12];
            g[14] = pl[13];
            g[15] = pl[14];
            g[16] = pl[15];
            g[17] = pl[19];                     /* reqtype */
            g[18] = pl[24];                     /* dbdcband */
            stl_le_p(g + 20, ldl_le_p(pl + 20));        /* max_interval */
            wifi_event_opt(s, 0x27, 0, 0x04, 0, g, sizeof(g));
        }
        break;
    case 0x01:                                  /* DEV_INFO_UPDATE: a device
                                                   (an own MAC) on or off */
        if (n >= 9 && lduw_le_p(pl + 4) == 0) {         /* (ACTIVE) */
            if (pl[8]) {
                s->devs |= BIT(pl[0] & 31);
            } else {
                s->devs &= ~BIT(pl[0] & 31);
            }
            if (!s->devs && s->sniffing) {      /* (the model's: with none
                                                   left, none to hear for;
                                                   mt76 sends no SNIFFER
                                                   off when the last
                                                   monitor goes) */
                s->sniffing = false;
                qemu_log("mt7921: the sniffer off\n");
                air_update(s);
            }
            if (!s->devs && s->oap_on) {
                oap_stop(s);
            }
        }
        wifi_event(s, 0x01, seq, 0, r, 8);
        break;
    case 0x02:                                  /* BSS_INFO_UPDATE: its TLVs
                                                   (a tag and length each).
                                                   The beacon the firmware is
                                                   handed to offload
                                                   (BCN_CONTENT) makes the
                                                   chip an access point */
        for (int o = 4; o + 4 <= n;) {
            int tag = lduw_le_p(pl + o), ln = lduw_le_p(pl + o + 2);

            if (ln < 4 || o + ln > n) {
                break;
            }
            if (tag == 2 && ln >= 5) {          /* RLM: its channel */
                s->oap_ch = pl[o + 4];
            } else if (tag == 7 && ln >= 14) {  /* BCN_CONTENT: the beacon,
                                                   behind a 32-byte TXD */
                int pkt_len = lduw_le_p(pl + o + 12);

                if (!pl[o + 10]) {              /* its enable off */
                    oap_stop(s);
                } else if (pkt_len > 32 && o + 14 + pkt_len <= n) {
                    oap_start(s, pl + o + 14 + 32, pkt_len - 32);
                }
            }
            o += ln;
        }
        wifi_event(s, 0x01, seq, 0, r, 8);
        break;
    case 0x03:                                  /* STA_REC_UPDATE (a client's
                                                   association is the host's):
                                                   a key (KEY_V2, tag 0x11),
                                                   CCMP's, kept by its WLAN
                                                   index (the header's bytes
                                                   1 and 6); its removal */
        if (n >= 8) {
            int wcid = pl[1] | pl[6] << 8;

            for (int o = 8; o + 4 <= n;) {
                int tag = lduw_le_p(pl + o), ln = lduw_le_p(pl + o + 2);

                if (ln < 4 || o + ln > n) {
                    break;
                }
                if (tag == 0x11 && ln >= 8 && wcid < OAP_WCIDS) {
                    /* (its "add" is Linux's set_key_cmd: SET_KEY 0,
                     * DISABLE_KEY 1; then a cipher's key) */
                    bool add = !pl[o + 4] && pl[o + 5] && ln >= 8 + 36;
                    const uint8_t *k = pl + o + 8;

                    s->oap_tk_on[wcid] = add && k[0] == 5 && k[3] == 16;
                    if (s->oap_tk_on[wcid]) {
                        memcpy(s->oap_tk[wcid], k + 4, 16);
                        s->oap_keyid[wcid] = k[2] & 3;
                        s->oap_pn[wcid] = 0;
                    }
                }
                o += ln;
            }
        }
        wifi_event(s, 0x01, seq, 0, r, 8);
        break;
    case 0x05:                                  /* SUSPEND */
    case 0x06:                                  /* OFFLOAD */
    case 0x07:                                  /* HIF_CTRL */
        wifi_event(s, 0x01, seq, 0, r, 8);
        break;
    case 0x24: {                                /* SNIFFER: on or off (tag
                                                   0), its channel (1) */
        bool was = s->sniffing;
        uint8_t ch = s->sniff_ch;

        for (int o = 4; o + 4 <= n;) {
            int tag = lduw_le_p(pl + o), len = lduw_le_p(pl + o + 2);

            if (len < 4 || o + len > n) {
                break;
            }
            if (tag == 0 && len >= 5) {
                s->sniffing = pl[o + 4];
            } else if (tag == 1 && len >= 9) {
                s->sniff_ch = pl[o + 8];
            }
            o += len;
        }
        if (s->sniffing && s->sniff_ch && (!was || s->sniff_ch != ch)) {
            qemu_log("mt7921: the sniffer on, on channel %d\n", s->sniff_ch);
        } else if (was && !s->sniffing) {
            qemu_log("mt7921: the sniffer off\n");
        }
        air_update(s);
        wifi_event(s, 0x01, seq, 0, NULL, 0);
        break;
    }
    default:
        wifi_unknown("UNI", cid, n);
        wifi_event(s, 0x01, seq, 0, r, 8);
        break;
    }
}

/* a command on 0x08: a 4-byte length, the TXD (8 words), the MCU's header
 * (UNI if its option has bit 1: its cid a word at @34; else the cid @36,
 * set_query @38 (3: legacy), ext_cid @41), seq @39, the payload */
static void wifi_command(MT7921State *s, const uint8_t *b, int len)
{
    const uint8_t *t = b + 4;
    uint32_t l;
    uint8_t seq;

    if (len < 4 + 48) {
        return;
    }
    l = MIN(ldl_le_p(b) & 0xffff, (uint32_t)len - 4);
    seq = t[39];
    if (t[43] & 2) {                            /* UNI */
        wifi_uni(s, lduw_le_p(t + 34), seq, t + 48, l >= 48 ? l - 48 : 0);
    } else if (l >= 64) {
        if (t[36] == 0xed) {
            wifi_ext(s, t[41], seq, t + 64, l - 64);
        } else if (t[38] == 3) {
            wifi_legacy(s, t[36], seq, t + 64, l - 64);
        } else {
            wifi_ce(s, t[36], t[38] == 1, seq, t + 64, l - 64);
        }
    }
}

/* -------------------------------------------------- as USB drives it */

static void mt7921_handle_control(USBDevice *dev, USBPacket *p, int request,
                                  int value, int index, int length,
                                  uint8_t *data)
{
    MT7921State *s = MT7921(dev);

    if (usb_desc_handle_control(dev, p, request, value, index, length,
                                data) >= 0) {
        return;
    }
    switch (request) {
    case 0x2000:                                /* an HCI command (class, */
    case 0x2100:                                /* to the device or its
                                                   interface) */
        if (length >= 3 && lduw_le_p(data) == 0xfc6f) {
            wmt_command(s, data + 3, MIN(data[2], length - 3));
        } else {
            hci_command(s, data, length);
        }
        break;
    case VendorDeviceRequest | 0x63:            /* a register (Bluetooth's */
    case 0xdf63:                                /* and Wi-Fi's: READ_EXT), */
    case 0xde01:                                /* a uhw one */
        stl_le_p(data, mt7921_reg(s, (uint32_t)value << 16 | index));
        p->actual_length = MIN(4, length);
        break;
    case 0x5f66:                                /* ... written (WRITE_EXT) */
    case VendorDeviceOutRequest | 0x66:         /* (BirriaSDR's RF bridge) */
    case 0x5e02:
        if (length >= 4) {
            mt7921_reg_write(s, (uint32_t)value << 16 | index,
                             ldl_le_p(data));
        }
        break;
    case 0x5f04:                                /* the Wi-Fi's MCU: power */
        s->conn_on_misc |= 1;
        break;
    case VendorDeviceRequest | 0x01:            /* a WMT event, if one is */
        p->actual_length = MIN(s->wmt_len, length);
        memcpy(data, s->wmt, p->actual_length);
        s->wmt_len = 0;
        break;
    default:                                    /* (a stall makes mt7921u
                                                   think its bus hung) */
        qemu_log_mask(LOG_UNIMP | LOG_GUEST_ERROR, "mt7921: control request "
                      "0x%04x (0x%04x, 0x%04x): nothing done\n", request,
                      value, index);
        if (request & (USB_DIR_IN << 8)) {
            memset(data, 0, length);
            p->actual_length = length;
        }
        break;
    }
}

static void mt7921_handle_data(USBDevice *dev, USBPacket *p)
{
    MT7921State *s = MT7921(dev);
    uint32_t n;

    /*
     * An IN transfer with no room: done, empty, nothing taken from a queue.
     * The host's xHCI driver turns a cancelled transfer's TRBs into No-Ops,
     * and QEMU's xHCI hands such a transfer on as an empty packet: NAKed, it
     * would stay first on its endpoint, and take the next packet queued
     * there into its no room (an ATT response, a received frame, lost).
     */
    if (p->pid == USB_TOKEN_IN && !p->iov.size) {
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr == 1) {     /* HCI events */
        if (!s->evq->len) {
            p->status = USB_RET_NAK;
            return;
        }
        if (!s->ev_left) {
            s->ev_left = 2 + s->evq->data[1];
        }
        n = MIN(MIN(s->ev_left, INTR_MPS), p->iov.size);
        usb_packet_copy(p, s->evq->data, n);
        g_byte_array_remove_range(s->evq, 0, n);
        s->ev_left -= n;
        return;
    }
    if (p->pid == USB_TOKEN_IN && p->ep->nr == 2) {     /* ACL to the host */
        GByteArray *a = g_queue_pop_head(&s->aclq);

        if (!a) {
            p->status = USB_RET_NAK;
            return;
        }
        n = MIN(a->len, p->iov.size);
        usb_packet_copy(p, a->data, n);
        if (n < a->len) {                       /* (the rest next time:
                                                   btusb puts it together) */
            g_byte_array_remove_range(a, 0, n);
            g_queue_push_head(&s->aclq, a);
        } else {
            g_byte_array_free(a, true);
        }
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr == 2) {    /* ACL from it */
        g_autofree uint8_t *b = g_malloc(p->iov.size);

        usb_packet_copy(p, b, p->iov.size);
        acl_rx(s, b, p->iov.size);
        return;
    }
    if (p->pid == USB_TOKEN_IN && (p->ep->nr == 4 || p->ep->nr == 5)) {
        GByteArray *e;                          /* the Wi-Fi's MCU events */

        if (!(e = g_queue_pop_head(&s->wq[p->ep->nr == 4 ? 0 : 1]))) {
            if (p->ep->nr == 4 && mt7921_sdr_in(s->sdr, p)) {
                return;                         /* (BirriaSDR's I/Q) */
            }
            p->status = USB_RET_NAK;            /* (nothing to take) */
            return;
        }
        usb_packet_copy(p, e->data, MIN(e->len, p->iov.size));
        g_byte_array_free(e, true);
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr == 8) {    /* an MCU command */
        g_autofree uint8_t *b = g_malloc(p->iov.size);

        usb_packet_copy(p, b, p->iov.size);
        wifi_command(s, b, p->iov.size);
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr >= 4 && p->ep->nr <= 9 &&
        !(p->ep->nr == 4 && (reg_get(s, 0x74000008) & BIT(3)))) {
        g_autofree uint8_t *b = g_malloc(p->iov.size);  /* a frame (not */
                                                        /* the firmware) */
        usb_packet_copy(p, b, p->iov.size);
        wifi_tx(s, b, p->iov.size);
        return;
    }
    if (p->pid == USB_TOKEN_OUT && p->ep->nr == 4) {    /* the Wi-Fi's
                                                           firmware data
                                                           (FW_DL_EN) */
        g_autofree uint8_t *b = g_malloc(p->iov.size);

        usb_packet_copy(p, b, p->iov.size);
        mt7921_sdr_download(s->sdr, b, p->iov.size);
        return;
    }
    if (p->pid == USB_TOKEN_OUT) {              /* ISO: taken */
        p->actual_length = p->iov.size;
        return;
    }
    p->status = USB_RET_NAK;                    /* (no SCO or ISO
                                                   comes) */
}

static void mt7921_handle_reset(USBDevice *dev)
{
    MT7921State *s = MT7921(dev);
    const USBDesc *desc = s->burst == 3 ? &mt7921_desc_b3 : NULL;

    g_byte_array_set_size(s->evq, 0);
    s->ev_left = 0;
    s->wmt_len = 0;
    wifi_flush(s);
    mt7921_sdr_reset(s->sdr, false);
    if (s->burst && s->burst != 3) {
        qemu_log_mask(LOG_UNIMP, "mt7921: 0x84's burst %u in the "
                      "descriptor: not modelled\n", s->burst);
    }
    if (dev->usb_desc != desc) {                /* the descriptor's RAM */
        dev->usb_desc = desc;                   /* copy, as patched */
        usb_desc_attach(dev);
        if (desc) {
            qemu_log("mt7921: its configuration descriptor as patched: "
                     "0x84 at burst %u\n", s->burst);
        }
    }
}

void mt7921_power(USBDevice *dev, bool on)
{
    MT7921State *s = MT7921(dev);
    Error *err = NULL;

    if (on == dev->attached) {
        return;
    }
    if (!on) {
        usb_device_detach(dev);
        mt7921_sdr_reset(s->sdr, true);
        controller_reset(s);
        timer_del(s->scan);
        timer_del(s->beacon);
        timer_del(s->ap_reply);
        timer_del(s->eapol);
        timer_del(s->air);
        s->sta_state = AP_NONE;
        s->sta_secure = false;
        s->sae_state = SAE_NONE;
        s->sniffing = false;
        s->devs = 0;
        return;
    }
    /* a cold chip: no patch, Bluetooth off, the Wi-Fi's MCU unpowered */
    s->patched = s->bt_on = false;
    s->dl_sections = 0;
    controller_reset(s);
    g_hash_table_remove_all(s->regs);
    s->conn_on_misc = 0;
    s->wifi_patched = false;
    s->burst = 0;                               /* (its descriptor's own) */
    timer_del(s->scan);
    mt7921_handle_reset(dev);
    usb_device_attach(dev, &err);
    if (err) {
        error_report_err(err);
    }
}

static void mt7921_realize(USBDevice *dev, Error **errp)
{
    MT7921State *s = MT7921(dev);
    unsigned int a[6];

    s->speaker_fd = -1;
    s->avrcp_volume = 64;                       /* (the speaker's: half) */
    s->avrcp_notify = -1;
    if (s->speaker_path) {                      /* (what the speaker plays) */
        s->speaker_fd = qemu_create(s->speaker_path,
                                    O_WRONLY | O_TRUNC | O_BINARY, 0644, errp);
        if (s->speaker_fd < 0) {
            return;
        }
    }

    if (sscanf(s->bdaddr_prop ?: "00:0c:e7:46:4f:01", "%x:%x:%x:%x:%x:%x",
               &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) != 6) {
        error_setg(errp, "mt7921: bdaddr: xx:xx:xx:xx:xx:xx");
        return;
    }
    for (int i = 0; i < 6; i++) {
        s->bdaddr[i] = a[5 - i];
    }
    if (sscanf(s->wifi_mac_prop ?: "00:0c:e7:46:4f:02", "%x:%x:%x:%x:%x:%x",
               &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) != 6) {
        error_setg(errp, "mt7921: wifi-mac: xx:xx:xx:xx:xx:xx");
        return;
    }
    for (int i = 0; i < 6; i++) {
        s->wifi_mac[i] = a[i];
    }
    usb_desc_create_serial(dev);
    usb_desc_init(dev);
    s->intr = usb_ep_get(dev, USB_TOKEN_IN, 1);
    s->acl_in = usb_ep_get(dev, USB_TOKEN_IN, 2);
    s->evq = g_byte_array_new();
    s->inquiry = timer_new_ns(QEMU_CLOCK_VIRTUAL, inquiry_done, s);
    s->inq_result = timer_new_ns(QEMU_CLOCK_VIRTUAL, inq_result, s);
    s->br_page = timer_new_ns(QEMU_CLOCK_VIRTUAL, br_page_done, s);
    s->page = timer_new_ns(QEMU_CLOCK_VIRTUAL, page_done, s);
    s->beacon_ble = timer_new_ns(QEMU_CLOCK_VIRTUAL, beacon_ble, s);
    s->le_adv = timer_new_ns(QEMU_CLOCK_VIRTUAL, le_adv_tick, s);
    s->le_seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                       NULL);
    s->le_conn_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, le_conn_done, s);
    s->hr_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hr_tick, s);
    g_queue_init(&s->aclq);
    s->scan = timer_new_ns(QEMU_CLOCK_VIRTUAL, scan_done, s);
    s->beacon = timer_new_ns(QEMU_CLOCK_VIRTUAL, ap_beacon, s);
    s->ap_reply = timer_new_ns(QEMU_CLOCK_VIRTUAL, ap_reply_now, s);
    s->air = timer_new_ns(QEMU_CLOCK_VIRTUAL, air_tick, s);
    s->oap_beacon = timer_new_ns(QEMU_CLOCK_VIRTUAL, oap_beacon_tick, s);
    s->air_rand = 1;
    /* the shared Wi-Fi air, if a chardev is on "air" (scripts/wifi_air.py) */
    qemu_chr_fe_set_handlers(&s->air_chr, wifi_air_can_receive,
                             wifi_air_receive, NULL, NULL, s, NULL, true);
    /* the shared Bluetooth air, if one is on "bt-air" (scripts/bt_air.py) */
    qemu_chr_fe_set_handlers(&s->bt_air_chr, bt_air_can_receive,
                             bt_air_receive, NULL, NULL, s, NULL, true);
    s->ap_pending = g_byte_array_new();
    s->regs = g_hash_table_new(g_direct_hash, g_direct_equal);
    s->sdr = mt7921_sdr_new(dev, s->regs);
    if (s->sdr_speed_prop) {
        char *end;
        double v = g_ascii_strtod(s->sdr_speed_prop, &end);

        if (*end || !(v > 0 && v <= 1)) {
            error_setg(errp, "mt7921: sdr-speed: more than 0, at most 1");
            return;
        }
        mt7921_sdr_set_speed(s->sdr, v);
    }
    if (s->sdr_scene_prop && !mt7921_sdr_scene(s->sdr, s->sdr_scene_prop,
                                               errp)) {
        return;
    }
    g_queue_init(&s->wq[0]);
    g_queue_init(&s->wq[1]);
    /* the AP's BSSID: a locally administered one of MediaTek's OUI */
    memcpy(s->bssid, (uint8_t[]){ 0x02, 0x0c, 0xe7, 0x46, 0x4f, 0xa0 }, 6);
    memcpy(s->conf.macaddr.a, s->bssid, 6);
    s->nic = qemu_new_nic(&ap_net_info, &s->conf,
                          object_get_typename(OBJECT(dev)), DEVICE(dev)->id,
                          &DEVICE(dev)->mem_reentrancy_guard, s);
    if (!s->ap_ssid) {
        s->ap_ssid = g_strdup("FlipperOneEmu");
    }
    /* the WPA2 network beside it: its SSID, BSSID, PMK, GTK */
    if (s->ap_chan < 1 || s->ap_chan > 13) {
        error_setg(errp, "mt7921: ap-channel: 1 to 13");
        return;
    }
    if (s->ap_chan5 % 4 != (s->ap_chan5 >= 149) ||
        !((s->ap_chan5 >= 36 && s->ap_chan5 <= 48) ||
          (s->ap_chan5 >= 149 && s->ap_chan5 <= 161))) {
        error_setg(errp, "mt7921: ap-channel-5g: 36, 40, 44, 48, 149, 153, "
                   "157 or 161 (80 MHz without DFS)");
        return;
    }
    s->ssid2 = g_strdup_printf("%s-WPA2", s->ap_ssid);
    memcpy(s->bssid2, s->bssid, 6);
    s->bssid2[5]++;
    s->ssid5 = g_strdup_printf("%s-5G", s->ap_ssid);
    memcpy(s->bssid5, s->bssid, 6);
    s->bssid5[5] += 2;
    s->ssid3 = g_strdup_printf("%s-WPA3", s->ap_ssid);
    memcpy(s->bssid3, s->bssid, 6);
    s->bssid3[5] += 3;
    qemu_guest_getrandom_nofail(s->igtk, 16);
    s->eapol = timer_new_ns(QEMU_CLOCK_VIRTUAL, eapol_msg1, s);
    if (ap_net_on(s, AP_WPA2)) {
        pbkdf2_sha1(s->ap_psk, s->ssid2, 4096, s->pmk, 32);
        qemu_guest_getrandom_nofail(s->gtk, 16);
    }
    for (int i = 0; i < AP_NETS; i++) {         /* (what BirriaSDR hears) */
        if (ap_on(s) && ap_net_on(s, i)) {
            unsigned ch = ap_chan_of(s, i);

            mt7921_sdr_add_wifi(s->sdr, ap_five(i) ? 5000 + 5 * ch :
                                2407 + 5 * ch, ap_five(i) ? -52 : -45);
        }
    }
    controller_reset(s);
    dev->auto_attach = false;                   /* (powered by the board) */
}

static const Property mt7921_props[] = {
    DEFINE_PROP_STRING("bdaddr", MT7921State, bdaddr_prop),
    DEFINE_PROP_STRING("wifi-mac", MT7921State, wifi_mac_prop),
    DEFINE_PROP_STRING("ap-ssid", MT7921State, ap_ssid),
    DEFINE_PROP_UINT8("ap-channel", MT7921State, ap_chan, 6),
    DEFINE_PROP_UINT8("ap-channel-5g", MT7921State, ap_chan5, 36),
    DEFINE_PROP_STRING("ap-psk", MT7921State, ap_psk),
    /* the speaker's stream, raw SBC as it comes (ffmpeg -f sbc -i FILE) */
    DEFINE_PROP_STRING("speaker", MT7921State, speaker_path),
    /* BirriaSDR's sample clock, real time's share (1 unless told) */
    DEFINE_PROP_STRING("sdr-speed", MT7921State, sdr_speed_prop),
    DEFINE_PROP_STRING("sdr-scene", MT7921State, sdr_scene_prop),
    /* the shared Wi-Fi air (scripts/wifi_air.py; off unless set) */
    DEFINE_PROP_CHR("air", MT7921State, air_chr),
    /* the shared Bluetooth air (scripts/bt_air.py; off unless set) */
    DEFINE_PROP_CHR("bt-air", MT7921State, bt_air_chr),
    DEFINE_NIC_PROPERTIES(MT7921State, conf),
};

static void mt7921_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);

    uc->realize = mt7921_realize;
    uc->product_desc = "MediaTek MT7921";
    uc->usb_desc = &mt7921_desc;
    uc->handle_attach = usb_desc_attach;
    uc->handle_reset = mt7921_handle_reset;
    uc->handle_control = mt7921_handle_control;
    uc->handle_data = mt7921_handle_data;
    device_class_set_props(dc, mt7921_props);
    dc->desc = "MediaTek MT7921 Wi-Fi and Bluetooth";
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
}

static const TypeInfo mt7921_types[] = {
    {
        .name = TYPE_MT7921,
        .parent = TYPE_USB_DEVICE,
        .instance_size = sizeof(MT7921State),
        .class_init = mt7921_class_init,
    },
};

DEFINE_TYPES(mt7921_types)
