/*
 * A module on the Flipper One's GPIO port
 *
 * The port has the USB 2.0 pins of the board hub's port 1 ("1.1"), 5 V and
 * 3.3 V, and pins of both chips. A module is what its builder puts on them:
 *
 * - Flipper's LoRa module (run --lora): an RP2350 of its own on that USB, a
 *   Semtech SX1262 on its SPI1;
 * - a module of one's own (run --module), as a JSON file describes it. It has
 *   up to four USB devices behind a hub, a USB2514B, or a single one with no
 *   hub: models of a HackRF Pro ("hackrf"), a Proxmark 5 ("proxmark"), a
 *   u-blox receiver ("gnss"), an RP2350 that runs its builder's firmware
 *   ("mcu"), or any USB device of QEMU's by its name (a real one plugged into
 *   the PC, "usb-host"). The RP2350 can switch the others' supplies and hold
 *   them in reset with its GPIOs, and has what the module's board gives it:
 *   levels at its pins, voltages at its ADC, chips on its I2C.
 *
 *     { "hub": true,
 *       "ports": [ { "device": "hackrf", "power": 6, "reset": 10,
 *                    "draw": 260 },
 *                  { "device": "proxmark", "power": 7 },
 *                  { "device": "mcu" },
 *                  "gnss" ],
 *       "mcu": { "flash": FILE, "otp": FILE, "package": "a",
 *                "pins": { "22": 1 }, "adc": { "0": 2500 },
 *                "i2c": [ { "device": "ina3221", "bus": 0, "address": 64,
 *                           "channels": [ { "port": 0, "shunt": 20000 } ] }
 *                       ] },
 *       "draw": 80 }
 *
 * docs/MODULES.md has each key; the launcher (run --module) makes "flash" and
 * "otp" from the "firmware" (a .uf2) its file names. A key of a port that is
 * none of the module's own is a property of its device ("scene", "lossy" ...).
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qobject.h"
#include "qobject/qstring.h"
#include "qom/qom-qobject.h"
#include "chardev/char.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/i2c/i2c.h"
#include "hw/ssi/ssi.h"
#include "hw/usb/usb.h"
#include "flipper_one.h"
#include "gpio_module.h"

#define START_MS        500             /* a device's own start, unless told */

/* ----------------------------------------------------- its RP2350 */

/* an RP2350 of the module's (its CPU cluster 3), its firmware in its flash,
 * its USB on @port, powered by the port's 5 V, which is its VBUS */
static void module_mcu(FoModule *m, const char *name, const char *flash,
                       const char *otp, const char *port)
{
    DeviceState *mcu;

    object_initialize_child(m->owner, name, &m->mcu, TYPE_RP2350);
    mcu = DEVICE(&m->mcu);
    qdev_prop_set_string(mcu, "bootrom", m->bootrom);
    qdev_prop_set_string(mcu, "flash", flash);
    if (otp) {
        qdev_prop_set_string(mcu, "otp", otp);
    }
    qdev_prop_set_uint32(mcu, "cluster-id", 3);
    qdev_connect_clock_in(mcu, "sysclk", m->sysclk);
    sysbus_realize(SYS_BUS_DEVICE(mcu), &error_fatal);
    m->has_mcu = true;
    if (!port) {
        return;                                 /* (its USB not used) */
    }
    m->mcu_usb = qdev_new(TYPE_FO_USB_DEV);
    qdev_prop_set_string(m->mcu_usb, "port", port);
    qdev_realize_and_unref(m->mcu_usb, BUS(m->usb), &error_fatal);
    m->mcu.usb.pullup_fn = fo_usb_dev_pullup;
    m->mcu.usb.pullup_opaque = m->mcu_usb;
    fo_usb_dev_connect(m->mcu_usb, &rp2350_usb_ops, &m->mcu);
    rp2350_usb_vbus(&m->mcu, true);
}

/* ------------------------------------------------- the LoRa module */

/* its SX1262's NSS (GP3) and NRESET (GP15), the radio's inputs, BUSY (GP2)
 * and DIO1 (GP20), the RP2350's */
static void lora_nss(void *opaque, int pin, bool level, int64_t when_ns)
{
    FoModule *m = opaque;

    qemu_set_irq(qdev_get_gpio_in_named(m->radio, SSI_GPIO_CS, 0), level);
}

static void lora_nreset(void *opaque, int pin, bool level, int64_t when_ns)
{
    FoModule *m = opaque;

    qemu_set_irq(qdev_get_gpio_in_named(m->radio, "nreset", 0), level);
}

static void lora_busy(void *opaque, int n, int level)
{
    FoModule *m = opaque;

    rp2350_pin_drive(&m->mcu, 2, level);
}

static void lora_dio1(void *opaque, int n, int level)
{
    FoModule *m = opaque;

    rp2350_pin_drive(&m->mcu, 20, level);
}

void fo_module_lora(FoModule *m, const char *flash, const char *otp,
                    const char *air)
{
    module_mcu(m, "lora-mcu", flash, otp, "1.1");
    /* no battery on the module (Meshtastic's Pico 2 build reads a battery's
     * divider on AIN0, GP26): 0 V there */
    m->mcu.adc_mv[0] = 0;
    /* its radio, an SX1262 on SPI1, wired as Meshtastic's Pico 2 build wants
     * it (Waveshare's SX1262 board): NSS GP3, BUSY GP2, DIO1 GP20, NRESET
     * GP15 (the radio's own pull-up; NSS the board's); the air a chardev
     * (-machine lora-air=ID) */
    m->radio = qdev_new(TYPE_SX1262);
    if (air) {
        Chardev *chr = qemu_chr_find(air);

        if (!chr) {
            error_report("flipper-one: lora-air: no chardev '%s'", air);
            exit(1);
        }
        qdev_prop_set_chr(m->radio, "air", chr);
    }
    ssi_realize_and_unref(m->radio, rp2350_spi_bus(&m->mcu, 1), &error_fatal);
    m->mcu.ext_pullup |= 1ull << 3 | 1ull << 15;
    rp2350_pin_listen(&m->mcu, 3, lora_nss, m);
    rp2350_pin_listen(&m->mcu, 15, lora_nreset, m);
    qdev_connect_gpio_out_named(m->radio, "busy", 0,
                                qemu_allocate_irq(lora_busy, m, 0));
    qdev_connect_gpio_out_named(m->radio, "dio1", 0,
                                qemu_allocate_irq(lora_dio1, m, 0));
}

/* ------------------------------------------------- one's own module */

/* a port's supply and its device's reset, as the RP2350's pins have them: a
 * device that starts comes to USB once it has started */
static void port_update(FoModulePort *p)
{
    RP2350State *s = &p->m->mcu;
    bool on = (p->power < 0 || extract64(s->pin_level, p->power, 1)) &&
              (p->reset < 0 || extract64(s->pin_level, p->reset, 1));

    if (on == p->on) {
        return;
    }
    p->on = on;
    if (on) {
        timer_mod(p->start, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
                  p->start_ms);
    } else {
        timer_del(p->start);
        sl6341_vbus(p->m->hub, p->n, false);
        device_cold_reset(DEVICE(p->dev));
    }
}

static void port_pin(void *opaque, int pin, bool level, int64_t when_ns)
{
    port_update(opaque);
}

static void port_start(void *opaque)
{
    FoModulePort *p = opaque;

    sl6341_vbus(p->m->hub, p->n, true);
}

/* what the module's supply gives (port 0), or a port's */
static void module_supply(void *opaque, int port, int *mv, int *ma)
{
    FoModule *m = opaque;

    *mv = 5000;
    *ma = 0;
    if (!port) {
        *ma = m->draw_ma;
        for (int i = 0; i < FO_MODULE_PORTS; i++) {
            *ma += m->port[i].on ? m->port[i].draw_ma : 0;
        }
    } else {
        const FoModulePort *p = &m->port[port - 1];

        *mv = p->on ? 5000 : 0;
        *ma = p->on ? p->draw_ma : 0;
    }
}

static const struct {
    const char *name, *type;
} device_names[] = {
    { "hackrf", "usb-hackrf" }, { "proxmark", "usb-proxmark" },
    { "gnss", "usb-ublox" },
};

/* a device of QEMU's by its name, of @kind, that can be made */
static bool is_device(const char *type, const char *kind)
{
    ObjectClass *oc = module_object_class_by_name(type);

    return object_class_dynamic_cast(oc, kind) &&
           !object_class_is_abstract(oc);
}

/* the properties of @dev that are left in @d, taken from it */
static bool take_properties(Object *dev, QDict *d, Error **errp)
{
    const QDictEntry *e;

    while ((e = qdict_first(d))) {
        g_autofree char *key = g_strdup(qdict_entry_key(e));

        if (!object_property_set_qobject(dev, key, qdict_entry_value(e),
                                         errp)) {
            return false;
        }
        qdict_del(d, key);
    }
    return true;
}

/* an integer of @d's, taken from it: @other if it has none; false: it is not
 * one from @lo to @hi */
static bool take_int(QDict *d, const char *key, int other, int lo, int hi,
                     int *v, Error **errp)
{
    QNum *q;
    int64_t i;

    *v = other;
    if (!qdict_haskey(d, key)) {
        return true;
    }
    q = qobject_to(QNum, qdict_get(d, key));
    if (!q || !qnum_get_try_int(q, &i) || i < lo || i > hi) {
        error_setg(errp, "\"%s\": a whole number from %d to %d", key, lo, hi);
        return false;
    }
    *v = i;
    qdict_del(d, key);
    return true;
}

static bool module_port(FoModule *m, int n, QDict *d, Error **errp)
{
    FoModulePort *p = &m->port[n - 1];
    g_autofree char *path = m->hub ? g_strdup_printf("1.1.%d", n) :
                            g_strdup("1.1");
    g_autofree char *type = g_strdup(qdict_get_try_str(d, "device"));
    DeviceState *dev;

    if (!type) {
        error_setg(errp, "no \"device\"");
        return false;
    }
    qdict_del(d, "device");
    if (!take_int(d, "power", -1, 0, RP2_PINS - 1, &p->power, errp) ||
        !take_int(d, "reset", -1, 0, RP2_PINS - 1, &p->reset, errp) ||
        !take_int(d, "draw", 0, 0, 5000, &p->draw_ma, errp) ||
        !take_int(d, "start", START_MS, 0, 60000, &p->start_ms, errp)) {
        return false;
    }
    if (!m->hub && (p->power >= 0 || p->reset >= 0)) {
        error_setg(errp, "\"power\" and \"reset\" need a hub");
        return false;
    }
    if (!strcmp(type, "mcu")) {
        if (p->power >= 0 || p->reset >= 0 || qdict_size(d)) {
            error_setg(errp, "the RP2350's own port has only a \"draw\"");
            return false;
        }
        p->on = true;
        return true;                            /* (module_mcu()'s) */
    }
    for (int i = 0; i < ARRAY_SIZE(device_names); i++) {
        if (!strcmp(type, device_names[i].name)) {
            g_free(type);
            type = g_strdup(device_names[i].type);
        }
    }
    if (!is_device(type, TYPE_USB_DEVICE)) {
        error_setg(errp, "\"%s\": hackrf, proxmark, gnss, mcu, or a USB "
                   "device of QEMU's", type);
        return false;
    }
    dev = qdev_new(type);
    qdev_prop_set_string(dev, "port", path);
    if (!take_properties(OBJECT(dev), d, errp)) {
        return false;
    }
    p->dev = USB_DEVICE(dev);
    p->on = p->power < 0 && p->reset < 0;
    if (!p->on) {
        sl6341_vbus(m->hub, n, false);
    }
    return qdev_realize_and_unref(dev, BUS(m->usb), errp);
}

/* the pins' numbers and what is at each: "pins" (0, 1), "adc" (mV) */
static bool pin_map(FoModule *m, QDict *mcu, const char *key, int pins,
                    int most, Error **errp)
{
    QDict *d = qobject_to(QDict, qdict_get(mcu, key));

    if (!qdict_haskey(mcu, key)) {
        return true;
    }
    if (!d) {
        error_setg(errp, "\"%s\": { \"PIN\": VALUE, ... }", key);
        return false;
    }
    for (const QDictEntry *e = qdict_first(d); e; e = qdict_next(d, e)) {
        QNum *q = qobject_to(QNum, qdict_entry_value(e));
        unsigned pin;
        int64_t v;

        if (qemu_strtoui(qdict_entry_key(e), NULL, 10, &pin) ||
            pin >= pins || !q || !qnum_get_try_int(q, &v) || v < 0 ||
            v > most) {
            error_setg(errp, "\"%s\": \"%s\": a number under %d, its value "
                       "up to %d", key, qdict_entry_key(e), pins, most);
            return false;
        }
        if (most == 1) {
            rp2350_pin_strap(&m->mcu, pin, v);
        } else {
            m->mcu.adc_mv[pin] = v;
        }
    }
    return true;
}

static bool module_i2c(FoModule *m, QDict *d, Error **errp)
{
    g_autofree char *type = g_strdup(qdict_get_try_str(d, "device"));
    int bus, addr;
    I2CSlave *chip;
    int port[3] = { 0, 0, 0 };
    uint32_t shunt[3] = { 100000, 100000, 100000 };
    bool monitor = type && !strcmp(type, "ina3221");

    if (!type || !is_device(type, TYPE_I2C_SLAVE)) {
        error_setg(errp, "\"%s\": not an I2C chip of QEMU's", type ?: "");
        return false;
    }
    qdict_del(d, "device");
    if (!take_int(d, "bus", 0, 0, 1, &bus, errp) ||
        !take_int(d, "address", -1, 8, 0x77, &addr, errp)) {
        return false;
    }
    if (addr < 0) {
        error_setg(errp, "no \"address\"");
        return false;
    }
    if (monitor && qdict_haskey(d, "channels")) {
        QList *l = qobject_to(QList, qdict_get(d, "channels"));
        int i = 0;

        for (const QListEntry *e = l ? qlist_first(l) : NULL; e && i < 3;
             e = qlist_next(e), i++) {
            QDict *c = qobject_to(QDict, qlist_entry_obj(e));
            int uohm;

            if (!c || !take_int(c, "port", 0, 0, FO_MODULE_PORTS, &port[i],
                                errp) ||
                !take_int(c, "shunt", 100000, 1, 10000000, &uohm, errp)) {
                error_prepend(errp, "\"channels\": ");
                return false;
            }
            shunt[i] = uohm;
        }
        qdict_del(d, "channels");
    }
    chip = i2c_slave_new(type, addr);
    if (!take_properties(OBJECT(chip), d, errp)) {
        return false;
    }
    if (monitor) {
        ina3221_attach(chip, module_supply, m, port, shunt);
    }
    return i2c_slave_realize_and_unref(chip, rp2350_i2c_bus(&m->mcu, bus),
                                       errp);
}

static bool module_mcu_from(FoModule *m, QDict *mcu, const char *port,
                            Error **errp)
{
    const char *flash = qdict_get_try_str(mcu, "flash");
    const char *package = qdict_get_try_str(mcu, "package");
    QList *chips = qobject_to(QList, qdict_get(mcu, "i2c"));
    bool b = !g_strcmp0(package, "b");

    if (!flash) {
        error_setg(errp, "no \"flash\" (its image; run --module makes one "
                   "from its \"firmware\")");
        return false;
    }
    if (package && !b && strcmp(package, "a")) {
        error_setg(errp, "\"package\": a (30 GPIOs) or b (48)");
        return false;
    }
    module_mcu(m, "module-mcu", flash, qdict_get_try_str(mcu, "otp"), port);
    if (!b) {
        /* the RP2350A: four inputs, GP26 to GP29, its sensor the fifth */
        m->mcu.adc_mv[4] = m->mcu.adc_mv[8];
    }
    if (!pin_map(m, mcu, "pins", b ? 48 : 30, 1, errp) ||
        !pin_map(m, mcu, "adc", b ? 9 : 5, 3300, errp)) {
        return false;
    }
    for (const QListEntry *e = chips ? qlist_first(chips) : NULL; e;
         e = qlist_next(e)) {
        QDict *d = qobject_to(QDict, qlist_entry_obj(e));

        if (!d || !module_i2c(m, d, errp)) {
            error_prepend(errp, "\"i2c\": ");
            return false;
        }
    }
    return true;
}

static bool module_from(FoModule *m, QDict *d, Error **errp)
{
    QList *ports = qobject_to(QList, qdict_get(d, "ports"));
    QDict *mcu = qobject_to(QDict, qdict_get(d, "mcu"));
    bool hub = ports && qlist_size(ports) > 1;
    int n = 0, mcu_port = 0;

    if (!ports || qlist_empty(ports) ||
        qlist_size(ports) > FO_MODULE_PORTS) {
        error_setg(errp, "\"ports\": one to four devices");
        return false;
    }
    hub = qdict_get_try_bool(d, "hub", hub);
    if (!hub && qlist_size(ports) > 1) {
        error_setg(errp, "\"ports\": one, with no \"hub\"");
        return false;
    }
    if (!take_int(d, "draw", 0, 0, 5000, &m->draw_ma, errp)) {
        return false;
    }
    if (hub) {
        DeviceState *dev = qdev_new(TYPE_USB2514B);

        qdev_prop_set_string(dev, "port", "1.1");
        m->hub = USB_DEVICE(dev);
        if (!qdev_realize_and_unref(dev, BUS(m->usb), errp)) {
            return false;
        }
    }
    for (const QListEntry *e = qlist_first(ports); e; e = qlist_next(e)) {
        QObject *o = qlist_entry_obj(e);
        QDict *p = qobject_to(QDict, o);
        QString *name = qobject_to(QString, o);

        n++;
        if (qobject_type(o) == QTYPE_QNULL) {
            continue;                           /* (nothing on it) */
        }
        if (name) {                             /* (a device's name alone) */
            p = qdict_new();
            qdict_put_str(p, "device", qstring_get_str(name));
        }
        if (p && !g_strcmp0(qdict_get_try_str(p, "device"), "mcu")) {
            if (mcu_port) {
                error_setg(errp, "\"ports\": one RP2350");
                return false;
            }
            mcu_port = n;
        }
        if (!p || !module_port(m, n, p, errp)) {
            error_prepend(errp, "port %d: ", n);
            return false;
        }
    }
    if (mcu_port && !mcu) {
        error_setg(errp, "no \"mcu\" for the RP2350 on port %d", mcu_port);
        return false;
    }
    if (mcu) {
        g_autofree char *path = !mcu_port ? NULL : m->hub ?
                                g_strdup_printf("1.1.%d", mcu_port) :
                                g_strdup("1.1");

        if (!module_mcu_from(m, mcu, path, errp)) {
            error_prepend(errp, "\"mcu\": ");
            return false;
        }
    }
    for (int i = 0; i < FO_MODULE_PORTS; i++) {
        FoModulePort *p = &m->port[i];

        p->start = timer_new_ms(QEMU_CLOCK_VIRTUAL, port_start, p);
        if (p->power < 0 && p->reset < 0) {
            continue;
        }
        if (!m->has_mcu) {
            error_setg(errp, "\"power\", \"reset\": GPIOs of the \"mcu\", "
                       "which there is not");
            return false;
        }
        if (p->reset >= 0) {                    /* (the board's pull-up) */
            m->mcu.ext_pullup |= 1ull << p->reset;
            rp2350_pin_listen(&m->mcu, p->reset, port_pin, p);
        }
        if (p->power >= 0) {
            rp2350_pin_listen(&m->mcu, p->power, port_pin, p);
        }
    }
    return true;
}

void fo_module_custom(FoModule *m, const char *path)
{
    g_autofree char *text = NULL;
    GError *gerr = NULL;
    Error *err = NULL;
    QObject *o;

    for (int i = 0; i < FO_MODULE_PORTS; i++) {
        m->port[i] = (FoModulePort){ .m = m, .n = i + 1, .power = -1,
                                     .reset = -1 };
    }
    if (!g_file_get_contents(path, &text, NULL, &gerr)) {
        error_report("flipper-one: module: %s", gerr->message);
        exit(1);
    }
    o = qobject_from_json(text, &err);
    if (o && qobject_type(o) != QTYPE_QDICT) {
        error_setg(&err, "not a JSON object");
    }
    if (err || !module_from(m, qobject_to(QDict, o), &err)) {
        error_reportf_err(err, "flipper-one: module: %s: ", path);
        exit(1);
    }
    qobject_unref(o);
}
