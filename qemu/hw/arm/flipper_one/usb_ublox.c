/*
 * A u-blox NEO-M9N on USB: a GNSS receiver (GPS, GLONASS, Galileo, BeiDou)
 *
 * 1546:01a9, CDC-ACM at full speed, self-powered, with no serial number, as
 * its descriptors are published (a kernel patch's lsusb). Once a second it
 * says where it is in NMEA 4.11, the messages u-blox sets it to: RMC, VTG,
 * GGA, GSA and GSV for each system, GLL; the first program that opens it
 * reads its boot screen (TXT). It takes UBX, u-blox's own protocol, as
 * gpsd and libraries speak it:
 * - UBX-MON-VER (firmware SPG 4.04, protocol 32.01), UBX-SEC-UNIQID;
 * - UBX-CFG-VALSET, -VALGET and -VALDEL, any item kept, these acted on: the
 *   measurement rate (25 Hz at most, as the receiver's), the solutions'
 *   ratio, the USB port's protocols and messages; and the older UBX-CFG-MSG,
 *   UBX-CFG-RATE and UBX-CFG-PRT, which gpsd uses;
 * - UBX-NAV's messages, asked for or at a rate: PVT, POSLLH, POSECEF,
 *   VELNED, VELECEF, DOP, STATUS, SAT, SIG, TIMEGPS, TIMEUTC, TIMELS, EOE;
 * - UBX-CFG-RST (a cold start has its first fix after 24 s, a hot one after
 *   2: its data sheet's).
 * Its place is "position" (LAT,LON[,ALT]: run --gnss; Greenwich unless
 * told), its time the PC's, its sky always the same one. With no program
 * reading, what it says is lost once its buffer is full.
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

#define TYPE_USB_UBLOX "usb-ublox"
OBJECT_DECLARE_SIMPLE_TYPE(UsbUblox, USB_UBLOX)

#define EP_OUT          1
#define EP_IN           2
#define EP_INT          3

#define BUFFER          16384           /* what waits for a reader, at most */
#define TTFF_COLD_NS    (24 * NANOSECONDS_PER_SECOND)
#define TTFF_HOT_NS     (2 * NANOSECONDS_PER_SECOND)
#define RATE_MIN_MS     40              /* 25 Hz */
#define UBX_MAX         1024            /* a message to it, at most */
#define LEAP_S          18              /* GPS's time ahead of UTC */
#define LEAP_LAST       1483228800      /* ... since: 2017, Unix time */
#define GPS_EPOCH       315964800       /* 6 January 1980, Unix time */
#define WEEK_S          604800
#define GEOID_M         47              /* the geoid above the ellipsoid */

/* its settings (u-blox's configuration items) the model acts on */
#define CFG_RATE_MEAS   0x30210001u     /* ms */
#define CFG_RATE_NAV    0x30210002u     /* measurements a solution */
#define CFG_OUT_UBX     0x10780001u     /* USB's output protocols */
#define CFG_OUT_NMEA    0x10780002u

/* its periodic messages: their class and ID, their rate's item for USB, and
 * the rate it starts with (one every so many solutions) */
enum {
    M_RMC, M_VTG, M_GGA, M_GSA, M_GSV, M_GLL, M_ZDA,        /* NMEA */
    M_POSECEF, M_POSLLH, M_STATUS, M_DOP, M_PVT, M_VELECEF, M_VELNED,
    M_TIMEGPS, M_TIMEUTC, M_TIMELS, M_SAT, M_SIG, M_EOE,    /* UBX-NAV */
    M_NUM
};
static const struct {
    uint8_t cls, id;
    uint32_t item;
    uint8_t rate;
} messages[M_NUM] = {
    [M_RMC] = { 0xf0, 0x04, 0x209100ae, 1 },
    [M_VTG] = { 0xf0, 0x05, 0x209100b3, 1 },
    [M_GGA] = { 0xf0, 0x00, 0x209100bd, 1 },
    [M_GSA] = { 0xf0, 0x02, 0x209100c2, 1 },
    [M_GSV] = { 0xf0, 0x03, 0x209100c7, 1 },
    [M_GLL] = { 0xf0, 0x01, 0x209100cc, 1 },
    [M_ZDA] = { 0xf0, 0x08, 0x209100db, 0 },
    [M_POSECEF] = { 0x01, 0x01, 0x20910027, 0 },
    [M_POSLLH] = { 0x01, 0x02, 0x2091002c, 0 },
    [M_STATUS] = { 0x01, 0x03, 0x2091001d, 0 },
    [M_DOP] = { 0x01, 0x04, 0x2091003b, 0 },
    [M_PVT] = { 0x01, 0x07, 0x20910009, 0 },
    [M_VELECEF] = { 0x01, 0x11, 0x20910040, 0 },
    [M_VELNED] = { 0x01, 0x12, 0x20910045, 0 },
    [M_TIMEGPS] = { 0x01, 0x20, 0x2091004a, 0 },
    [M_TIMEUTC] = { 0x01, 0x21, 0x2091005e, 0 },
    [M_TIMELS] = { 0x01, 0x26, 0x20910063, 0 },
    [M_SAT] = { 0x01, 0x35, 0x20910018, 0 },
    [M_SIG] = { 0x01, 0x43, 0x20910348, 0 },
    [M_EOE] = { 0x01, 0x61, 0x20910162, 0 },
};

static bool is_nav(int m)
{
    return messages[m].cls == 0x01;
}

/* the sky: each system's satellites, number, elevation, azimuth, C/N0 */
typedef struct Sat {
    uint8_t sv, elev;
    uint16_t azim;
    uint8_t cno;
} Sat;

static const Sat gps[] = {
    { 2, 41, 62, 42 }, { 5, 18, 201, 36 }, { 7, 12, 330, 33 },
    { 8, 64, 118, 45 }, { 10, 33, 154, 40 }, { 15, 9, 24, 30 },
    { 16, 27, 281, 39 }, { 18, 22, 63, 37 }, { 23, 47, 253, 43 },
    { 27, 78, 312, 46 },
};
static const Sat glonass[] = {
    { 66, 31, 49, 38 }, { 67, 62, 119, 43 }, { 68, 24, 196, 34 },
    { 76, 15, 14, 31 }, { 77, 44, 322, 40 }, { 78, 28, 261, 37 },
    { 86, 11, 98, 29 },
};
static const Sat galileo[] = {
    { 3, 36, 71, 41 }, { 5, 14, 210, 33 }, { 8, 52, 164, 43 },
    { 13, 25, 302, 38 }, { 15, 66, 241, 44 }, { 24, 19, 128, 35 },
    { 26, 40, 39, 40 },
};
static const Sat beidou[] = {
    { 11, 20, 88, 35 }, { 12, 48, 147, 42 }, { 20, 29, 231, 38 },
    { 21, 57, 290, 43 }, { 22, 35, 56, 40 }, { 29, 24, 260, 36 },
    { 34, 16, 322, 32 }, { 35, 43, 184, 41 },
};

#define SATS (ARRAY_SIZE(gps) + ARRAY_SIZE(glonass) + ARRAY_SIZE(galileo) + \
              ARRAY_SIZE(beidou))

/* (NMEA's talker and signal, its system's ID; UBX's system, and what NMEA
 * adds to a satellite's number) */
static const struct {
    const char *talker;
    const Sat *sats;
    int n;
    char signal;
    uint8_t gnss, more;
} systems[] = {
    { "GP", gps, ARRAY_SIZE(gps), '1', 0, 0 },
    { "GL", glonass, ARRAY_SIZE(glonass), '1', 6, 64 },
    { "GA", galileo, ARRAY_SIZE(galileo), '7', 2, 0 },
    { "GB", beidou, ARRAY_SIZE(beidou), '1', 3, 0 },
};

/* a GLONASS satellite's frequency by its slot, from 1: its channel and 7 */
static const uint8_t glonass_freq[24] = {
    8, 3, 12, 13, 8, 3, 12, 13, 5, 0, 7, 6, 5, 0, 7, 6, 11, 4, 10, 9, 11, 4,
    10, 9,
};

struct UsbUblox {
    UsbAcm parent_obj;
    char *position;                     /* the property */
    double lat, lon, alt;
    QEMUTimer *epoch;
    int64_t start_ns, fix_ns;           /* its start, its first fix */
    uint64_t solutions;
    bool greeted;                       /* its boot screen has been read */
    uint8_t rate[M_NUM];
    uint32_t meas_ms, nav;
    bool out_ubx, out_nmea;
    uint16_t prt_in, prt_out;           /* UBX-CFG-PRT's masks, as set */
    GHashTable *items;                  /* the other items, as set */
    uint8_t rx[UBX_MAX + 8];
    unsigned rx_n;
};

static int64_t now_ns(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* ------------------------------------------------------- what it says */

static void say(UsbUblox *u, const void *b, unsigned n)
{
    if (usb_acm_waiting(USB_ACM(u)) + n <= BUFFER) {
        usb_acm_send(USB_ACM(u), b, n);
    }
}

/* a sentence, its checksum the XOR of what is between $ and * */
static void G_GNUC_PRINTF(2, 3) nmea(UsbUblox *u, const char *fmt, ...)
{
    g_autofree char *body = NULL, *line = NULL;
    uint8_t x = 0;
    va_list ap;

    va_start(ap, fmt);
    body = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    for (const char *c = body; *c; c++) {
        x ^= (uint8_t)*c;
    }
    line = g_strdup_printf("$%s*%02X\r\n", body, x);
    say(u, line, strlen(line));
}

static void ubx(UsbUblox *u, uint8_t cls, uint8_t id, const uint8_t *b,
                unsigned n)
{
    g_autofree uint8_t *f = g_malloc(n + 8);
    uint8_t ck_a = 0, ck_b = 0;

    f[0] = 0xb5;
    f[1] = 0x62;
    f[2] = cls;
    f[3] = id;
    stw_le_p(f + 4, n);
    if (n) {
        memcpy(f + 6, b, n);
    }
    for (unsigned i = 2; i < n + 6; i++) {
        ck_a += f[i];
        ck_b += ck_a;
    }
    f[n + 6] = ck_a;
    f[n + 7] = ck_b;
    say(u, f, n + 8);
}

static void ack(UsbUblox *u, uint8_t cls, uint8_t id, bool ok)
{
    uint8_t b[2] = { cls, id };

    ubx(u, 0x05, ok, b, 2);
}

static bool fixed(UsbUblox *u)
{
    return now_ns() >= u->fix_ns;
}

static void start(UsbUblox *u, int64_t ttff_ns)
{
    u->start_ns = now_ns();
    u->fix_ns = u->start_ns + ttff_ns;
}

/* solutions come at whole multiples of their step of UTC, the PC's: the
 * next one's moment, and the time that the one at hand is for */
static int64_t step_ms(UsbUblox *u)
{
    return (int64_t)u->meas_ms * u->nav;
}

static void epoch_next(UsbUblox *u)
{
    int64_t ms = qemu_clock_get_ns(QEMU_CLOCK_HOST) / 1000000, st = step_ms(u);
    int64_t left = st - ms % st;

    if (left < st / 2) {                        /* (its timer ran early) */
        left += st;
    }
    timer_mod(u->epoch, now_ns() + left * 1000000);
}

static GDateTime *utc(UsbUblox *u, int *ms)
{
    int64_t t = qemu_clock_get_ns(QEMU_CLOCK_HOST) / 1000000, st = step_ms(u);

    t = (t + st / 2) / st * st;
    *ms = t % 1000;
    return g_date_time_new_from_unix_utc(t / 1000);
}

/* NMEA's ddmm.mmmmm of @deg, and its hemisphere */
static char *angle(double deg, bool lon)
{
    double a = fabs(deg);
    int d = (int)a;

    return g_strdup_printf(lon ? "%03d%08.5f,%c" : "%02d%08.5f,%c", d,
                           (a - d) * 60, lon ? (deg < 0 ? 'W' : 'E') :
                           (deg < 0 ? 'S' : 'N'));
}

/* the solution at hand in UBX-NAV's message @m */
static void nav(UsbUblox *u, int m)
{
    uint8_t b[8 + 16 * SATS] = { 0 }, *p = b + 8;
    double lat = u->lat * M_PI / 180, lon = u->lon * M_PI / 180;
    double h = u->alt + GEOID_M, r;             /* (on WGS 84's ellipsoid) */
    int ms, n = 0;
    bool ok = fixed(u);
    g_autoptr(GDateTime) t = utc(u, &ms);
    int64_t unix_s = g_date_time_to_unix(t), gps_s = unix_s - GPS_EPOCH +
                                                     LEAP_S;

    stl_le_p(b, gps_s % WEEK_S * 1000 + ms);
    switch (m) {
    case M_POSECEF:
        r = 6378137 / sqrt(1 - 0.00669437999014 * sin(lat) * sin(lat));
        if (ok) {                               /* (cm) */
            stl_le_p(b + 4, lround((r + h) * cos(lat) * cos(lon) * 100));
            stl_le_p(b + 8, lround((r + h) * cos(lat) * sin(lon) * 100));
            stl_le_p(b + 12, lround((r * (1 - 0.00669437999014) + h) *
                                    sin(lat) * 100));
        }
        stl_le_p(b + 16, ok ? 258 : 0xffffffff);
        n = 20;
        break;
    case M_POSLLH:
        if (ok) {
            stl_le_p(b + 4, lround(u->lon * 1e7));
            stl_le_p(b + 8, lround(u->lat * 1e7));
            stl_le_p(b + 12, lround(h * 1000));
            stl_le_p(b + 16, lround(u->alt * 1000));
        }
        stl_le_p(b + 20, ok ? 1500 : 0xffffffff);
        stl_le_p(b + 24, ok ? 2100 : 0xffffffff);
        n = 28;
        break;
    case M_STATUS:
        b[4] = ok ? 3 : 0;                      /* a 3D fix */
        b[5] = ok ? 0x0d : 0;                   /* it is good; week, time */
        b[7] = 0x08;                            /* no spoofing */
        stl_le_p(b + 8, ok ? (u->fix_ns - u->start_ns) / 1000000 : 0);
        stl_le_p(b + 12, (now_ns() - u->start_ns) / 1000000);
        n = 16;
        break;
    case M_DOP: {
        /* geometric, position, time, vertical, horizontal, north, east */
        static const uint8_t dop[7] = { 110, 95, 55, 80, 52, 41, 32 };

        for (int i = 0; i < 7; i++) {
            stw_le_p(b + 4 + 2 * i, ok ? dop[i] : 9999);
        }
        n = 18;
        break;
    }
    case M_PVT:
        stw_le_p(b + 4, g_date_time_get_year(t));
        b[6] = g_date_time_get_month(t);
        b[7] = g_date_time_get_day_of_month(t);
        b[8] = g_date_time_get_hour(t);
        b[9] = g_date_time_get_minute(t);
        b[10] = g_date_time_get_second(t);
        b[11] = ok ? 0x07 : 0x03;               /* the date, the time valid */
        stl_le_p(b + 12, ok ? 25 : 1000000);
        stl_le_p(b + 16, ms * 1000000);
        stl_le_p(b + 40, ok ? 1500 : 0xffffffff);
        stl_le_p(b + 44, ok ? 2100 : 0xffffffff);
        stw_le_p(b + 76, ok ? 95 : 9999);       /* the position's DOP */
        if (ok) {
            b[20] = 3;                          /* a 3D fix */
            b[21] = 0x01;
            b[23] = SATS;
            stl_le_p(b + 24, lround(u->lon * 1e7));
            stl_le_p(b + 28, lround(u->lat * 1e7));
            stl_le_p(b + 32, lround(h * 1000));
            stl_le_p(b + 36, lround(u->alt * 1000));
            stl_le_p(b + 68, 90);               /* the speed's accuracy */
            stl_le_p(b + 72, 1800000);
        }
        n = 92;
        break;
    case M_VELECEF:                             /* (it stands still) */
        stl_le_p(b + 16, ok ? 9 : 0xffffffff);
        n = 20;
        break;
    case M_VELNED:
        stl_le_p(b + 28, ok ? 9 : 0xffffffff);
        stl_le_p(b + 32, ok ? 1800000 : 18000000);
        n = 36;
        break;
    case M_TIMEGPS:
        stw_le_p(b + 8, gps_s / WEEK_S);
        b[10] = LEAP_S;
        b[11] = ok ? 0x07 : 0;                  /* time, week, leap seconds */
        stl_le_p(b + 12, ok ? 25 : 0xffffffff);
        n = 16;
        break;
    case M_TIMEUTC:
        stl_le_p(b + 4, ok ? 25 : 0xffffffff);
        stw_le_p(b + 12, g_date_time_get_year(t));
        b[14] = g_date_time_get_month(t);
        b[15] = g_date_time_get_day_of_month(t);
        b[16] = g_date_time_get_hour(t);
        b[17] = g_date_time_get_minute(t);
        b[18] = g_date_time_get_second(t);
        b[19] = ok ? 0x37 : 0;                  /* (UTC as USNO has it) */
        stl_le_p(b + 8, ms * 1000000);
        n = 20;
        break;
    case M_TIMELS:
        if (ok) {
            int64_t last = LEAP_LAST - 1 - GPS_EPOCH;   /* (its last day) */

            b[8] = b[10] = 2;                   /* as GPS says */
            b[9] = LEAP_S;
            stl_le_p(b + 12, LEAP_LAST - unix_s);
            stw_le_p(b + 16, last / WEEK_S);
            stw_le_p(b + 18, last % WEEK_S / 86400 + 1);
            b[23] = 0x03;
        }
        n = 24;
        break;
    case M_SAT:
    case M_SIG:
        b[4] = m == M_SAT;                      /* the message's version */
        for (int i = 0; ok && i < ARRAY_SIZE(systems); i++) {
            for (int k = 0; k < systems[i].n; k++) {
                const Sat *v = &systems[i].sats[k];

                p[0] = systems[i].gnss;
                p[1] = v->sv - systems[i].more;
                if (m == M_SAT) {
                    p[2] = v->cno;
                    p[3] = v->elev;
                    stw_le_p(p + 4, v->azim);
                    /* locked, used, healthy, by its ephemeris */
                    stl_le_p(p + 8, 0x191f);
                    p += 12;
                } else {
                    p[3] = systems[i].more ? glonass_freq[p[1] - 1] : 0;
                    p[6] = v->cno;
                    p[7] = 7;                   /* locked */
                    p[9] = 1;                   /* GPS's ionosphere */
                    stw_le_p(p + 10, 0x29);     /* healthy, used */
                    p += 16;
                }
                b[5]++;
            }
        }
        n = p - b;
        break;
    case M_EOE:
        n = 4;
        break;
    }
    ubx(u, messages[m].cls, messages[m].id, b, n);
}

static void message(UsbUblox *u, int m, const char *hms, const char *dmy,
                    const char *lat, const char *lon, bool ok, GDateTime *t)
{
    switch (m) {
    case M_RMC:
        if (ok) {
            nmea(u, "GNRMC,%s,A,%s,%s,0.005,,%s,,,A,V", hms, lat, lon, dmy);
        } else {
            nmea(u, "GNRMC,%s,V,,,,,,,%s,,,N,V", hms, dmy);
        }
        break;
    case M_VTG:
        nmea(u, ok ? "GNVTG,,T,,M,0.005,N,0.009,K,A" :
             "GNVTG,,,,,,,,,N");
        break;
    case M_GGA:
        if (ok) {
            nmea(u, "GNGGA,%s,%s,%s,1,12,0.52,%.1f,M,%d.0,M,,", hms, lat, lon,
                 u->alt, GEOID_M);
        } else {
            nmea(u, "GNGGA,%s,,,,,0,00,99.99,,,,,,", hms);
        }
        break;
    case M_GSA:
        for (int i = 0; i < ARRAY_SIZE(systems); i++) {
            g_autoptr(GString) l = g_string_new(NULL);

            for (int k = 0; k < 12; k++) {
                if (ok && k < systems[i].n) {
                    g_string_append_printf(l, ",%02d", systems[i].sats[k].sv);
                } else {
                    g_string_append_c(l, ',');
                }
            }
            nmea(u, "GNGSA,A,%d%s,%s,%d", ok ? 3 : 1, l->str,
                 ok ? "0.95,0.52,0.80" : "99.99,99.99,99.99", i + 1);
        }
        break;
    case M_GSV:
        for (int i = 0; i < ARRAY_SIZE(systems); i++) {
            int n = ok ? systems[i].n : 0, lines = DIV_ROUND_UP(n, 4);

            if (!n) {
                nmea(u, "%sGSV,1,1,00,0", systems[i].talker);
            }
            for (int l = 0; l < lines; l++) {
                g_autoptr(GString) s = g_string_new(NULL);

                for (int k = 4 * l; k < MIN(4 * l + 4, n); k++) {
                    const Sat *v = &systems[i].sats[k];

                    g_string_append_printf(s, ",%02d,%02d,%03d,%02d", v->sv,
                                           v->elev, v->azim, v->cno);
                }
                nmea(u, "%sGSV,%d,%d,%02d%s,%c", systems[i].talker, lines,
                     l + 1, n, s->str, systems[i].signal);
            }
        }
        break;
    case M_GLL:
        if (ok) {
            nmea(u, "GNGLL,%s,%s,%s,A,A", lat, lon, hms);
        } else {
            nmea(u, "GNGLL,,,,,%s,V,N", hms);
        }
        break;
    case M_ZDA:
        nmea(u, "GNZDA,%s,%02d,%02d,%04d,00,00", hms,
             g_date_time_get_day_of_month(t), g_date_time_get_month(t),
             g_date_time_get_year(t));
        break;
    }
}

static void epoch(void *opaque)
{
    UsbUblox *u = opaque;
    int ms;
    g_autoptr(GDateTime) t = utc(u, &ms);
    g_autofree char *lat = angle(u->lat, false), *lon = angle(u->lon, true);
    char hms[16], dmy[16];
    bool ok = fixed(u);

    epoch_next(u);
    snprintf(hms, sizeof(hms), "%02d%02d%02d.%02d",
             g_date_time_get_hour(t), g_date_time_get_minute(t),
             g_date_time_get_second(t), ms / 10);
    snprintf(dmy, sizeof(dmy), "%02d%02d%02d",
             g_date_time_get_day_of_month(t), g_date_time_get_month(t),
             g_date_time_get_year(t) % 100);
    for (int m = 0; m < M_NUM; m++) {
        if (!u->rate[m] || u->solutions % u->rate[m]) {
            continue;
        }
        if (is_nav(m)) {
            if (u->out_ubx) {
                nav(u, m);
            }
        } else if (u->out_nmea) {
            message(u, m, hms, dmy, lat, lon, ok, t);
        }
    }
    u->solutions++;
}

static const char *const greeting[] = {
    "u-blox AG - www.u-blox.com", "HW UBX 9 00190000", "EXT CORE 4.04",
    "FWVER=SPG 4.04", "PROTVER=32.01", "MOD=NEO-M9N", "GPS;GLO;GAL;BDS",
    "SBAS;QZSS", "ANTSTATUS=OK",
};

/* ------------------------------------------------- what it is told (UBX) */

static uint32_t item_get(UsbUblox *u, uint32_t item, bool *known)
{
    gpointer v;

    *known = true;
    switch (item) {
    case CFG_RATE_MEAS:
        return u->meas_ms;
    case CFG_RATE_NAV:
        return u->nav;
    case CFG_OUT_UBX:
        return u->out_ubx;
    case CFG_OUT_NMEA:
        return u->out_nmea;
    }
    for (int m = 0; m < M_NUM; m++) {
        if (item == messages[m].item) {
            return u->rate[m];
        }
    }
    *known = g_hash_table_lookup_extended(u->items, GUINT_TO_POINTER(item),
                                          NULL, &v);
    return *known ? GPOINTER_TO_UINT(v) : 0;
}

static void rate_set(UsbUblox *u, uint32_t meas_ms, uint32_t nav)
{
    u->meas_ms = MAX(meas_ms, RATE_MIN_MS);
    u->nav = MIN(MAX(nav, 1), 127);
    epoch_next(u);
}

static void item_set(UsbUblox *u, uint32_t item, uint32_t v)
{
    switch (item) {
    case CFG_RATE_MEAS:
        rate_set(u, v, u->nav);
        return;
    case CFG_RATE_NAV:
        rate_set(u, u->meas_ms, v);
        return;
    case CFG_OUT_UBX:
        u->out_ubx = v;
        return;
    case CFG_OUT_NMEA:
        u->out_nmea = v;
        return;
    }
    for (int m = 0; m < M_NUM; m++) {
        if (item == messages[m].item) {
            u->rate[m] = v;
            return;
        }
    }
    g_hash_table_insert(u->items, GUINT_TO_POINTER(item),
                        GUINT_TO_POINTER(v));
}

/* an item's value, bytes: by its key's size field (0: no such size) */
static unsigned item_size(uint32_t item)
{
    static const uint8_t size[8] = { 0, 1, 1, 2, 4, 8 };

    return size[(item >> 28) & 7];
}

static void valset(UsbUblox *u, const uint8_t *b, unsigned n)
{
    bool ok = n >= 4;

    for (int pass = 0; ok && pass < 2; pass++) { /* (all of it, or none) */
        for (unsigned i = 4; i < n; ) {
            uint32_t item = n - i >= 4 ? ldl_le_p(b + i) : 0;
            unsigned size = item_size(item);

            if (!size || n - i < 4 + size) {
                ok = false;
                break;
            }
            if (pass) {
                item_set(u, item, size == 1 ? b[i + 4] :
                         size == 2 ? lduw_le_p(b + i + 4) :
                         ldl_le_p(b + i + 4));
            }
            i += 4 + size;
        }
    }
    ack(u, 0x06, 0x8a, ok);
}

static void valget(UsbUblox *u, const uint8_t *b, unsigned n)
{
    uint8_t out[4 + 12 * 64] = { 1 };
    unsigned len = 4;

    if (n < 8) {
        ack(u, 0x06, 0x8b, false);
        return;
    }
    out[1] = b[1];
    for (unsigned i = 4; i + 4 <= n && len + 12 <= sizeof(out); i += 4) {
        uint32_t item = ldl_le_p(b + i), v;
        unsigned size = item_size(item);
        bool known;

        v = item_get(u, item, &known);
        if (!size || !known) {
            ack(u, 0x06, 0x8b, false);
            return;
        }
        stl_le_p(out + len, item);
        stq_le_p(out + len + 4, v);
        len += 4 + size;
    }
    ubx(u, 0x06, 0x8b, out, len);
    ack(u, 0x06, 0x8b, true);
}

static void mon_ver(UsbUblox *u)
{
    static const char *const ext[] = {
        "FWVER=SPG 4.04", "PROTVER=32.01", "MOD=NEO-M9N", "GPS;GLO;GAL;BDS",
        "SBAS;QZSS",
    };
    uint8_t b[40 + 30 * ARRAY_SIZE(ext)] = { 0 };

    strcpy((char *)b, "EXT CORE 4.04");
    strcpy((char *)b + 30, "00190000");
    for (int i = 0; i < ARRAY_SIZE(ext); i++) {
        strcpy((char *)b + 40 + 30 * i, ext[i]);
    }
    ubx(u, 0x0a, 0x04, b, sizeof(b));
}

/* UBX-CFG-MSG: a message's rate, USB's or all six ports', or which it has */
static void cfg_msg(UsbUblox *u, const uint8_t *b, unsigned n)
{
    bool ok = n >= 3;

    for (int m = 0; n >= 2 && m < M_NUM; m++) {
        if (messages[m].cls != b[0] || messages[m].id != b[1]) {
            continue;
        }
        if (n == 2) {
            uint8_t out[8] = { b[0], b[1] };

            memset(out + 2, messages[m].rate, 5);
            out[5] = u->rate[m];
            ubx(u, 0x06, 0x01, out, sizeof(out));
        } else {
            u->rate[m] = n >= 8 ? b[5] : b[2];
        }
        ok = true;
    }
    /* (NAV-SOL and NAV-SVINFO: older receivers', which gpsd tries) */
    if (n >= 2 && b[0] == 0x01 && (b[1] == 0x06 || b[1] == 0x30)) {
        ok = false;
    }
    ack(u, 0x06, 0x01, ok);
}

/* UBX-CFG-PRT: a port's protocols; USB's is 3, the others lead nowhere */
static void cfg_prt(UsbUblox *u, const uint8_t *b, unsigned n)
{
    uint8_t out[20] = { 3 };

    if (n >= 20) {
        if (b[0] == 3) {
            u->prt_in = lduw_le_p(b + 12);
            u->prt_out = lduw_le_p(b + 14);
            u->out_ubx = u->prt_out & 1;
            u->out_nmea = u->prt_out & 2;
        }
    } else if (!n || b[0] == 3) {
        stw_le_p(out + 12, u->prt_in);
        stw_le_p(out + 14, (u->prt_out & ~3) | u->out_nmea << 1 | u->out_ubx);
        ubx(u, 0x06, 0x00, out, sizeof(out));
    } else {
        qemu_log_mask(LOG_UNIMP, "ublox: UBX-CFG-PRT asked for port %d: not "
                      "modelled\n", b[0]);
        ack(u, 0x06, 0x00, false);
        return;
    }
    ack(u, 0x06, 0x00, true);
}

static void defaults(UsbUblox *u)
{
    for (int m = 0; m < M_NUM; m++) {
        u->rate[m] = messages[m].rate;
    }
    u->out_ubx = u->out_nmea = true;
    u->prt_in = 0x27;                           /* UBX, NMEA, RTCM 2 and 3 */
    u->prt_out = 0x03;
    g_hash_table_remove_all(u->items);
    rate_set(u, 1000, 1);
}

static void ubx_rx(UsbUblox *u, uint8_t cls, uint8_t id, const uint8_t *b,
                   unsigned n)
{
    static const uint8_t uniq[9] = { 1, 0, 0, 0, 0xf1, 0x1b, 0x9e, 0x40,
                                     0x21 };
    uint8_t out[8];

    for (int m = 0; !n && m < M_NUM; m++) {
        if (is_nav(m) && messages[m].cls == cls && messages[m].id == id) {
            nav(u, m);
            return;
        }
    }
    switch (cls << 8 | id) {
    case 0x0a04:                                /* UBX-MON-VER */
        mon_ver(u);
        break;
    case 0x2703:                                /* UBX-SEC-UNIQID */
        ubx(u, cls, id, uniq, sizeof(uniq));
        break;
    case 0x068a:                                /* UBX-CFG-VALSET */
        valset(u, b, n);
        break;
    case 0x068b:                                /* UBX-CFG-VALGET */
        valget(u, b, n);
        break;
    case 0x068c:                                /* UBX-CFG-VALDEL */
        ack(u, cls, id, true);
        break;
    case 0x0608:                                /* UBX-CFG-RATE */
        if (n >= 4) {
            rate_set(u, lduw_le_p(b), lduw_le_p(b + 2));
        } else {
            stw_le_p(out, u->meas_ms);
            stw_le_p(out + 2, u->nav);
            stw_le_p(out + 4, 1);
            ubx(u, cls, id, out, 6);
        }
        ack(u, cls, id, true);
        break;
    case 0x0601:                                /* UBX-CFG-MSG */
        cfg_msg(u, b, n);
        break;
    case 0x0600:                                /* UBX-CFG-PRT */
        cfg_prt(u, b, n);
        break;
    case 0x0604:                                /* UBX-CFG-RST */
        if (n >= 4) {
            start(u, lduw_le_p(b) ? TTFF_COLD_NS : TTFF_HOT_NS);
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "ublox: UBX %02x %02x, %u bytes: not "
                      "modelled\n", cls, id, n);
        if (cls == 0x06) {
            ack(u, cls, id, false);
        }
    }
}

static void ublox_rx(UsbAcm *a, const uint8_t *b, unsigned n)
{
    UsbUblox *u = USB_UBLOX(a);

    for (unsigned i = 0; i < n; i++) {
        unsigned len;

        u->rx[u->rx_n++] = b[i];
        if ((u->rx_n == 1 && u->rx[0] != 0xb5) ||
            (u->rx_n == 2 && u->rx[1] != 0x62)) {
            u->rx_n = u->rx[u->rx_n - 1] == 0xb5;   /* (NMEA to it, RTCM: */
            u->rx[0] = 0xb5;                        /* passed over) */
            continue;
        }
        if (u->rx_n < 6) {
            continue;
        }
        len = lduw_le_p(u->rx + 4);
        if (len > UBX_MAX) {
            u->rx_n = 0;
        } else if (u->rx_n == len + 8) {
            uint8_t ck_a = 0, ck_b = 0;

            for (unsigned k = 2; k < len + 6; k++) {
                ck_a += u->rx[k];
                ck_b += ck_a;
            }
            u->rx_n = 0;
            if (ck_a == u->rx[len + 6] && ck_b == u->rx[len + 7]) {
                ubx_rx(u, u->rx[2], u->rx[3], u->rx + 6, len);
            }
        }
    }
}

static void ublox_opened(UsbAcm *a, bool open)
{
    UsbUblox *u = USB_UBLOX(a);

    if (!open) {
        return;
    }
    usb_acm_drop(a);                            /* (what nobody read) */
    if (!u->greeted) {
        u->greeted = true;
        for (int i = 0; i < ARRAY_SIZE(greeting); i++) {
            nmea(u, "GNTXT,01,01,02,%s", greeting[i]);
        }
    }
}

/* ------------------------------------------------------- the device */

enum { STR_MANUFACTURER = 1, STR_PRODUCT };

static const USBDescStrings ublox_strings = {
    [STR_MANUFACTURER] = "u-blox AG - www.u-blox.com",
    [STR_PRODUCT] = "u-blox GNSS receiver",
};

static USBDescOther ublox_functional[] = {
    { .data = (const uint8_t[]){ 5, 0x24, 0x00, 0x10, 0x01 } },
    { .data = (const uint8_t[]){ 4, 0x24, 0x02, 0x02 } },
    { .data = (const uint8_t[]){ 5, 0x24, 0x01, 0x03, 1 } },
};

static const USBDescDevice ublox_full = {
    .bcdUSB = 0x0110, .bDeviceClass = USB_CLASS_COMM,
    .bMaxPacketSize0 = 64, .bNumConfigurations = 1,
    .confs = (USBDescConfig[]) { {
        .bNumInterfaces = 2, .bConfigurationValue = 1,
        .bmAttributes = USB_CFG_ATT_ONE | USB_CFG_ATT_SELFPOWER,
        .nif = 2,
        .ifs = USB_ACM_IFACES(ublox_functional, ARRAY_SIZE(ublox_functional),
                              0xff, EP_OUT, EP_IN, EP_INT),
    } },
};

static const USBDesc ublox_desc = {
    .id = {
        .idVendor = 0x1546, .idProduct = 0x01a9, .bcdDevice = 0x0404,
        .iManufacturer = STR_MANUFACTURER, .iProduct = STR_PRODUCT,
    },
    .full = &ublox_full,
    .str = ublox_strings,
};

static void ublox_realize(USBDevice *dev, Error **errp)
{
    UsbUblox *u = USB_UBLOX(dev);

    u->lat = 51.47794;                          /* Greenwich, as the modem */
    u->lon = -0.00146;
    u->alt = 46;
    if (u->position && *u->position) {
        g_auto(GStrv) w = g_strsplit(u->position, ",", 4);
        double v[3] = { 0, 0, 0 };
        int n = g_strv_length(w);
        bool ok = n == 2 || n == 3;

        for (int i = 0; ok && i < n; i++) {
            char *end;

            v[i] = g_ascii_strtod(w[i], &end);
            ok = *w[i] && !*end;
        }
        if (!ok || fabs(v[0]) > 90 || fabs(v[1]) > 180) {
            error_setg(errp, "position: LAT,LON[,ALT], degrees and metres");
            return;
        }
        u->lat = v[0];
        u->lon = v[1];
        u->alt = v[2];
    }
    usb_acm_realize(dev);
    u->items = g_hash_table_new(NULL, NULL);
    u->epoch = timer_new_ns(QEMU_CLOCK_VIRTUAL, epoch, u);
}

/* its power gone: what it was told is forgotten, and where it is (its
 * backup supply went too) */
static void ublox_power_reset(DeviceState *dev)
{
    UsbUblox *u = USB_UBLOX(dev);

    defaults(u);
    u->solutions = 0;
    u->greeted = false;
    u->rx_n = 0;
    start(u, TTFF_COLD_NS);
}

static void ublox_unrealize(USBDevice *dev)
{
    UsbUblox *u = USB_UBLOX(dev);

    timer_free(u->epoch);
    g_hash_table_destroy(u->items);
    usb_acm_unrealize(dev);
}

static const Property ublox_properties[] = {
    DEFINE_PROP_STRING("position", UsbUblox, position),
};

static void ublox_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    USBDeviceClass *uc = USB_DEVICE_CLASS(oc);
    UsbAcmClass *ac = USB_ACM_CLASS(oc);

    dc->desc = "u-blox NEO-M9N GNSS receiver";
    uc->product_desc = "u-blox NEO-M9N";
    uc->usb_desc = &ublox_desc;
    uc->realize = ublox_realize;
    uc->unrealize = ublox_unrealize;
    ac->ep_out = EP_OUT;
    ac->ep_in = EP_IN;
    ac->ep_int = EP_INT;
    ac->rx = ublox_rx;
    ac->opened = ublox_opened;
    device_class_set_props(dc, ublox_properties);
    device_class_set_legacy_reset(dc, ublox_power_reset);
}

static const TypeInfo ublox_info = {
    .name = TYPE_USB_UBLOX,
    .parent = TYPE_USB_ACM,
    .instance_size = sizeof(UsbUblox),
    .class_init = ublox_class_init,
};

static void ublox_register_types(void)
{
    type_register_static(&ublox_info);
}

type_init(ublox_register_types)
