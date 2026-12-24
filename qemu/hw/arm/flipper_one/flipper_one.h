/*
 * Flipper One: the board's parts around its chips
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef HW_ARM_FLIPPER_ONE_FLIPPER_ONE_H
#define HW_ARM_FLIPPER_ONE_FLIPPER_ONE_H

#include "chardev/char-fe.h"
#include "hw/core/qdev.h"
#include "hw/i2c/bitbang_i2c.h"
#include "qemu/timer.h"
#include "qom/object.h"

/* ------------------------------------------------------- a line link */

typedef struct FlipperLink {
    CharFrontend *chr;
    const char *name;            /* for the log: "panel" */
    GString *in, *out;           /* a partial line in; bytes not yet sent */
    guint watch;
    bool open;                   /* a program is connected */
    void (*on_line)(void *opaque, char *line);
    void (*on_open)(void *opaque, bool open);
    void *opaque;
    /* optional: false = the device can take no line now; reading stops until
     * it calls flipper_link_resume() */
    bool (*ready)(void *opaque);
    bool held, busy;
} FlipperLink;
void flipper_link_resume(FlipperLink *l);
/*
 * The UART between the chips (uart_link.c): two chardevs, @cpu for the
 * RK3576's UART4 and @mcu for the RP2350's UART0, each one's sends the
 * other's receives; @tap_chr, if any, sees UART4's and types to it
 */
void fo_uart_link_new(Chardev **cpu, Chardev **mcu, CharFrontend *tap,
                      Chardev *tap_chr);

void flipper_link_init(FlipperLink *l, CharFrontend *chr, const char *name,
                       void (*on_line)(void *opaque, char *line),
                       void (*on_open)(void *opaque, bool open), void *opaque);
void flipper_link_send(FlipperLink *l, const char *fmt, ...) G_GNUC_PRINTF(2, 3);

/* ------------------------------------------------------ the front panel */

#define FO_LCD_W        256
#define FO_LCD_H        144
#define FO_LEDS         17

/*
 * The buttons, in the order of the control bus's PCAL6416 inputs (the
 * firmware's InputKey bits): the soft keys under the screen are Key1 (Esc),
 * Key2 (View), Power, Key4 (Edit) and Key5 (Run).
 */
enum {
    FO_KEY_VIEW, FO_KEY_ESC, FO_KEY_POWER, FO_KEY_EDIT, FO_KEY_RUN,
    FO_KEY_SWITCH, FO_KEY_BACK, FO_KEY_DOWN, FO_KEY_RIGHT, FO_KEY_OK,
    FO_KEY_LEFT, FO_KEY_UP, FO_KEY_PTT,
    FO_KEY_NUM
};

#define TYPE_FLIPPER_ONE_PANEL "flipper-one-panel"
OBJECT_DECLARE_SIMPLE_TYPE(FlipperOnePanelState, FLIPPER_ONE_PANEL)

struct FlipperOnePanelState {
    DeviceState parent_obj;

    CharFrontend link_chr;
    FlipperLink lk;
    QEMUTimer *tick;

    /* what the panel shows: 0 black ... 255 white, as the LCD has it */
    uint8_t fb[FO_LCD_H][FO_LCD_W];
    bool lcd_on;                        /* the controller's display is on */
    uint8_t backlight;                  /* 0 ... 255 */
    uint32_t leds[FO_LEDS];             /* 0xRRGGBB, in the WS2812s' order */
    bool haptic;                        /* the vibration motor runs */
    bool haptic_blip;                   /* ... it ran since the last tick */
    /* ... and what the program was last told of it */
    uint8_t sent[FO_LCD_H][FO_LCD_W];
    bool sent_lcd_on;
    int sent_backlight;
    uint32_t sent_leds[FO_LEDS];
    bool sent_haptic;
    int sent_running;                   /* -1: nothing yet */

    /* what the program holds down, and where it touches the touchpad */
    uint16_t keys;
    bool touching;
    uint16_t touch_x, touch_y;          /* 0 ... 1000 across the pad */
    uint8_t touch_p;
    int usb;                            /* in the USB-C port: 0 nothing, 1 a
                                           charger, 2 a computer, 3 a USB PD
                                           charger; it stays when the
                                           program goes */
    char *pd_ask;                       /* an offer for the PD charger, not
                                           yet taken (NULL: none) */
    char *pd_offer, *pd_contract;       /* ... what it said of them last */
    int headset;                        /* in the jack: FO_HEADSET_... */
    bool hdmi;                          /* a monitor in the HDMI port; it
                                           stays when the program goes */
    int ambient_dc;                     /* around the device: 0.1 °C */
    bool powered;                       /* the board has its supply */
    int rk3576;                         /* the RK3576 runs: 1, 0, or -1 (no
                                           kernel for it: not told) */

    /* the board's input parts are told of a change */
    void (*input)(void *opaque);
    void *input_opaque;
};

/* a headset in the jack, and the button on its cable held */
enum {
    FO_HEADSET_NONE, FO_HEADSET_IN, FO_HEADSET_PLAY, FO_HEADSET_VOLUP,
    FO_HEADSET_VOLDOWN, FO_HEADSET_ASSIST, FO_HEADSET_NUM
};

/* the parts that draw and light: what changed is sent on the next tick */
void fo_panel_backlight(FlipperOnePanelState *s, uint8_t level);
void fo_panel_led(FlipperOnePanelState *s, int index, uint32_t rgb);
void fo_panel_lcd_on(FlipperOnePanelState *s, bool on);
void fo_panel_haptic(FlipperOnePanelState *s, bool on);
/* the board's supply came or went: told at once */
void fo_panel_power(FlipperOnePanelState *s, bool on);
void fo_panel_rk3576(FlipperOnePanelState *s, bool on);
/* what the PD charger did ("offer ...", "contract ...", "event ...",
 * "error ..."): told at once, as `pd ...` */
void fo_panel_pd(FlipperOnePanelState *s, const char *what);

/* ------------------------------------------- the display controller */

struct RP2350State;

typedef struct FoJd9853 {
    struct RP2350State *soc;
    FlipperOnePanelState *panel;
    bool in_reset, selected;
    int phase, bits, naddr;
    uint8_t cur, instr, cmd;
    uint8_t params[64];
    int nparams;
    uint32_t pos;                       /* RAMWR's place in the 258 x 144 */
    bool te_on, sleep, disp_on, te_level;
    QEMUTimer *te;
} FoJd9853;

void fo_jd9853_init(FoJd9853 *d, struct RP2350State *soc,
                    FlipperOnePanelState *panel);
/* its supply went: reset, nothing shown, until its RESET pin lets go */
void fo_jd9853_unpowered(FoJd9853 *d);

/* ------------------------------------------------- the host link */

#define TYPE_FLIPPER_ONE_HOST "flipper-one-host"
OBJECT_DECLARE_SIMPLE_TYPE(FoHost, FLIPPER_ONE_HOST)

struct HostOp;

/*
 * host_spi.c: the RK3576's display link, a frame at a time as Flipper OS
 * sends it: "active" low on GPIO25, SPI mode 3 at 33 MHz on GPIO26 (SCK) and
 * GPIO28 (MOSI), "active" up
 */
typedef struct FoHostSpi {
    struct RP2350State *soc;
    QEMUTimer *timer;
    GQueue *frames;                     /* GByteArray: frames to send */
    GByteArray *cur;                    /* the one going out */
    size_t bit;                         /* ... its next bit */
    int phase;
    int64_t t;                          /* the next change's time (ns) */
    bool driving;                       /* the lines are taken */
    bool closing;                       /* ... until this frame is out */
    void (*sent)(void *opaque);         /* a frame went out */
    void *opaque;
} FoHostSpi;

void fo_host_spi_init(FoHostSpi *f, struct RP2350State *soc,
                      void (*sent)(void *opaque), void *opaque);
void fo_host_spi_send(FoHostSpi *f, GByteArray *frame);
/* frames not started yet */
int fo_host_spi_waiting(FoHostSpi *f);
/* the program went: no more frames, the lines let go after this one */
void fo_host_spi_close(FoHostSpi *f);

struct FoHost {
    DeviceState parent_obj;

    CharFrontend link_chr;
    FlipperLink lk;
    QEMUTimer *timer;
    struct RP2350State *soc;            /* the machine's: the MCU, */
    int i2c;                            /* ... its controller (1) */
    uint8_t addr;                       /* ... at this address (0x69) */
    GQueue *ops;                        /* transfers to do */
    struct HostOp *op;                  /* the one being done */
    int state, pos;
    int64_t started;
    bool int_level;                     /* CPU_INT, as last told */
    FoHostSpi spi;                      /* the display link */
};

/* host_link.c: CPU_INT's level (0: asserted) */
void fo_host_int(FoHost *h, bool level);

/* ------------------------------------------------------- the LEDs */

#define FO_LED_CHAINS   3

typedef struct FoLedChain {
    bool powered;
    int64_t rise_ns, fall_ns;
    int bits;                           /* since the chain started again */
    uint32_t shift;
} FoLedChain;

typedef struct FoLeds {
    FlipperOnePanelState *panel;
    bool c2;                            /* the F0B1C2 board's chains */
    FoLedChain chain[FO_LED_CHAINS];
} FoLeds;

/* ws2812.c: the chains on GPIO29-31 (@c2: the F0B1C2 board's); a chain's
 * supply, on or off */
void fo_leds_init(FoLeds *l, struct RP2350State *soc,
                  FlipperOnePanelState *panel, bool c2);
void fo_leds_power(FoLeds *l, int chain, bool on);

/* ------------------------------------------------- the control bus */

/* pcal6416.c: the levels outside drives its pins to (1: high); its RESET is
 * GPIO input 0 (low: held in reset), its INT GPIO output 0 */
struct I2CSlave;
void pcal6416_set_pins(struct I2CSlave *dev, uint16_t levels);
/* ... the pins' directions (@config, 1: an input) and the outputs' levels
 * its next reset (the machine's start) leaves, as an MCU restart finds
 * them from before; the resets after that, as the chip's */
void pcal6416_preset(struct I2CSlave *dev, uint16_t config, uint16_t output);

/* usb_host.c: the computer at the other end of the USB-C cable: the device
 * controller its data lines reach (@ops NULL: none); and, for a device's
 * pull-up callback (@opaque: the host), its pull-up has changed */
#define TYPE_FO_USB_HOST "flipper-one-usb-host"
struct FoUsbDevOps;
void fo_usb_host_connect(DeviceState *dev, const struct FoUsbDevOps *ops,
                         void *opaque);
void fo_usb_host_pullup(void *opaque, bool on);

/* fo_usb_dev.c: a USB device on the board's own USB whose controller is an
 * emulated chip's (a GPIO module's RP2350): that controller; and, for the
 * chip's pull-up callback (@opaque: the device), its pull-up has changed */
#define TYPE_FO_USB_DEV "flipper-one-module-usb"

/* sx1262.c: a Semtech SX1262 on SPI (the LoRa module's radio): its NSS the
 * SSI CS line; GPIO outputs "busy" and "dio1", input "nreset"; its "air" a
 * chardev (scripts/lora_air.py at the other end) */
#define TYPE_SX1262 "sx1262"
void fo_usb_dev_connect(DeviceState *dev, const struct FoUsbDevOps *ops,
                        void *opaque);
void fo_usb_dev_pullup(void *opaque, bool on);

/* nau8822.c: the audio codec (I2C6): its frame clock, as the I2S link's
 * master, goes to @lrck (@opaque: the SAI); the frames the SAI sends come
 * to nau8822_dac (@opaque: the codec), S16 stereo, @hz a second, and those
 * it receives from nau8822_adc */
#define TYPE_NAU8822 "nau8822"
void nau8822_link(DeviceState *dev, void (*lrck)(void *opaque, int hz),
                  void *opaque);
void nau8822_dac(void *opaque, const int16_t *lr, int frames, int hz);
void nau8822_adc(void *opaque, int16_t *lr, int frames);
/* a headset's microphone on its RMICP, or none */
void nau8822_headset_mic(DeviceState *dev, bool present);
/* ... and its microphone bias, in mV (0: off): now, and at each change */
void nau8822_micbias(DeviceState *dev, void (*bias)(void *opaque, int mv),
                     void *opaque);

/* iqs7211e.c: the finger on the touchpad (0 ... 1000 across and down) and
 * its pressure (0 ... 255), or none */
void iqs7211e_touch(struct I2CSlave *dev, bool touching, int x, int y, int p);

/* mt7921.c: the MT7921's Bluetooth, a USB device on its bus while @on (its
 * PMU_EN): each power-up a cold chip */
#define TYPE_MT7921 "mt7921"
/* the board's USB hub, a CoreChips SL6341: one of its two hubs (sl6341.c);
 * a port's (1 ... 4) connector's VBUS, on unless told (a device there
 * connects with it); whether a device is plugged in there, VBUS or not; and
 * what is plugged in or pulled out, as it happens */
#define TYPE_SL6341 "sl6341"
/* ... and a GPIO module's hub, a Microchip USB2514B, the same way */
#define TYPE_USB2514B "usb2514b"
struct USBDevice;
void sl6341_vbus(struct USBDevice *dev, int port, bool on);
bool sl6341_plugged(struct USBDevice *dev, int port);
void sl6341_on_plug(struct USBDevice *dev,
                    void (*fn)(void *opaque, struct USBDevice *hub, int port,
                               bool in), void *opaque);
void mt7921_power(struct USBDevice *dev, bool on);

/* the 5G modem in the M.2 slot (rm520n.c): on the hub's port 4 while the
 * slot's power and reset lines are released; its GNSS off while
 * W_DISABLE2# is low */
#define TYPE_RM520N "rm520n"
void rm520n_power(struct USBDevice *dev, bool on);
void rm520n_gnss_line(struct USBDevice *dev, bool high);
/* ... W_DISABLE1# active (low): airplane mode, as its "airplanecontrol" */
void rm520n_w_disable1(struct USBDevice *dev, bool active);

/* ------------------------------------------- the battery, as it is */

/*
 * The battery as the power chips see it (battery.c): a two-cell lithium-ion
 * pack (the firmware's charge limit is 8.65 V). Its numbers are assumed: 3000
 * mAh, 25 °C, its charge at the start the machine's "battery" property (80 %
 * unless told). Its charge follows its current over the virtual clock's
 * time: out of it, what the board draws; into it, what the charger gives it
 * (bq2579x.c works that out, its "flow").
 */
typedef struct FoBattery {
    double mah;                         /* the charge in it */
    int design_mah;
    int temp_dk;                        /* 0.1 K */
    int load_ma;                        /* what the board draws (VSYS) */
    int ibat_ma;                        /* its current: + into it */
    int64_t at_ns;                      /* the charge's time */
    QEMUTimer *tick;
    /* its current, from the charger, as things are now */
    int (*flow)(void *opaque, struct FoBattery *b);
    void *flow_opaque;
} FoBattery;

/* the clock starts for it */
void fo_battery_start(FoBattery *b);
/* its charge up to now, then its current again: before anything that
 * depends on them is read, and after anything they depend on changed */
void fo_battery_update(FoBattery *b);
int fo_battery_percent(const FoBattery *b);
void fo_battery_set_percent(FoBattery *b, int percent);
/* its voltage at rest; at its terminals, at its current (mV) */
int fo_battery_ocv_mv(const FoBattery *b);
int fo_battery_mv(const FoBattery *b);

/* bq28z620.c, bq2579x.c, ina219.c: the gauge, the charger and the system
 * rail's monitor measure @bat */
void bq28z620_attach(struct I2CSlave *dev, FoBattery *bat);
void bq2579x_attach(struct I2CSlave *dev, FoBattery *bat);
void ina219_attach(struct I2CSlave *dev, FoBattery *bat);

/* ina4230.c: a power monitor's four channels: the board's rails @rail[n]
 * (@fn gives a rail's voltage and current), with their shunts */
typedef void FoRailFn(void *opaque, int rail, int32_t *mv, int32_t *ua);
void ina4230_attach(struct I2CSlave *dev, FoRailFn *fn, void *opaque,
                    const int rail[4], const uint32_t shunt_uohm[4]);

/* bq2579x.c: a source on VBUS (@mv, giving up to @ma, through a cable of
 * @mohm; @dcp: a dedicated charger, else a computer's port), or none (0);
 * and the same source at another voltage or current (a USB PD contract),
 * as the chip sees it change without anything plugged in or out */
void bq2579x_input(struct I2CSlave *dev, int mv, int ma, int mohm, bool dcp);
void bq2579x_vbus(struct I2CSlave *dev, int mv, int ma);
/* bq2579x.c: the ship FET's control (SDRV_CTRL) acting on the board's
 * supply: @fn gets what it does, FO_SUPPLY_... */
enum { FO_SUPPLY_SHUTDOWN = 1, FO_SUPPLY_SHIP = 2, FO_SUPPLY_RESET = 3 };
void bq2579x_on_supply(struct I2CSlave *dev,
                       void (*fn)(void *opaque, int what), void *opaque);
/* usb_c.c: a source on the USB-C port's CC, offering @rp_ma (its Rp), or
 * none (0); VBUS at the port (mV); a sink (a device) plugged into USB-C2 or
 * not, and its mux's VDD5 (its "int" GPIO output INT_N, "id" its ID: low
 * while attached as a DFP) */
void fusb302_attach(struct I2CSlave *dev, int rp_ma);
void fusb302_vbus(struct I2CSlave *dev, int mv);
void hd3ss3220_sink(struct I2CSlave *dev, bool sink);
void hd3ss3220_power(struct I2CSlave *dev, bool on);

/*
 * USB Power Delivery on CC1, between the port's FUSB302 (usb_c.c) and a
 * charger at the cable's other end (usb_pd.c). A message is its header and
 * data objects as they go on CC (little endian), the CRC the PHYs' own; a
 * packet ends where it lands, and its GoodCRC, if any, is known at once.
 */
enum { FO_PD_SOP, FO_PD_SOP1, FO_PD_SOP2 };
typedef struct FoPdCharger FoPdCharger;
/* usb_c.c: the charger's message lands in the chip (true: acknowledged);
 * its Hard Reset signaling; the chip's transmitter is busy on CC; a message
 * in the chip that its CPU has not read; the charger that hears the chip */
bool fusb302_cc_message(struct I2CSlave *dev, const uint8_t *msg, int len);
void fusb302_cc_hard_reset(struct I2CSlave *dev);
bool fusb302_cc_busy(struct I2CSlave *dev);
bool fusb302_unread(struct I2CSlave *dev);
void fusb302_partner(struct I2CSlave *dev, FoPdCharger *pd);

/* usb_pd.c: a USB PD charger behind @phy (a FUSB302): plugged in or out;
 * what it offers, as text (false, and an "error" report, if it is not an
 * offer); the chip's message to it, SOP @sop (the GoodCRC's header back, or
 * -1); the chip's Hard Reset signaling. Its VBUS goes to @vbus (mV, the
 * most mA it gives), what it does to @report ("offer ...", "contract KIND
 * MV MA", "event ...", "error ..."). */
#define FO_PD_OFFER_DEFAULT "5V3A 9V3A 15V3A 20V3A PPS3.3-11V3A PPS3.3-21V3A"
FoPdCharger *fo_pd_charger_new(struct I2CSlave *phy,
                               void (*vbus)(void *opaque, int mv, int ma),
                               void (*report)(void *opaque, const char *what),
                               void *opaque);
void fo_pd_charger_plug(FoPdCharger *c, bool in);
bool fo_pd_charger_offer(FoPdCharger *c, const char *text);
int fo_pd_charger_rx(FoPdCharger *c, int sop, const uint8_t *msg, int len);
void fo_pd_charger_hard_reset(FoPdCharger *c);

/* ---------------------------------------------- the main bus, on pins */

typedef struct FoI2cPins {
    struct RP2350State *soc;
    int sda, scl;
    I2CBus *bus;
    bitbang_i2c_interface bb;
    bool sda_low;                       /* a chip pulls SDA low */
    bool held;                          /* another master has the bus */
    bool start_pending;                 /* ... and the MCU made a START */
    int own_sda;                        /* the MCU's SDA, as last seen */
} FoI2cPins;

/* i2c_pins.c: a QEMU I2C bus behind a master that bit-bangs @sda, @scl */
I2CBus *fo_i2c_pins_init(FoI2cPins *b, struct RP2350State *soc, int sda,
                         int scl, const char *name);
/* another master on the bus takes it (false: the MCU has a transfer
 * under way; ask again), or lets it go */
bool fo_i2c_pins_claim(FoI2cPins *b, bool claim);

#endif
