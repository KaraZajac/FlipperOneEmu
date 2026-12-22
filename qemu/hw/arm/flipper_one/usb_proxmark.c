/*
 * A Proxmark 5 on USB, as its client (Iceman's pm3) finds it
 *
 * A stand-in: no AT32F435 runs the Proxmark's firmware here. It answers what
 * the firmware answers, in the client's own frames (the "NG" ones: PM3a a
 * command, PM3b an answer), on the USB device the firmware is: CDC-ACM at
 * full speed, 9ac4:4b8f, "proxmark.org" (by which ModemManager leaves it
 * alone). What it does:
 * - the session: ping, capabilities (by which a client takes it for a
 *   Proxmark 5; their layout's version has to be the client's: "caps"),
 *   version, unique ID, debug level, the settings a client changes;
 * - `hw status`, with the firmware's own test of the connection's speed:
 *   frames of 4064 bytes as fast as the wire takes them, for half a second
 *   or as long as the client says;
 * - `hw tune`: a well tuned antenna's voltages;
 * - downloads of its sample memory;
 * - a tag on each side of its antenna: an NTAG215 at 13.56 MHz (select, read,
 *   fast read, write, version, signature, password: what `hf search`, `hf
 *   14a info` and `hf mfu` ask) and an EM4100 at 125 kHz, whose signal
 *   `lf search` reads from the samples and decodes itself. "hf-tag" and
 *   "lf-tag" take them away.
 * Anything else it answers with PM3_ENOTIMPL and says so on the client's
 * screen.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "usb_acm.h"

#define TYPE_USB_PROXMARK "usb-proxmark"
OBJECT_DECLARE_SIMPLE_TYPE(UsbProxmark, USB_PROXMARK)

#define EP_OUT          1
#define EP_IN           1
#define EP_INT          2

#define DATA_MAX        4064            /* a frame's payload, at most */
#define CMD_MAGIC       0x61334d50u     /* "PM3a" */
#define RESP_MAGIC      0x62334d50u     /* "PM3b" */
#define RESP_END        0x3362          /* "b3", for a CRC over USB */
#define OLD_FRAME       544             /* a frame of the old protocol */
#define STALE_NS        200000000       /* half a frame older than this: junk */

#define BIGBUF          (256 * 1024)    /* its sample memory (assumed) */
#define EM_SIZE         8192            /* ... a card image's */
#define FLASH_SIZE      (1024 * 1024)   /* AT32F435RGT7 */

/* its answers' status */
#define PM3_OK          0
#define PM3_EINVARG     (-2)
#define PM3_ENOTIMPL    (-6)
#define PM3_ESOFT       (-10)

enum {
    CMD_BUFF_CLEAR = 0x0105, CMD_DEBUG_PRINT_STRING = 0x0100,
    CMD_VERSION = 0x0107, CMD_STATUS = 0x0108, CMD_PING = 0x0109,
    CMD_UNIQUEID = 0x010c, CMD_CAPABILITIES = 0x0112,
    CMD_QUIT_SESSION = 0x0113, CMD_SET_DBGMODE = 0x0114,
    CMD_BREAK_LOOP = 0x0118, CMD_SET_HF_FIELD_TIMEOUT = 0x011a,
    CMD_GET_DBGMODE = 0x0120, CMD_SET_FPGAMODE = 0x013f,
    CMD_LF_ACQ_RAW_ADC = 0x0205, CMD_DOWNLOAD_BIGBUF = 0x0207,
    CMD_DOWNLOADED_BIGBUF = 0x0208, CMD_LF_SET_CONFIG = 0x021d,
    CMD_LF_GET_CONFIG = 0x0228, CMD_LF_T55XX_READBL = 0x0214,
    CMD_ANT_CONTROL_READ = 0x0171, CMD_HF_ACQ_RAW_ADC = 0x0301,
    CMD_HF_14A_READER = 0x0385, CMD_TUNE = 0x0400,
    CMD_HF_DROPFIELD = 0x0430, CMD_FPGA_OFF = 0x0500,
    CMD_MF_CIDENT = 0x0607, CMD_MFU_READBL = 0x0720,
    CMD_MFU_READCARD = 0x0721,
};

/* CMD_HF_14A_READER's flags */
#define A14_CONNECT     (1u << 0)
#define A14_NO_DISCONNECT (1u << 1)
#define A14_APDU        (1u << 2)
#define A14_RAW         (1u << 3)
#define A14_APPEND_CRC  (1u << 5)
#define A14_NO_SELECT   (1u << 7)
#define A14_SELECTED    271             /* a selected card's record, bytes */

#define NTAG_PAGES      135             /* an NTAG215's, of 4 bytes */

struct UsbProxmark {
    UsbAcm parent_obj;
    /* properties */
    uint8_t caps;
    bool hf_tag;
    char *lf_tag;
    uint64_t lf_id;                     /* the EM4100's 40 bits, or ~0 */

    GByteArray *rx;                     /* a frame coming in */
    int64_t rx_ns;
    uint8_t dbg;
    uint8_t lf_config[12];
    uint8_t *mem;                       /* its sample memory */
    /* the speed test */
    int64_t test_from, test_until;      /* (0: none) */
    uint32_t test_frames;
    /* the tag at 13.56 MHz */
    uint8_t ntag[NTAG_PAGES * 4];
    bool selected, authed;
};

/* ------------------------------------------------------- its answers */

static void reply(UsbProxmark *m, uint16_t cmd, int8_t status, const void *b,
                  unsigned n)
{
    uint8_t head[10], end[2];

    stl_le_p(head, RESP_MAGIC);
    stw_le_p(head + 4, n | 0x8000);             /* (NG) */
    head[6] = status;
    head[7] = 0;                                /* the reason */
    stw_le_p(head + 8, cmd);
    stw_le_p(end, RESP_END);
    usb_acm_send(USB_ACM(m), head, sizeof(head));
    if (n) {
        usb_acm_send(USB_ACM(m), b, n);
    }
    usb_acm_send(USB_ACM(m), end, sizeof(end));
}

static void G_GNUC_PRINTF(2, 3) say(UsbProxmark *m, const char *fmt, ...)
{
    g_autofree char *text = NULL, *frame = NULL;
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    n = MIN(strlen(text), 400);
    frame = g_malloc(n + 2);
    frame[0] = 1;                               /* (a line of the log) */
    frame[1] = 0;
    memcpy(frame + 2, text, n);
    reply(m, CMD_DEBUG_PRINT_STRING, PM3_OK, frame, n + 2);
}

/* ISO 14443-A's CRC over @b, after it */
static void crc_a(uint8_t *b, unsigned n)
{
    uint16_t crc = 0x6363;

    for (unsigned i = 0; i < n; i++) {
        uint8_t x = b[i] ^ (crc & 0xff);

        x ^= x << 4;
        crc = (crc >> 8) ^ (x << 8) ^ (x << 3) ^ (x >> 4);
    }
    stw_le_p(b + n, crc);
}

/* ----------------------------------------------------- its description */

/* what it was built with, a bit each, in the order of its record */
enum {
    CAP_USB = 1, CAP_LF = 7, CAP_HITAG, CAP_EM4X50, CAP_EM4X70, CAP_ZX8211,
    CAP_HFSNIFF, CAP_HFPLOT, CAP_14A, CAP_14B, CAP_15693, CAP_FELICA,
    CAP_LEGIC, CAP_ICLASS, CAP_SEOS, CAP_NFCBARCODE, CAP_PM5 = 28,
    CAP_PM5_ANT = 29,
};

static void capabilities(UsbProxmark *m)
{
    uint8_t b[18] = { m->caps };
    uint32_t bits = BIT(CAP_USB) | BIT(CAP_LF) | BIT(CAP_HFSNIFF) |
                    BIT(CAP_14A) | BIT(CAP_PM5) | BIT(CAP_PM5_ANT);

    stl_le_p(b + 5, BIGBUF);
    stl_le_p(b + 9, bits);
    stw_le_p(b + 13, DATA_MAX);
    stw_le_p(b + 15, EM_SIZE);
    reply(m, CMD_CAPABILITIES, PM3_OK, b, sizeof(b));
}

static void version(UsbProxmark *m)
{
    static const char text[] =
        " [ ARM ]\n"
        "  Bootrom.... none (FlipperOneEmu's stand-in)\n"
        "  OS......... none (FlipperOneEmu's stand-in)\n"
        "  Compiler... none\n"
        "\n [ FPGA ] \n  Usercode... unknown";
    uint8_t b[12 + sizeof(text) + 4];

    stl_le_p(b, 0x70084540);                    /* an AT32F435RGT7's ID */
    stl_le_p(b + 4, 512 * 1024);                /* its image, as big */
    stl_le_p(b + 8, sizeof(text));
    memcpy(b + 12, text, sizeof(text));
    stl_le_p(b + 12 + sizeof(text), FLASH_SIZE);
    reply(m, CMD_VERSION, PM3_OK, b, sizeof(b));
}

/* the speed test's frames, two on their way at a time: more as the first
 * goes; its end, what came of it */
static void test_run(UsbProxmark *m)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!m->test_until) {
        return;
    }
    while (now < m->test_until &&
           usb_acm_waiting(USB_ACM(m)) < 2 * DATA_MAX) {
        reply(m, CMD_DOWNLOADED_BIGBUF, PM3_OK, m->mem, DATA_MAX);
        m->test_frames++;
    }
    if (now >= m->test_until) {
        uint32_t ms = MAX((now - m->test_from) / 1000000, 1);
        uint64_t bytes = (uint64_t)m->test_frames * DATA_MAX;

        m->test_until = 0;
        say(m, "  Time elapsed................... %ums", ms);
        say(m, "  Bytes transferred.............. %" PRIu64, bytes);
        say(m, "  Frames sent.................... %u ( %u bytes )",
            m->test_frames, DATA_MAX + 12);
        say(m, "  Transfer Speed PM3 -> Client... %.1f kB/s",
            bytes / (double)ms);
        say(m, "Various");
        say(m, "  Tag at 13.56 MHz............... %s",
            m->hf_tag ? "NTAG215" : "none");
        say(m, "  Tag at 125 kHz................. %s",
            m->lf_id != ~0ull ? "EM4100" : "none");
        say(m, " ");
        reply(m, CMD_STATUS, PM3_OK, NULL, 0);
    }
}

static void status(UsbProxmark *m, uint32_t ms)
{
    say(m, "Memory");
    say(m, "  BigBuf_size............. %u", BIGBUF);
    say(m, "  Emulator memory......... %u ( not allocated )", EM_SIZE);
    say(m, "FlipperOneEmu's stand-in for a Proxmark 5");
    say(m, "Transfer Speed");
    say(m, "  Sending packets to client...");
    m->test_from = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    m->test_until = m->test_from + MAX(MIN(ms, 60000), 1) * 1000000ll;
    m->test_frames = 0;
    test_run(m);
}

/* `hw tune`: 125 kHz's tank through the divisors (12 MHz / (d + 1)), and
 * 13.56 MHz's voltage; a coil's resonance, Q about 12 */
static void tune(UsbProxmark *m)
{
    uint8_t b[28 + 256] = { 0 };
    uint32_t peak = 0, at = 0;

    for (int d = 255; d >= 19; d--) {
        double f = 12e6 / (d + 1), x = 12 * (f / 124.5e3 - 124.5e3 / f);
        uint32_t mv = 42000 / sqrt(1 + x * x);

        b[28 + d] = mv >> 9;
        if (mv > peak) {
            peak = mv;
            at = d;
        }
        if (d == 95) {
            stl_le_p(b + 4, mv);                /* 125 kHz */
            stl_le_p(b + 8, mv);                /* ... as configured */
        }
    }
    stl_le_p(b, 36500);                         /* 134 kHz, its own tank */
    stl_le_p(b + 12, 31200);                    /* 13.56 MHz */
    stl_le_p(b + 16, peak);
    stl_le_p(b + 20, at);
    stl_le_p(b + 24, 95);
    reply(m, CMD_TUNE, PM3_OK, b, sizeof(b));
}

/* ------------------------------------------------- the tag at 125 kHz */

/* an EM4100's 64 bits: nine ones, ten rows of four and their parity, the
 * columns' parity, a zero */
static uint64_t em4100_frame(uint64_t id)
{
    uint64_t f = 0x1ff;
    unsigned cols = 0;

    for (int i = 9; i >= 0; i--) {
        unsigned v = (id >> (4 * i)) & 0xf;

        f = f << 5 | v << 1 | (ctpop8(v) & 1);
        cols ^= v;
    }
    return f << 5 | cols << 1;
}

/* @n samples, a carrier's period each: its coil loads the field by its bits,
 * Manchester at 64 periods a bit (a 1 high, then low), the envelope following
 * with its own time constant */
static void lf_samples(UsbProxmark *m, unsigned n)
{
    uint64_t f = m->lf_id != ~0ull ? em4100_frame(m->lf_id) : 0;
    uint32_t x = 0x1d872b41;
    double v = 128;

    for (unsigned k = 0; k < n; k++) {
        double to = 128;

        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        if (m->lf_id != ~0ull) {
            unsigned bit = (f >> (63 - k / 64 % 64)) & 1;

            to = bit ^ (k % 64 >= 32) ? 200 : 60;
        }
        v += (to - v) / 5;
        m->mem[k] = MIN(MAX(v + (x & 7) - 3.5, 0), 255);
    }
}

/* ----------------------------------------------- the tag at 13.56 MHz */

static const uint8_t ntag_uid[7] = { 0x04, 0x68, 0x95, 0x71, 0xfa, 0x5c,
                                     0x64 };

static void ntag_make(uint8_t *p)
{
    static const uint8_t cc[4] = { 0xe1, 0x10, 0x3e, 0x00 };
    /* an NDEF record: https://docs.flipper.net/one */
    static const char uri[] = "docs.flipper.net/one";
    const unsigned len = sizeof(uri) - 1;
    uint8_t *d = p + 16;

    memset(p, 0, NTAG_PAGES * 4);
    memcpy(p, ntag_uid, 3);
    p[3] = 0x88 ^ p[0] ^ p[1] ^ p[2];
    memcpy(p + 4, ntag_uid + 3, 4);
    p[8] = p[4] ^ p[5] ^ p[6] ^ p[7];
    p[9] = 0x48;
    memcpy(p + 12, cc, 4);
    *d++ = 0x03;                                /* an NDEF message, */
    *d++ = len + 5;
    *d++ = 0xd1;                                /* ... a short URI record */
    *d++ = 0x01;
    *d++ = len + 1;
    *d++ = 'U';
    *d++ = 0x04;                                /* (https://) */
    memcpy(d, uri, len);
    d[len] = 0xfe;
    p[130 * 4 + 3] = 0xbd;
    p[131 * 4] = 0x04;                          /* CFG0: no page protected */
    p[131 * 4 + 3] = 0xff;
    p[132 * 4 + 1] = 0x05;
    memset(p + 133 * 4, 0xff, 4);               /* its password */
}

/* the tag's answer to @n bytes (its CRC with them if @crc), into @out */
static unsigned ntag_answer(UsbProxmark *m, const uint8_t *b, unsigned n,
                            unsigned bits, uint8_t *out)
{
    static const uint8_t ver[8] = { 0, 4, 4, 2, 1, 0, 0x11, 3 };
    unsigned len = 0;

    if (bits == 7 && n && (b[0] == 0x26 || b[0] == 0x52)) {
        out[0] = 0x44;                          /* REQA, WUPA: its ATQA */
        out[1] = 0x00;
        return 2;
    }
    if (bits || !m->selected || n < 3) {
        return 0;                               /* (not for it: silent) */
    }
    n -= 2;                                     /* (its CRC) */
    switch (b[0]) {
    case 0x30:                                  /* READ */
        if (n != 2 || b[1] >= NTAG_PAGES) {
            break;
        }
        for (len = 0; len < 16; len++) {
            out[len] = m->ntag[(b[1] * 4 + len) % sizeof(m->ntag)];
        }
        goto data;
    case 0x3a:                                  /* FAST_READ */
        if (n != 3 || b[1] > b[2] || b[2] >= NTAG_PAGES) {
            break;
        }
        len = (b[2] - b[1] + 1) * 4;
        memcpy(out, m->ntag + b[1] * 4, len);
        goto data;
    case 0x60:                                  /* GET_VERSION */
        memcpy(out, ver, len = sizeof(ver));
        goto data;
    case 0x3c:                                  /* READ_SIG: not NXP's */
        for (len = 0; len < 32; len++) {
            out[len] = 0x5a ^ (len * 7);
        }
        goto data;
    case 0x1b:                                  /* PWD_AUTH */
        if (n != 5 || memcmp(b + 1, m->ntag + 133 * 4, 4)) {
            break;
        }
        m->authed = true;
        memcpy(out, m->ntag + 134 * 4, len = 2);
        goto data;
    case 0xa2:                                  /* WRITE */
        if (n != 6 || b[1] < 2 || b[1] >= NTAG_PAGES) {
            break;
        }
        memcpy(m->ntag + b[1] * 4, b + 2, 4);
        out[0] = 0x0a;                          /* (an ACK: four bits) */
        return 1;
    case 0x50:                                  /* HLTA */
        m->selected = false;
        return 0;
    }
    out[0] = 0x00;                              /* a NAK, and it halts */
    return 1;
data:
    crc_a(out, len);
    return len + 2;
}

/* CMD_HF_14A_READER: flags, a timeout, a wait, the length in bytes and bits,
 * the bytes; its answers a length, a status and the bytes */
static void reader_14a(UsbProxmark *m, const uint8_t *b, unsigned n)
{
    uint8_t out[4 + A14_SELECTED + NTAG_PAGES * 4 + 2] = { 0 };
    uint32_t flags;
    unsigned len, bits;

    if (n < 16 || lduw_le_p(b + 12) > n - 16) {
        reply(m, CMD_HF_14A_READER, PM3_EINVARG, NULL, 0);
        return;
    }
    flags = ldl_le_p(b);
    len = lduw_le_p(b + 12);
    bits = lduw_le_p(b + 14);
    b += 16;
    if ((flags & A14_CONNECT) && !(flags & A14_NO_SELECT)) {
        stw_le_p(out, A14_SELECTED);
        m->selected = m->hf_tag;
        m->authed = false;
        if (m->hf_tag) {
            out[2] = 2;                         /* selected, no ATS */
            memcpy(out + 4, ntag_uid, 7);
            out[14] = 7;
            out[15] = 0x44;                     /* its ATQA, */
            out[17] = 0x00;                     /* its SAK */
        }
        reply(m, CMD_HF_14A_READER, PM3_OK, out, 4 + A14_SELECTED);
        if (!m->hf_tag) {
            return;
        }
    }
    if (flags & (A14_RAW | A14_APDU)) {
        g_autofree uint8_t *raw = g_malloc0(len + 2);

        memcpy(raw, b, len);
        if (flags & A14_APPEND_CRC) {
            crc_a(raw, len);
            len += 2;
        }
        memset(out, 0, sizeof(out));
        len = m->hf_tag && (flags & A14_RAW) ?
              ntag_answer(m, raw, len, bits, out + 4) : 0;
        stw_le_p(out, len);
        reply(m, CMD_HF_14A_READER, PM3_OK, out, 4 + len);
    }
    if (!(flags & A14_NO_DISCONNECT)) {
        m->selected = false;                    /* (the field off) */
    }
}

/* CMD_MFU_READBL and _READCARD: a flag, the page, how many, a key's type and
 * length, the key */
static void read_mfu(UsbProxmark *m, uint16_t cmd, const uint8_t *b,
                     unsigned n)
{
    unsigned page = n >= 3 ? b[1] : 0, count = n >= 3 ? b[2] : 0;
    uint8_t out[16];

    if (n < 5 || !m->hf_tag || page >= NTAG_PAGES) {
        reply(m, cmd, PM3_ESOFT, NULL, 0);
        return;
    }
    if (cmd == CMD_MFU_READBL) {
        for (unsigned i = 0; i < 16; i++) {
            out[i] = m->ntag[(page * 4 + i) % sizeof(m->ntag)];
        }
        reply(m, cmd, PM3_OK, out, 16);
        return;
    }
    count = MIN(count, NTAG_PAGES - page);
    memcpy(m->mem, m->ntag + page * 4, count * 4);
    stw_le_p(out, count * 4);
    stl_le_p(out + 2, 0);                       /* (where in its memory) */
    reply(m, cmd, PM3_OK, out, 6);
}

/* ----------------------------------------------------- the commands */

static void download(UsbProxmark *m, uint32_t at, uint32_t bytes)
{
    uint8_t b[DATA_MAX], done[8];
    const unsigned chunk = DATA_MAX - 4;

    at = MIN(at, BIGBUF);
    for (uint32_t off = 0; off < bytes; off += chunk) {
        unsigned n = MIN(bytes - off, chunk);
        unsigned have = MIN(n, BIGBUF - MIN(at + off, BIGBUF));

        stl_le_p(b, off);
        memcpy(b + 4, m->mem + MIN(at + off, BIGBUF), have);
        memset(b + 4 + have, 0, n - have);
        reply(m, CMD_DOWNLOADED_BIGBUF, PM3_OK, b, 4 + n);
    }
    stl_le_p(done, bytes);
    stl_le_p(done + 4, 0);
    reply(m, CMD_DOWNLOAD_BIGBUF, PM3_OK, done, sizeof(done));
}

static void command(UsbProxmark *m, uint16_t cmd, const uint8_t *b,
                    unsigned n)
{
    static const uint8_t uid[12] = "FlipperOneEm";
    uint8_t out[4];

    switch (cmd) {
    case CMD_PING:
        reply(m, cmd, PM3_OK, b, n);
        break;
    case CMD_CAPABILITIES:
        capabilities(m);
        break;
    case CMD_VERSION:
        version(m);
        break;
    case CMD_UNIQUEID:
        reply(m, cmd, PM3_OK, uid, sizeof(uid));
        break;
    case CMD_STATUS:
        status(m, n >= 4 ? ldl_le_p(b) : 500);
        break;
    case CMD_GET_DBGMODE:
        reply(m, cmd, PM3_OK, &m->dbg, 1);
        break;
    case CMD_SET_DBGMODE:
        m->dbg = n ? b[0] : 0;
        if (n == 1 || (n > 1 && b[1])) {
            say(m, "  Debug log level......... %u", m->dbg);
        }
        reply(m, cmd, PM3_OK, NULL, 0);
        break;
    case CMD_SET_HF_FIELD_TIMEOUT:
    case CMD_SET_FPGAMODE:
        reply(m, cmd, PM3_OK, NULL, 0);
        break;
    case CMD_TUNE:
        tune(m);
        break;
    case CMD_LF_GET_CONFIG:
        reply(m, cmd, PM3_OK, m->lf_config, sizeof(m->lf_config));
        break;
    case CMD_LF_SET_CONFIG:
        if (n >= sizeof(m->lf_config)) {
            memcpy(m->lf_config, b, sizeof(m->lf_config));
        }
        break;
    case CMD_LF_ACQ_RAW_ADC: {
        uint32_t want = n >= 4 ? ldl_le_p(b) & 0x3fffffff : 0;

        want = MIN(want ? want : 40000, BIGBUF);
        lf_samples(m, want);
        stl_le_p(out, want * 8);
        reply(m, cmd, PM3_OK, out, 4);
        break;
    }
    case CMD_LF_T55XX_READBL:                   /* (asked like a T55xx, the */
        lf_samples(m, 12000);                   /* tag says what it says) */
        reply(m, cmd, PM3_OK, NULL, 0);
        break;
    case CMD_MF_CIDENT:                         /* no "magic" card */
        stl_le_p(out, 0);
        reply(m, cmd, PM3_OK, out, 2);
        break;
    case CMD_HF_ACQ_RAW_ADC:                    /* no other tag's signal, */
    case CMD_ANT_CONTROL_READ:                  /* no chip on its antenna */
        reply(m, cmd, PM3_ESOFT, NULL, 0);
        break;
    case CMD_DOWNLOAD_BIGBUF:
        if (n >= 8) {
            download(m, ldl_le_p(b), MIN(ldl_le_p(b + 4), 4 * BIGBUF));
        }
        break;
    case CMD_HF_14A_READER:
        reader_14a(m, b, n);
        break;
    case CMD_MFU_READBL:
    case CMD_MFU_READCARD:
        read_mfu(m, cmd, b, n);
        break;
    case CMD_HF_DROPFIELD:
    case CMD_FPGA_OFF:
        m->selected = false;
        break;
    case CMD_BUFF_CLEAR:
        memset(m->mem, 0, BIGBUF);
        break;
    case CMD_QUIT_SESSION:
    case CMD_BREAK_LOOP:
        break;
    default:
        say(m, "FlipperOneEmu's Proxmark stand-in: command 0x%04x is not "
            "modelled", cmd);
        reply(m, cmd, PM3_ENOTIMPL, NULL, 0);
    }
}

/* ---------------------------------------------------- the frames */

static void proxmark_rx(UsbAcm *a, const uint8_t *b, unsigned n)
{
    UsbProxmark *m = USB_PROXMARK(a);
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (m->rx->len && now - m->rx_ns > STALE_NS) {
        g_byte_array_set_size(m->rx, 0);
    }
    m->rx_ns = now;
    g_byte_array_append(m->rx, b, n);
    while (m->rx->len >= 8) {
        const uint8_t *f = m->rx->data;
        unsigned len = lduw_le_p(f + 4), size = OLD_FRAME;

        if (ldl_le_p(f) == CMD_MAGIC) {
            if ((len & 0x7fff) > DATA_MAX) {
                g_byte_array_set_size(m->rx, 0);
                break;
            }
            size = 8 + (len & 0x7fff) + 2;
        }
        if (m->rx->len < size) {
            break;
        }
        if (size != OLD_FRAME || ldl_le_p(f) == CMD_MAGIC) {
            command(m, lduw_le_p(f + 6), f + 8, len & 0x7fff);
        }
        g_byte_array_remove_range(m->rx, 0, size);
    }
}

static void proxmark_sent(UsbAcm *a)
{
    test_run(USB_PROXMARK(a));
}

static void proxmark_opened(UsbAcm *a, bool open)
{
    UsbProxmark *m = USB_PROXMARK(a);

    g_byte_array_set_size(m->rx, 0);
    m->test_until = 0;
    m->selected = false;
    if (!open) {
        usb_acm_drop(a);
    }
}

static void proxmark_bus_reset(UsbAcm *a)
{
    proxmark_opened(a, false);
}

/* ------------------------------------------------------- the device */

enum { STR_MANUFACTURER = 1, STR_PRODUCT, STR_SERIAL };

static const USBDescStrings proxmark_strings = {
    [STR_MANUFACTURER] = "proxmark.org",
    [STR_PRODUCT] = "proxmark3",
    [STR_SERIAL] = "iceman",
};

static USBDescOther proxmark_functional[] = {
    { .data = (const uint8_t[]){ 5, 0x24, 0x00, 0x10, 0x01 } },
    { .data = (const uint8_t[]){ 4, 0x24, 0x02, 0x02 } },
    { .data = (const uint8_t[]){ 5, 0x24, 0x06, 0, 1 } },
    { .data = (const uint8_t[]){ 5, 0x24, 0x01, 0x00, 1 } },
};

static const USBDescDevice proxmark_full = {
    .bcdUSB = 0x0200, .bDeviceClass = USB_CLASS_COMM,
    .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 2, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE, .bMaxPower = 250,
        .nif = 2,
        .ifs = USB_ACM_IFACES(proxmark_functional,
                              ARRAY_SIZE(proxmark_functional), 0, EP_OUT,
                              EP_IN, EP_INT),
    } },
};

static const USBDesc proxmark_desc = {
    .id = {
        .idVendor = 0x9ac4, .idProduct = 0x4b8f, .bcdDevice = 0x0100,
        .iManufacturer = STR_MANUFACTURER, .iProduct = STR_PRODUCT,
        .iSerialNumber = STR_SERIAL,
    },
    .full = &proxmark_full,
    .str = proxmark_strings,
};

static void proxmark_realize(USBDevice *dev, Error **errp)
{
    UsbProxmark *m = USB_PROXMARK(dev);
    static const uint8_t lf_config[12] = { 1, 8, 1, 95 };

    m->lf_id = ~0ull;
    if (m->lf_tag && *m->lf_tag && strcmp(m->lf_tag, "none")) {
        char *end;

        m->lf_id = g_ascii_strtoull(m->lf_tag, &end, 16);
        if (*end || strlen(m->lf_tag) != 10) {
            error_setg(errp, "lf-tag: an EM4100's ten hex digits, or none");
            return;
        }
    }
    usb_acm_realize(dev);
    if (dev->serial) {
        usb_desc_set_string(dev, STR_SERIAL, dev->serial);
    }
    m->rx = g_byte_array_new();
    m->mem = g_malloc0(BIGBUF);
    memcpy(m->lf_config, lf_config, sizeof(lf_config));
    m->dbg = 1;
    ntag_make(m->ntag);
}

static void proxmark_unrealize(USBDevice *dev)
{
    UsbProxmark *m = USB_PROXMARK(dev);

    g_byte_array_free(m->rx, true);
    g_free(m->mem);
    usb_acm_unrealize(dev);
}

static const Property proxmark_properties[] = {
    DEFINE_PROP_UINT8("caps", UsbProxmark, caps, 13),
    DEFINE_PROP_BOOL("hf-tag", UsbProxmark, hf_tag, true),
    DEFINE_PROP_STRING("lf-tag", UsbProxmark, lf_tag),
};

static void proxmark_instance_init(Object *obj)
{
    USB_PROXMARK(obj)->lf_tag = g_strdup("0F0368568B");
}

static void proxmark_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);
    UsbAcmClass *ac = USB_ACM_CLASS(oc);

    dc->desc = "Proxmark 5 (a stand-in: its client's protocol, two tags)";
    uc->product_desc = "Proxmark 5";
    uc->usb_desc = &proxmark_desc;
    uc->realize = proxmark_realize;
    uc->unrealize = proxmark_unrealize;
    ac->ep_out = EP_OUT;
    ac->ep_in = EP_IN;
    ac->ep_int = EP_INT;
    ac->rx = proxmark_rx;
    ac->sent = proxmark_sent;
    ac->opened = proxmark_opened;
    ac->bus_reset = proxmark_bus_reset;
    device_class_set_props(dc, proxmark_properties);
}

static const TypeInfo proxmark_info = {
    .name = TYPE_USB_PROXMARK,
    .parent = TYPE_USB_ACM,
    .instance_size = sizeof(UsbProxmark),
    .instance_init = proxmark_instance_init,
    .class_init = proxmark_class_init,
};

static void proxmark_register_types(void)
{
    type_register_static(&proxmark_info);
}

type_init(proxmark_register_types)
