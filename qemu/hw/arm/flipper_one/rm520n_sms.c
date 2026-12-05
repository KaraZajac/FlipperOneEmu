/*
 * The RM520N model's SMS (rm520n_sms.h): its two memories, as the module
 * has them: "SM", the SIM's records (50 messages), and "ME", the module's
 * (255); each message kept as TS 27.005's PDU mode and QMI's raw format
 * give it (its SMSC's address, then its TPDU) with its status. The routes a
 * received message takes by its class (QMI WMS's Set Routes); the SMSC (the
 * SIM's, AT+CSCA's); the last TP-MR given. All of that is kept in a file
 * of the device's (JSON), as the SIM and the module's flash keep it.
 *
 * As a new device has them: each class stored in the module's memory and
 * told, but class 2, the SIM's own (TS 23.038), on the SIM. (The RM520N's AT
 * manual has AT+CPMS at "ME" for all three as it comes; what its QMI
 * routes start at is not published: assumed.)
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "rm520n_sms.h"

int sms_slots(int mem)
{
    return mem == SMS_SM ? SMS_SM_SLOTS : SMS_ME_SLOTS;
}

/* ------------------------------------------------- GSM's 7-bit alphabet */

/* TS 23.038 6.2.1: the default alphabet's characters (Unicode's; ESC,
 * 0x1B, as a space) */
static const uint16_t gsm7_ucs[128] = {
    0x0040, 0x00a3, 0x0024, 0x00a5, 0x00e8, 0x00e9, 0x00f9, 0x00ec,
    0x00f2, 0x00c7, 0x000a, 0x00d8, 0x00f8, 0x000d, 0x00c5, 0x00e5,
    0x0394, 0x005f, 0x03a6, 0x0393, 0x039b, 0x03a9, 0x03a0, 0x03a8,
    0x03a3, 0x0398, 0x039e, 0x0020, 0x00c6, 0x00e6, 0x00df, 0x00c9,
    0x0020, 0x0021, 0x0022, 0x0023, 0x00a4, 0x0025, 0x0026, 0x0027,
    0x0028, 0x0029, 0x002a, 0x002b, 0x002c, 0x002d, 0x002e, 0x002f,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
    0x0038, 0x0039, 0x003a, 0x003b, 0x003c, 0x003d, 0x003e, 0x003f,
    0x00a1, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
    0x0048, 0x0049, 0x004a, 0x004b, 0x004c, 0x004d, 0x004e, 0x004f,
    0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
    0x0058, 0x0059, 0x005a, 0x00c4, 0x00d6, 0x00d1, 0x00dc, 0x00a7,
    0x00bf, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
    0x0068, 0x0069, 0x006a, 0x006b, 0x006c, 0x006d, 0x006e, 0x006f,
    0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
    0x0078, 0x0079, 0x007a, 0x00e4, 0x00f6, 0x00f1, 0x00fc, 0x00e0,
};

/* ... and its extension table's (after ESC): its septet, its character */
static const uint16_t gsm7_ext[][2] = {
    { 0x0a, 0x000c }, { 0x14, 0x005e }, { 0x28, 0x007b }, { 0x29, 0x007d },
    { 0x2f, 0x005c }, { 0x3c, 0x005b }, { 0x3d, 0x007e }, { 0x3e, 0x005d },
    { 0x40, 0x007c }, { 0x65, 0x20ac },
};

/* a septet's character (@ext: the extension table's, after ESC; 0 for one
 * it has not) */
uint32_t sms_gsm7_ucs(uint8_t c, bool ext)
{
    if (!ext) {
        return gsm7_ucs[c & 0x7f];
    }
    for (int i = 0; i < ARRAY_SIZE(gsm7_ext); i++) {
        if (gsm7_ext[i][0] == c) {
            return gsm7_ext[i][1];
        }
    }
    return 0;
}

/* a character as septets: 1, 2 (ESC and the extension table's), or 0 if
 * the alphabet has it not */
int sms_gsm7_of(uint32_t u, uint8_t *out)
{
    for (int i = 0; i < 128; i++) {
        if (gsm7_ucs[i] == u && i != 0x1b) {
            out[0] = i;
            return 1;
        }
    }
    for (int i = 0; i < ARRAY_SIZE(gsm7_ext); i++) {
        if (gsm7_ext[i][1] == u) {
            out[0] = 0x1b;
            out[1] = gsm7_ext[i][0];
            return 2;
        }
    }
    return 0;
}

/* septets as text, in UTF-8 (an ESC before a character the extension
 * table has not: that character's own, TS 23.038 6.2.1.1) */
void sms_gsm7_text(GString *out, const uint8_t *sept, int n)
{
    for (int i = 0; i < n; i++) {
        uint32_t u = sept[i] == 0x1b && i + 1 < n ?
                     sms_gsm7_ucs(sept[++i], true) : 0;

        g_string_append_unichar(out, u ?: sms_gsm7_ucs(sept[i], false));
    }
}

/* septets packed (TS 23.038 6.1.2.1), @septets of them in @octets, the
 * first @skip left out (a user data header's, and its fill bits): how many
 * there were */
int sms_gsm7_unpack(const uint8_t *ud, int octets, int skip, int septets,
                    uint8_t *out)
{
    int k = 0;

    for (int i = skip; i < septets; i++) {
        int o = i * 7 / 8, sh = i * 7 % 8, v;

        if (o >= octets) {
            break;
        }
        v = ud[o] >> sh;
        if (sh > 1 && o + 1 < octets) {
            v |= ud[o + 1] << (8 - sh);
        }
        out[k++] = v & 0x7f;
    }
    return k;
}

/* ------------------------------------------ text mode's character sets */

/* septets packed (TS 23.038 6.1.2.1) after @fill bits (a header's); the
 * octets */
int sms_gsm7_pack(const uint8_t *sept, int n, int fill, uint8_t *out)
{
    int bits = fill + 7 * n, octets = (bits + 7) / 8;

    memset(out, 0, octets);
    for (int i = 0; i < n; i++) {
        int b = fill + 7 * i;

        out[b / 8] |= sept[i] << (b % 8);
        if (b % 8 > 1) {
            out[b / 8 + 1] |= sept[i] >> (8 - b % 8);
        }
    }
    return octets;
}

static int hex_val(char c)
{
    return g_ascii_isxdigit(c) ? g_ascii_xdigit_value(c) : -1;
}

/*
 * Text mode's text from the TE (@in, @n bytes, in its character set
 * @cscs), as the alphabet's septets: Quectel's input conversions (its AT
 * manual's 12.8, tables 15 to 19): "GSM" the septets themselves; "IRA" ISO
 * 8859-1's characters as the alphabet has them (what it has not, and a
 * control character but CR and LF, a space); "UCS2" a hex string of 16-bit
 * characters, each as the alphabet has it (or a space). How many, or -1
 */
int sms_te_septets(const char *in, int n, int cscs, uint8_t *out, int max)
{
    int k = 0;

    for (int i = 0; i < n; ) {
        uint32_t u;
        uint8_t s[2];
        int m;

        if (cscs == SMS_CSCS_GSM) {
            u = 0;
            s[0] = in[i++] & 0x7f;
            m = 1;
        } else {
            if (cscs == SMS_CSCS_UCS2) {
                int v[4];

                if (i + 4 > n) {
                    return -1;
                }
                for (int j = 0; j < 4; j++) {
                    v[j] = hex_val(in[i + j]);
                    if (v[j] < 0) {
                        return -1;
                    }
                }
                u = v[0] << 12 | v[1] << 8 | v[2] << 4 | v[3];
                i += 4;
            } else {
                u = (uint8_t)in[i++];
            }
            m = u == '\r' || u == '\n' || u >= 0x20 ? sms_gsm7_of(u, s) : 0;
            if (!m) {
                s[0] = 0x20;
                m = 1;
            }
        }
        if (k + m > max) {
            return -1;
        }
        memcpy(out + k, s, m);
        k += m;
    }
    return k;
}

/*
 * Septets for the TE, in its character set (Quectel's output conversions):
 * "GSM" the septets themselves, LF as CR LF; "IRA" ISO 8859-1's (what it
 * has not, a space; LF as CR LF); "UCS2" a hex string, each character 16
 * bits
 */
void sms_te_text(GString *out, const uint8_t *sept, int n, int cscs)
{
    for (int i = 0; i < n; i++) {
        bool ext = sept[i] == 0x1b && i + 1 < n &&
                   sms_gsm7_ucs(sept[i + 1], true);
        uint32_t u;

        if (cscs == SMS_CSCS_GSM) {
            if (sept[i] == '\n') {
                g_string_append(out, "\r\n");
            } else {
                g_string_append_c(out, sept[i]);
            }
            continue;
        }
        u = ext ? sms_gsm7_ucs(sept[++i], true) : sms_gsm7_ucs(sept[i], false);
        if (cscs == SMS_CSCS_UCS2) {
            g_string_append_printf(out, "%04X", u);
        } else if (u == '\n') {
            g_string_append(out, "\r\n");
        } else {
            g_string_append_c(out, u <= 0xff ? u : 0x20);
        }
    }
}

/* a string for the TE (a number: ASCII's), in its character set */
void sms_te_str(GString *out, const char *s, int cscs)
{
    for (; *s; s++) {
        if (cscs == SMS_CSCS_UCS2) {
            g_string_append_printf(out, "%04X", (uint8_t)*s);
        } else {
            g_string_append_c(out, *s);
        }
    }
}

/* ... and one from the TE: its ASCII (a hex string's, from UCS2), or
 * false */
bool sms_te_ascii(const char *in, int cscs, char *out, int max)
{
    int n = strlen(in), k = 0;

    for (int i = 0; i < n; ) {
        int c = (uint8_t)in[i++];

        if (cscs == SMS_CSCS_UCS2) {
            int v[4];

            if (i + 3 > n) {
                return false;
            }
            v[0] = hex_val(c);
            for (int j = 1; j < 4; j++) {
                v[j] = hex_val(in[i++]);
            }
            if (v[0] < 0 || v[1] < 0 || v[2] < 0 || v[3] < 0 ||
                v[0] || v[1]) {
                return false;
            }
            c = v[2] << 4 | v[3];
        }
        if (k >= max - 1) {
            return false;
        }
        out[k++] = c;
    }
    out[k] = 0;
    return true;
}

/* ------------------------------------------------------------ addresses */

/*
 * An address (TS 23.040 9.1.2.5: its length in digits; or with @rp an RP
 * address or an SMSC's, TS 24.011 8.2.5.1, its length in octets) as text:
 * "+" first if international, its digits; an alphanumeric one (type of
 * number 101) its GSM 7-bit text, in UTF-8. Its octets in all, or -1
 */
int sms_addr_text(const uint8_t *a, int n, bool rp, char *out, int outn)
{
    int len, octets, k = 0;

    out[0] = 0;
    if (n < 1) {
        return -1;
    }
    len = a[0];
    if (rp && !len) {
        return 1;                               /* (none) */
    }
    octets = rp ? len : (len + 1) / 2 + 1;      /* (its type's and after) */
    if (octets > 11 || 1 + octets > n) {
        return -1;
    }
    if ((a[1] & 0x70) == 0x50) {                /* alphanumeric */
        g_autoptr(GString) text = g_string_new(NULL);
        uint8_t sept[16];
        int septets = (rp ? (octets - 1) * 8 : len * 4) / 7;

        septets = sms_gsm7_unpack(a + 2, octets - 1, 0,
                                  MIN(septets, (int)sizeof(sept)), sept);
        sms_gsm7_text(text, sept, septets);
        g_utf8_strncpy(out, text->str, MIN(g_utf8_strlen(text->str, -1),
                                           (outn - 1) / 4));
        return 1 + octets;
    }
    if ((a[1] & 0x70) == 0x10 && k < outn - 1) {
        out[k++] = '+';                         /* international */
    }
    for (int i = 0; i < (rp ? (octets - 1) * 2 : len) && k < outn - 1;
         i++) {
        int d = a[2 + i / 2] >> (i & 1 ? 4 : 0) & 0xf;

        if (d == 0xf) {
            break;
        }
        out[k++] = "0123456789*#abc"[d];
    }
    out[k] = 0;
    return 1 + octets;
}

static int bcd_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c == '*' ? 0xa : c == '#' ?
           0xb : -1;
}

/* @num as an address (with @rp an RP address): its length, its type
 * (international if "+" first, else unknown; ISDN's plan), its digits two
 * an octet, the first low. Its octets, or -1 if it is no number */
int sms_addr_bcd(const char *num, bool rp, uint8_t *out)
{
    bool intl = num[0] == '+';
    const char *d = num + intl;
    int n = strlen(d);

    if (n > 20) {
        return -1;
    }
    if (rp && !n) {
        out[0] = 0;
        return 1;
    }
    for (int i = 0; i < n; i++) {
        if (bcd_digit(d[i]) < 0) {
            return -1;
        }
    }
    out[0] = rp ? 1 + (n + 1) / 2 : n;
    out[1] = intl ? 0x91 : 0x81;
    for (int i = 0; i < (n + 1) / 2; i++) {
        out[2 + i] = (2 * i + 1 < n ? bcd_digit(d[2 * i + 1]) : 0xf) << 4 |
                     bcd_digit(d[2 * i]);
    }
    return 2 + (n + 1) / 2;
}

/* ---------------------------------------------------------------- TPDUs */

/* TS 23.038 4: a data coding scheme's alphabet and class; and whether it
 * says to discard the message (a message waiting indication's group) */
static void sms_dcs(SmsTpdu *p)
{
    int dcs = p->dcs;

    p->alphabet = SMS_GSM7;
    p->cls = SMS_CLASS_NONE;
    switch (dcs >> 4) {
    case 0x0 ... 0x7:           /* general (01xx: marked for deletion) */
        if (dcs & 0x20) {
            p->alphabet = SMS_8BIT;             /* (compressed: octets) */
        } else if (((dcs >> 2) & 3) == 1) {
            p->alphabet = SMS_8BIT;
        } else if (((dcs >> 2) & 3) == 2) {
            p->alphabet = SMS_UCS2;
        }
        if (dcs & 0x10) {
            p->cls = dcs & 3;
        }
        break;
    case 0xc:                   /* message waiting: discard the message */
        p->mwi_discard = true;
        break;
    case 0xe:                   /* message waiting: stored, UCS2 */
        p->alphabet = SMS_UCS2;
        break;
    case 0xf:                   /* data coding, and the class */
        p->alphabet = dcs & 0x04 ? SMS_8BIT : SMS_GSM7;
        p->cls = dcs & 3;
        break;
    default:                    /* (0xd: stored, GSM 7-bit; reserved) */
        break;
    }
}

/*
 * A TPDU (TS 23.040 9.2.2): one for the modem (an SMS-DELIVER, an
 * SMS-STATUS-REPORT), or with @from_ms one of its own (an SMS-SUBMIT, an
 * SMS-COMMAND). False if it is none of those, or is cut short
 */
bool sms_parse(const uint8_t *t, int n, bool from_ms, SmsTpdu *p)
{
    int k, a, octets;

    memset(p, 0, sizeof(*p));
    p->cls = SMS_CLASS_NONE;
    if (n < 2) {
        return false;
    }
    p->mti = t[0] & 3;
    p->udhi = t[0] & 0x40;
    if (p->mti == 0 && !from_ms) {              /* SMS-DELIVER */
        a = sms_addr_text(t + 1, n - 1, false, p->addr, sizeof(p->addr));
        if (a < 0) {
            return false;
        }
        p->addr_type = t[2];
        k = 1 + a;
        if (k + 2 + 7 + 1 > n) {
            return false;
        }
        p->pid = t[k];
        p->dcs = t[k + 1];
        k += 2 + 7;                             /* (its SCTS) */
    } else if (p->mti == 1 && from_ms) {        /* SMS-SUBMIT */
        int vpf = t[0] >> 3 & 3;

        p->mr = t[1];
        a = sms_addr_text(t + 2, n - 2, false, p->addr, sizeof(p->addr));
        if (a < 0) {
            return false;
        }
        p->addr_type = t[3];
        k = 2 + a;
        if (k + 2 > n) {
            return false;
        }
        p->pid = t[k];
        p->dcs = t[k + 1];
        k += 2;
        if (vpf) {
            p->vp = k;
            k += vpf == 2 ? 1 : 7;
        }
        if (k + 1 > n) {
            return false;
        }
    } else if (p->mti == 2 && !from_ms) {       /* SMS-STATUS-REPORT */
        p->mr = t[1];
        a = sms_addr_text(t + 2, n - 2, false, p->addr, sizeof(p->addr));
        p->addr_type = a > 0 ? t[3] : 0;
        return a > 0 && 2 + a + 7 + 7 + 1 <= n; /* (SCTS, DT, ST) */
    } else if (p->mti == 2 && from_ms) {        /* SMS-COMMAND */
        if (n < 6) {
            return false;
        }
        p->mr = t[1];
        p->pid = t[2];
        a = sms_addr_text(t + 5, n - 5, false, p->addr, sizeof(p->addr));
        if (a < 0 || 5 + a + 1 > n) {
            return false;
        }
        p->addr_type = t[6];
        p->alphabet = SMS_8BIT;
        p->udl = t[5 + a];                      /* (its CDL, CD) */
        p->ud = 5 + a + 1;
        return p->udl <= 156 && p->ud + p->udl <= n;
    } else {
        return false;
    }
    sms_dcs(p);
    p->udl = t[k];
    p->ud = k + 1;
    if (p->udl > (p->alphabet == SMS_GSM7 ? 160 : 140)) {
        return false;
    }
    octets = p->alphabet == SMS_GSM7 ? (p->udl * 7 + 7) / 8 : p->udl;
    return p->ud + octets <= n;
}

/* where a PDU's TPDU starts (after its SMSC's address), or -1 */
int sms_tpdu_off(const uint8_t *pdu, int len)
{
    return len >= 1 && pdu[0] <= 11 && pdu[0] + 1 < len ? pdu[0] + 1 : -1;
}

int sms_count(RmSmsStore *st, int mem)
{
    int n = 0;

    for (int i = 0; i < sms_slots(mem); i++) {
        n += st->mem[mem][i].len != 0;
    }
    return n;
}

/* a message into @mem: at @index (-1: its first free slot), with status
 * @tag. Its index, or -1 if @mem has no room. (Kept at sms_save) */
int sms_put(RmSmsStore *st, int mem, int index, uint8_t tag,
            const uint8_t *pdu, int len)
{
    RmSms *m;

    if (len < 1 || len > SMS_PDU_MAX) {
        return -1;
    }
    for (int i = 0; index < 0 && i < sms_slots(mem); i++) {
        if (!st->mem[mem][i].len) {
            index = i;
        }
    }
    if (index < 0 || index >= sms_slots(mem)) {
        return -1;
    }
    m = &st->mem[mem][index];
    m->tag = tag;
    m->len = len;
    memcpy(m->pdu, pdu, len);
    return index;
}

void sms_drop(RmSmsStore *st, int mem, int index)
{
    st->mem[mem][index].len = 0;
}

/* TS 23.040 9.2.3.9: a message that replaces one (its TP-PID "Replace
 * Short Message Type" 1-7): the index in @mem of a received one with that
 * TP-PID from the same address, or -1 */
int sms_replaces(RmSmsStore *st, int mem, const SmsTpdu *p)
{
    if (p->mti != 0 || p->pid < 0x41 || p->pid > 0x47) {
        return -1;
    }
    for (int i = 0; i < sms_slots(mem); i++) {
        RmSms *m = &st->mem[mem][i];
        int off = sms_tpdu_off(m->pdu, m->len);
        SmsTpdu q;

        if (m->len && m->tag <= SMS_MT_UNREAD && off > 0 &&
            sms_parse(m->pdu + off, m->len - off, false, &q) &&
            q.mti == 0 && q.pid == p->pid && q.addr_type == p->addr_type &&
            !strcmp(q.addr, p->addr)) {
            return i;
        }
    }
    return -1;
}

/*
 * One of the modem's own to send (@raw: an SMSC's address, then an
 * SMS-SUBMIT or SMS-COMMAND, as QMI's raw format and TS 27.005's PDU mode
 * give it), into @out as it goes: its SMSC the module's (+CSCA's) if it
 * gives none, its TP-MR the next of the module's (TS 23.040 9.2.3.6). Its
 * length; -1 if it is no such PDU, -2 if there is no SMSC to send it to
 */
int sms_submit(RmSmsStore *st, const uint8_t *raw, int n, uint8_t *out,
               SmsTpdu *p)
{
    int off = sms_tpdu_off(raw, n), k;

    if (off < 0 || !sms_parse(raw + off, n - off, true, p)) {
        return -1;
    }
    if (raw[0]) {
        memcpy(out, raw, off);
        k = off;
    } else {
        k = sms_addr_bcd(st->smsc, true, out);
        if (k <= 1) {
            return -2;
        }
    }
    if (k + n - off > SMS_PDU_MAX) {
        return -1;
    }
    memcpy(out + k, raw + off, n - off);
    p->mr = out[k + 1] = ++st->mr;
    return k + n - off;
}

/* ------------------------------------------------------ kept, as JSON */

static void sms_defaults(RmSmsStore *st, const char *smsc)
{
    memset(st->mem, 0, sizeof(st->mem));
    for (int c = 0; c < SMS_CLASSES; c++) {
        st->route_storage[c] = c == 2 ? SMS_SM : SMS_ME;
        st->route_action[c] = SMS_STORE;
    }
    st->report_to_client = false;
    g_strlcpy(st->smsc, smsc, sizeof(st->smsc));
    st->mr = 0;
    st->cpms[0] = st->cpms[1] = SMS_ME;
    memcpy(st->cnmi, (uint8_t[]){ 2, 1, 0, 0, 0 }, 5);
}

static bool hex_bytes(const char *hex, uint8_t *out, int max, int *n)
{
    int len = strlen(hex);

    if (len % 2 || len / 2 > max) {
        return false;
    }
    for (int i = 0; i < len / 2; i++) {
        unsigned v;

        if (!g_ascii_isxdigit(hex[2 * i]) ||
            !g_ascii_isxdigit(hex[2 * i + 1]) ||
            sscanf(hex + 2 * i, "%2x", &v) != 1) {
            return false;
        }
        out[i] = v;
    }
    *n = len / 2;
    return true;
}

/* an entry of a list of the file's: its @i-th number, or -1 */
static int64_t list_int(QList *l, int i)
{
    const QListEntry *e = qlist_first(l);
    int64_t v;

    while (e && i--) {
        e = qlist_next(e);
    }
    if (!e || !qobject_to(QNum, qlist_entry_obj(e)) ||
        !qnum_get_try_int(qobject_to(QNum, qlist_entry_obj(e)), &v)) {
        return -1;
    }
    return v;
}

static const char *list_str(QList *l, int i)
{
    const QListEntry *e = qlist_first(l);
    QString *s;

    while (e && i--) {
        e = qlist_next(e);
    }
    s = e ? qobject_to(QString, qlist_entry_obj(e)) : NULL;
    return s ? qstring_get_str(s) : NULL;
}

static const char *const mem_key[SMS_MEMS] = { "sm", "me" };

/* the memories and settings as the file has them (its SMSC @smsc, and the
 * rest as a new device's, if there is none yet); kept there from now */
void sms_load(RmSmsStore *st, const char *file, const char *smsc)
{
    g_autofree char *text = NULL;
    g_autoptr(GError) gerr = NULL;
    QObject *o;
    QDict *d;
    QList *l;

    sms_defaults(st, smsc);
    st->file = g_strdup(file);
    if (!file || !g_file_get_contents(file, &text, NULL, &gerr)) {
        return;                                 /* (a new device's) */
    }
    o = qobject_from_json(text, NULL);
    d = qobject_to(QDict, o);
    if (!d) {
        warn_report("rm520n: %s: not the modem's SMS (JSON): left as it "
                    "is, the SMS as a new device's", file);
        g_free(st->file);
        st->file = NULL;
        qobject_unref(o);
        return;
    }
    for (int m = 0; m < SMS_MEMS; m++) {
        const QListEntry *e;

        l = qdict_get_qlist(d, mem_key[m]);
        for (e = l ? qlist_first(l) : NULL; e; e = qlist_next(e)) {
            QList *x = qobject_to(QList, qlist_entry_obj(e));
            int64_t i = x ? list_int(x, 0) : -1;
            int64_t tag = x ? list_int(x, 1) : -1;
            const char *hex = x ? list_str(x, 2) : NULL;
            uint8_t pdu[SMS_PDU_MAX];
            int n;

            if (i >= 0 && i < sms_slots(m) && tag >= 0 && tag <= 3 && hex &&
                hex_bytes(hex, pdu, sizeof(pdu), &n) &&
                sms_tpdu_off(pdu, n) > 0) {
                sms_put(st, m, i, tag, pdu, n);
            }
        }
    }
    l = qdict_get_qlist(d, "routes");
    for (int c = 0; l && c < SMS_CLASSES; c++) {
        QList *x = NULL;
        const QListEntry *e = qlist_first(l);

        for (int k = 0; e && k < c; k++) {
            e = qlist_next(e);
        }
        x = e ? qobject_to(QList, qlist_entry_obj(e)) : NULL;
        if (x && (list_int(x, 0) == SMS_SM || list_int(x, 0) == SMS_ME ||
                  list_int(x, 0) == SMS_STORAGE_NONE) &&
            list_int(x, 1) >= SMS_DISCARD &&
            list_int(x, 1) <= SMS_TRANSFER_ACK) {
            st->route_storage[c] = list_int(x, 0);
            st->route_action[c] = list_int(x, 1);
        }
    }
    st->report_to_client = qdict_get_try_bool(d, "status-reports", false);
    if (qdict_get_try_str(d, "smsc")) {
        g_strlcpy(st->smsc, qdict_get_try_str(d, "smsc"), sizeof(st->smsc));
    }
    st->mr = qdict_get_try_int(d, "mr", 0);
    l = qdict_get_qlist(d, "cpms");
    for (int i = 0; l && i < 2; i++) {
        if (list_int(l, i) == SMS_SM || list_int(l, i) == SMS_ME) {
            st->cpms[i] = list_int(l, i);
        }
    }
    l = qdict_get_qlist(d, "cnmi");
    for (int i = 0; l && i < 5; i++) {
        if (list_int(l, i) >= 0 && list_int(l, i) <= 3) {
            st->cnmi[i] = list_int(l, i);
        }
    }
    qobject_unref(o);
}

void sms_save(RmSmsStore *st)
{
    g_autoptr(GError) gerr = NULL;
    g_autoptr(QDict) d = qdict_new();
    QList *routes = qlist_new();
    GString *json;

    if (!st->file) {
        return;
    }
    qdict_put_str(d, "smsc", st->smsc);
    qdict_put_int(d, "mr", st->mr);
    for (int c = 0; c < SMS_CLASSES; c++) {
        QList *r = qlist_new();

        qlist_append_int(r, st->route_storage[c]);
        qlist_append_int(r, st->route_action[c]);
        qlist_append(routes, r);
    }
    qdict_put(d, "routes", routes);
    qdict_put_bool(d, "status-reports", st->report_to_client);
    routes = qlist_new();
    for (int i = 0; i < 2; i++) {
        qlist_append_int(routes, st->cpms[i]);
    }
    qdict_put(d, "cpms", routes);
    routes = qlist_new();
    for (int i = 0; i < 5; i++) {
        qlist_append_int(routes, st->cnmi[i]);
    }
    qdict_put(d, "cnmi", routes);
    for (int m = 0; m < SMS_MEMS; m++) {
        QList *l = qlist_new();

        for (int i = 0; i < sms_slots(m); i++) {
            RmSms *s = &st->mem[m][i];
            QList *x;
            g_autofree char *hex = NULL;

            if (!s->len) {
                continue;
            }
            hex = g_malloc(2 * s->len + 1);
            for (int k = 0; k < s->len; k++) {
                snprintf(hex + 2 * k, 3, "%02X", s->pdu[k]);
            }
            x = qlist_new();
            qlist_append_int(x, i);
            qlist_append_int(x, s->tag);
            qlist_append_str(x, hex);
            qlist_append(l, x);
        }
        qdict_put(d, mem_key[m], l);
    }
    json = qobject_to_json_pretty(QOBJECT(d), true);
    g_string_append_c(json, '\n');
    if (!g_file_set_contents(st->file, json->str, json->len, &gerr)) {
        warn_report("rm520n: the SMS not kept: %s", gerr->message);
    }
    g_string_free(json, true);
}
