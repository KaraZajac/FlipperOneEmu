/*
 * Flipper One machine
 *
 *   qemu-system-aarch64 -M flipper-one,flash=FLASH.bin -bios BOOTROM.bin
 *
 * So far its MCU, a Raspberry Pi RP2350B, with Raspberry Pi's boot ROM
 * (-bios: bootrom-combined.bin, 32 KiB) and the image of its 16 MiB QSPI
 * flash (flash=: a raw image, as scripts/uf2.py writes it from a
 * recovery .uf2: partition table and firmware).  The RK3576 comes later.
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/clock.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/i2c/i2c.h"
#include "hw/arm/machines-qom.h"
#include "chardev/char.h"
#include "system/system.h"
#include "system/runstate.h"
#include "system/reset.h"
#include "system/blockdev.h"
#include "system/block-backend.h"
#include "hw/core/qdev-properties-system.h"
#include "flipper_one.h"
#include "rp2350.h"
#include "rk3576.h"
#include "hw/arm/boot.h"
#include "system/address-spaces.h"
#include "system/cpus.h"
#include "system/tcg.h"
#include "exec/tb-flush.h"
#include "qemu/main-loop.h"
#include "qemu/log.h"
#include "target/arm/internals.h"
#include "target/arm/arm-powerctl.h"
#include "target/arm/multiprocessing.h"
#include <libfdt.h>
#include "qemu/guest-random.h"
#include "hw/usb/usb.h"
#include "hw/ssi/ssi.h"
#include <zstd.h>

#define TYPE_FLIPPER_ONE MACHINE_TYPE_NAME("flipper-one")
OBJECT_DECLARE_SIMPLE_TYPE(FlipperOneState, FLIPPER_ONE)

struct FlipperOneState {
    MachineState parent_obj;

    RP2350State mcu;
    RK3576State rk3576;         /* the CPU: Linux's */
    RkI2cTarget link;           /* its I2C0's target: the MCU's I2C1 */
    bool linux_boot;            /* a kernel to start on it (-kernel), or
                                   U-Boot: */
    bool uboot;                 /* ... U-Boot proper from its microSD card,
                                   the machine as SPL and TF-A (property) */
    bool deep_idle;             /* the kernel's tree keeps its CPUs' power-
                                   down idle states (property) */
    char *rev;                  /* the board's revision (property) */
    bool c2;                    /* ... F0B1C2 (the f2 firmware's board),
                                   not F0B0C1 */
    char *falcon;               /* ... or a FIT for SPL's Falcon mode, as
                                   the Flipper OS installer is (property) */
    uint8_t *falcon_fit;        /* ... its bytes, read once */
    bool falcon_done;           /* ... started once: as rockusb's download
                                   into the MaskROM, which a reset ends */
    gsize falcon_len;
    hwaddr entry_x0;            /* x0 for what the RK3576 starts at */
    BlockBackend *sd_blk;       /* the microSD card's image */
    BlockBackend *boot_blk;     /* ... or the UFS's boot LU: what the boot
                                   ROM boots this time (fo_spl) */
    bool rk_rail;               /* VCC5V0_SYS_S5: its supply, the MCU's */
    bool rk_on;                 /* ... it runs */
    int rk_want;                /* RK_...: to do, in rk_power_bh */
    bool rk_lost;               /* ... and its power went, meanwhile */
    QEMUBH *rk_power_bh;
    struct {
        hwaddr addr;
        size_t len;
        uint8_t *data;
    } rk_images[4];             /* the boot stub, kernel, initrd, DTB, as
                                   loaded (saved at its first start) */
    int rk_nimages;
    FoHostSpi linux_frames;     /* its frames, as they go to the MCU */
    GByteArray *frame;          /* ... one coming in over its SPI0 */
    bool frame_active;          /* ... between "active" falling and rising */
    uint64_t frames_sent, frames_dropped, frames_same;
    GByteArray *last_frame;     /* ... the last one sent, and when */
    int64_t last_frame_ms;
    struct arm_boot_info binfo; /* ... a kernel started on it directly */
    Clock *mcu_clk;
    FlipperOnePanelState *panel;
    FoJd9853 display;
    I2CSlave *buttons;          /* the control bus's PCAL6416 */
    I2CSlave *touchpad;         /* ... IQS7211E */
    I2CSlave *haptic;           /* ... DRV2605L */
    FoI2cPins main_bus;         /* the main bus: a PIO program's, GPIO22/23 */
    I2CSlave *main_expander;    /* ... its PCAL6416 */
    uint16_t main_inputs;       /* ... the levels at its inputs */
    I2CSlave *charger;          /* ... the BQ25792 (F0B1C2: a BQ25798) */
    I2CSlave *usb_pd;           /* ... the USB-C port's FUSB302 */
    FoPdCharger *pd;            /* a USB PD charger, for that port */
    int vbus_mv;                /* ... and its VBUS */
    I2CSlave *usb_mux;          /* ... USB-C2's HD3SS3220 */
    struct USBDevice *hub[2];   /* the USB hub's two halves (USB 2, SS) */
    bool dev5v;                 /* the upper ports' VCC5V0_DEVICE_S0 */
    bool usba_en;               /* ... USB-A's switch (the expander's P1_2) */
    bool nmux_low;              /* ... USB-C2's, nMUX_EN low (F0B1C2) */
    bool mux_dfp;               /* ... the mux attached to a sink (its ID) */
    bool c2_in[2];              /* ... a device in USB-C2, on each half */
    I2CSlave *pmic;             /* the RK3576's RK806, on its I2C1 */
    int usb;                    /* in the port: 0 nothing, 1 a charger, 2 a
                                   computer, 3 a USB PD charger */
    bool usb20_sel;             /* the USB mux: the RK3576's, not the MCU's */
    QEMUTimer *expander_reset[2];   /* RESET low long enough: the control
                                       bus's expander, the main one's */
    bool maskrom_strap;         /* MASKROM_EN (BOOT0, the main expander's pin
                                   15): SARADC_VIN0_BOOT pulled to ground */
    bool in_maskrom;            /* ... the RK3576 started with it, or had
                                   nothing to boot: its boot ROM waits for
                                   a USB download (rk3576_maskrom.c) */
    bool dram_up;               /* ... which has run the DDR blob */
    int headset;                /* in the jack: FO_HEADSET_... */
    DeviceState *codec;         /* ... its mic on the NAU8822's RMICP */
    int mic_bias_mv;            /* ... and that codec's bias for it */
    struct USBDevice *mt7921;   /* Wi-Fi and Bluetooth, on USB1 */
    bool modem;                 /* a 5G modem in the M.2 slot (property) */
    bool ufs_factory;           /* its UFS as its maker ships it, until it
                                   is provisioned (property) */
    uint32_t ufs_gb;            /* ... its size: 64 GB, or 128 (property) */
    struct USBDevice *rm520n;   /* ... it, on the hub's port 4 */
    char *lora;                 /* a LoRa module on the GPIO header: its
                                   RP2350's flash image (property) */
    RP2350State lora_mcu;       /* ... its RP2350 */
    DeviceState *lora_usb;      /* ... its USB, on the hub's port 1 */
    DeviceState *lora_radio;    /* ... its SX1262 */
    char *lora_air;             /* ... the air: a chardev's id (property) */
    char *lora_otp;             /* ... its RP2350's OTP (property): its IDs,
                                   kept (its MAC, Meshtastic's node, by them) */
    bool m2_vcc, m2_power, m2_unreset;  /* the slot's 3.3 V, and its
                                   FULL_CARD_POWER_OFF# and RESET#
                                   released (high) */
    bool m2_on;                 /* ... all three: the card on */
    bool hdmi;                  /* a monitor in the HDMI port */
    bool hdmi_at_start;         /* ... from the start (property) */
    int ambient_dc;             /* around the device: 0.1 °C */
    bool off;                   /* the board's supply cut (the charger's
                                   ship FET) */
    QEMUTimer *power_timer;     /* ... back, after a system power reset */
    DeviceState *usb_host;      /* the computer, for the MCU's USB */
    FoBattery battery;
    FoLeds leds;                /* the WS2812s, GPIO29-31 */
    bool led_switch[FO_LED_CHAINS]; /* ... each chain's supply switch */
    bool led_boost;             /* ... and their boost (F0B1C2: GPIO11) */
    bool wifi_pmu, wifi_3v3;    /* the MT7921's PMU_EN, and its 3.3 V
                                   (F0B1C2: switched by GPIO2_B5) */
    FoHost *host;               /* a program in the RK3576's place */
    CharFrontend log;
    CharFrontend uart4_tap;     /* (linux4.sock: UART4's line, watched) */
    Chardev *uart_link[2];      /* the UART between the chips: UART4's
                                   end, the MCU's UART0's (uart_link.c) */
    char *flash;
    char *otp;                  /* the MCU's OTP's image */
    char *log_id;
    bool bootsel;
};

#define FO_REV_DEFAULT  "f0b1c2"         /* as the MCU firmware's default */

/*
 * The board's two revisions: F0B0C1, and F0B1C2, whose control board the
 * MCU firmware's f2 target is for (its default build). What differs, as
 * the firmware's pins (targets/f1, targets/f2), Flipper OS's device trees
 * (rk3576-flipper-one-rev-f0b0c1, -f0b1c2) and Flipper's own emulator of
 * the MCU's board (flipper-one-mcu-emulator: its board file, from the
 * Control A.4 and Main A.4 schematics) have it, on F0B1C2:
 *  - the MCU's lines: CPU_INT on GPIO42 (was 35), the jack's switch on 45
 *    (42), the firmware's log UART on 44 (41); no VCI supply for the screen
 *    (the TPS62868 at 0x47 on the control bus, its enable on GPIO24);
 *  - the screen's backlight: an STI9287CA, its EN/PWM on GPIO13 (100 kΩ
 *    down): on while high, a PWM's share its brightness; GPIO6, which was
 *    its PWM, feeds its FB (analog dimming), and the firmware leaves it an
 *    input;
 *  - the Power LED, an RGB LED of its own (common anode on 3.3 V): red
 *    through an NMOS whose gate GPIO10 pulls up (27 kΩ), lit while the pin
 *    is high or let go; green on GPIO24 and blue on GPIO35, lit low; each a
 *    PWM's share. It was the first WS2812 of the second chain, which has
 *    six now (the panel's LED 4 either way);
 *  - the WS2812s' supply: a boost the MCU enables on GPIO11 (100 kΩ down),
 *    besides each chain's switch on the control expander;
 *  - the trackpad turned half round (the firmware flips its X and Y);
 *  - on the main board: a BQ25798 charger (was a BQ25792), the INA219's
 *    shunt 10 mΩ (4 mΩ), the main expander an NXP PCAL6416 (a TI TCA6416
 *    in F0B0C1's tree; the firmware's driver uses a PCAL6416's registers
 *    on both, and it is one here on both), its P0_7 an output (nMUX_EN:
 *    low, the upper USB-C port's VBUS on); the USB-C port's FUSB302 INT_N
 *    on the RK3576's GPIO0_B5 and the MCU's GPIO34 (47 kΩ up) besides the
 *    main expander's P0_3; the MT7921's 3.3 V switched by the RK3576's
 *    GPIO2_B5 (the tree's vcc3v3_wifi, always on once Linux is up).
 * Not modelled: its SIM card's detect (GPIO2_B2) and select (GPIO1_C0),
 * whose sense its tree does not give.
 */
#define FO_CPU_INT(s)   ((s)->c2 ? 42 : 35)
#define FO_HP_DETECT(s) ((s)->c2 ? 45 : 42)
#define FO_LOG_TX(s)    ((s)->c2 ? 44 : 41)
#define FO_BL_PIN(s)    ((s)->c2 ? 13 : 6)
#define C2_LED_RED      10
#define C2_LED_BOOST    11
#define C2_LED_GREEN    24
#define C2_LED_BLUE     35
#define C2_PD_INT       34
#define FO_POWER_LED    4               /* the panel's LED: Power */

/* its UFS: 64 GB (128 on the 16 GB model), in whole allocation units of
 * 4 MiB (15258, 30517) */
#define FO_UFS_AU       (4 * MiB)
#define FO_UFS_AUS(s)   ((uint32_t)((s)->ufs_gb * 1000000000ULL / FO_UFS_AU))

/*
 * The front panel's buttons, on the expander's pins (pressed: low), and its
 * finger, on the touchpad
 */
static void flipper_one_usb(FlipperOneState *s, int what);
static void flipper_one_headset(FlipperOneState *s, int what);
static void flipper_one_ambient(FlipperOneState *s, int dc);

static void flipper_one_input(void *opaque)
{
    FlipperOneState *s = opaque;
    FlipperOnePanelState *p = s->panel;

    pcal6416_set_pins(s->buttons, ~p->keys & 0xffff);
    /* (F0B1C2's pad is turned half round: its chip has the finger so) */
    iqs7211e_touch(s->touchpad, p->touching,
                   s->c2 ? 1000 - p->touch_x : p->touch_x,
                   s->c2 ? 1000 - p->touch_y : p->touch_y, p->touch_p);
    if (p->usb != s->usb) {
        flipper_one_usb(s, p->usb);
    }
    if (p->pd_ask) {
        g_autofree char *ask = p->pd_ask;

        p->pd_ask = NULL;
        fo_pd_charger_offer(s->pd, ask);
    }
    if (p->headset != s->headset) {
        flipper_one_headset(s, p->headset);
    }
    if (p->hdmi != s->hdmi) {
        s->hdmi = p->hdmi;
        rk3576_hdmi_plug(&s->rk3576, s->hdmi);
    }
    if (p->ambient_dc != s->ambient_dc) {
        flipper_one_ambient(s, p->ambient_dc);
    }
}

/*
 * The temperature around the device (the panel's `ambient`, 25 °C unless
 * told): the battery takes it at once (its gauge reads it, and the
 * charger's TS input), and the RK3576 warms or cools toward it, its own
 * warmth on top (rk3576_tsadc.c)
 */
static void flipper_one_ambient(FlipperOneState *s, int dc)
{
    s->ambient_dc = dc;
    s->battery.temp_dk = dc + 2732;
    s->rk3576.tsadc.ambient = dc / 10.0;
}

/*
 * The 3.5 mm jack: its switch on GPIO42 (F0B1C2: GPIO45; pulled high with a
 * plug in), the mic line on GPIO47 (ADC input 7). A four-pole headset's mic
 * is biased by the audio codec, the Linux side's (nau8822_micbias), through
 * 2.2 kΩ (the firmware's figure) and loads it as 6.8 kΩ (assumed): 2.24 V
 * at the codec's default level, 2.97 V, above the 1.5 V the firmware takes
 * for a mic present. With the bias off, as it is until Linux turns it on
 * (its headset driver for a plug in the jack, any driver for a recording),
 * the line is at 0 V: the firmware sees the plug, no mic and no buttons.
 * A button on its cable puts its resistor across the mic, as the standard
 * has them: play 0 Ω (10, its switch and the cable's wires: the firmware
 * takes exactly nothing for no button), assistant 135 Ω, volume up 240 Ω,
 * down 470 Ω.
 */
static void flipper_one_headset(FlipperOneState *s, int what)
{
    static const int ohms[FO_HEADSET_NUM] = {
        [FO_HEADSET_IN] = 6800,             /* the mic alone */
        [FO_HEADSET_PLAY] = 10,             /* "0 Ω": the switch, the cable */
        [FO_HEADSET_ASSIST] = 135,
        [FO_HEADSET_VOLUP] = 240, [FO_HEADSET_VOLDOWN] = 470,
    };
    int r = what == FO_HEADSET_IN ? 6800 :     /* ... a button across it */
            ohms[what] * 6800 / (ohms[what] + 6800);

    s->headset = what;
    s->mcu.adc_mv[7] = what == FO_HEADSET_NONE ? 0 :
                       s->mic_bias_mv * r / (r + 2200);
    /* the mic to the codec too, which a button held shorts or swamps */
    if (s->codec) {
        nau8822_headset_mic(s->codec, what == FO_HEADSET_IN);
    }
    /* the switch pulls the line up, through the MCU's resets */
    s->mcu.ext_pullup = deposit64(s->mcu.ext_pullup, FO_HP_DETECT(s), 1,
                                  what != FO_HEADSET_NONE);
    rp2350_pins_update(&s->mcu, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* the codec's microphone bias, on the jack's mic line */
static void flipper_one_mic_bias(void *opaque, int mv)
{
    FlipperOneState *s = opaque;

    s->mic_bias_mv = mv;
    flipper_one_headset(s, s->headset);
}

/* what a computer plugged in reaches: the USB mux (USB20_SEL, the main
 * expander's pin 8, which the MCU firmware raises with the Linux side's
 * rail) puts its USB 2 lines on the MCU's USB while low, on the RK3576's
 * USB0 (the Type-C port's controller) while high */
static void flipper_one_usb_data(FlipperOneState *s)
{
    if (s->usb != 2) {
        fo_usb_host_connect(s->usb_host, NULL, NULL);
    } else if (!s->usb20_sel) {
        fo_usb_host_connect(s->usb_host, &rp2350_usb_ops, &s->mcu);
    } else if (s->rk3576.maskrom.on) {          /* (its boot ROM's) */
        fo_usb_host_connect(s->usb_host, &rk_maskrom_usb_ops,
                            &s->rk3576.maskrom);
    } else {
        fo_usb_host_connect(s->usb_host, &rk_dwc3_usb_ops,
                            &s->rk3576.usb[0]);
    }
}

/*
 * The USB-C port: nothing, a charger, a computer, or a USB PD charger. The
 * charger is a USB-C one of 5 V that offers 3 A (its Rp) and shorts D+ to
 * D- (a dedicated charging port); the computer's port gives 5 V and 500 mA
 * (the default Rp, a standard port), and its data lines. Neither speaks PD,
 * and their cables are taken to drop nothing. The USB PD charger (usb_pd.c)
 * shorts D+ to D- too, and gives 5 V until a sink asks it for more over CC
 * (Flipper OS's TCPM, through the FUSB302), through a cable of 100 mΩ (as
 * assumed). VBUS goes to the FUSB302, the charger chip (which tells a new
 * source from a contract's new voltage) and the MCU's USB.
 */
#define PD_CABLE_MOHM   100

static void flipper_one_power(FlipperOneState *s, bool on);
static void flipper_one_power_led(FlipperOneState *s);

static void flipper_one_vbus(void *opaque, int mv, int ma)
{
    FlipperOneState *s = opaque;
    int was = s->vbus_mv;

    s->vbus_mv = mv;
    fusb302_vbus(s->usb_pd, mv);
    if (mv && was) {
        bq2579x_vbus(s->charger, mv, ma);
    } else {
        bq2579x_input(s->charger, mv, ma,
                      s->usb == 3 ? PD_CABLE_MOHM : 0, s->usb != 2);
    }
    rp2350_usb_vbus(&s->mcu, mv != 0);
    if (mv && !was && s->off) {
        flipper_one_power(s, true);     /* a source wakes the charger */
    }
}

/* the PD charger's doings: to the window, and the log */
static void flipper_one_pd_report(void *opaque, const char *what)
{
    FlipperOneState *s = opaque;

    fo_panel_pd(s->panel, what);
    if (s->pd) {                        /* (its offer as it is made: not) */
        qemu_log("flipper-one: %" PRId64 " ms: USB PD charger: %s\n",
                 qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL), what);
    }
}

static void flipper_one_usb(FlipperOneState *s, int what)
{
    int was = s->usb;

    if (was == 3) {
        fo_pd_charger_plug(s->pd, false);       /* its Rp and VBUS go */
    } else if (was) {
        fusb302_attach(s->usb_pd, 0);
        flipper_one_vbus(s, 0, 0);
    }
    s->usb = what;
    if (what == 3) {
        fo_pd_charger_plug(s->pd, true);
    } else if (what) {
        fusb302_attach(s->usb_pd, what == 1 ? 3000 : 900);
        flipper_one_vbus(s, 5000, what == 1 ? 3000 : 500);
    }
    flipper_one_usb_data(s);
}

/*
 * The board's supply, VSYS, through the charger's ship FET (SDRV_CTRL):
 * cut, the chips on it are as reset, the RP2350's cores held off, the
 * screen, its backlight and the LEDs dark, and the board draws nothing
 * from the battery; back, everything starts as at power-on. A system
 * power reset cuts it for 350 ms; shutdown and ship mode until a source
 * is plugged in (ship mode also wakes on QON pulled low: where the board
 * has QON is not known yet).
 */
static void flipper_one_power(FlipperOneState *s, bool on)
{
    if (on != s->off) {
        return;                         /* as it is */
    }
    s->off = !on;
    s->mcu.unpowered = !on;
    timer_del(s->power_timer);
    fo_battery_update(&s->battery);
    s->battery.load_ma = on ? 40 : 0;
    fo_battery_update(&s->battery);
    if (!on) {
        fo_jd9853_unpowered(&s->display);
        fo_panel_backlight(s->panel, 0);
        fo_panel_haptic(s->panel, false);
        for (int c = 0; c < FO_LED_CHAINS; c++) {
            fo_leds_power(&s->leds, c, false);
        }
    }
    flipper_one_power_led(s);
    fo_panel_power(s->panel, on);
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

static void flipper_one_supply(void *opaque, int what)
{
    FlipperOneState *s = opaque;

    flipper_one_power(s, false);
    if (what == FO_SUPPLY_RESET) {
        timer_mod(s->power_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 350 * SCALE_MS);
    }
}

static void flipper_one_power_back(void *opaque)
{
    flipper_one_power(opaque, true);
}

/* MASKROM_EN (the docs' BOOT0): it pulls the RK3576's SARADC_VIN0_BOOT to
 * ground, which its boot ROM reads at reset: then it skips every boot
 * medium and waits in its USB download mode. The MCU's Maskrom cuts the
 * rail and raises it with this, which it lets go a second later */
static void flipper_one_maskrom(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->maskrom_strap = level;
}

/*
 * The device as the emulator starts it: in use, Flipper OS on, its MCU just
 * starting (as after a firmware update, or a watchdog's reset). An MCU
 * restart leaves the main expander as it was: it still drives the Linux
 * side's rails and the USB mux to it, and the firmware's start keeps them
 * (its "Host is powered" path). After the board's power is cut, it starts
 * cold instead: the enables pulled down, the Linux side off until it is
 * started (the Power tab's Start Flipper OS). So does a start with BOOTSEL
 * held, a power-on with the button down: the boot ROM's USB boot has the
 * USB-C port, which a mux left on the Linux side would keep from it
 */
#define MAIN_INPUTS     0x00ff      /* the main expander's pins 0-7 */
#define MAIN_HOST_ON    ((1 << 8) | (1 << 9) | (1 << 10) | (1 << 11) | \
                         (1 << 12) | (1 << 13) | (1 << 14))
                        /* as Linux leaves them: USB20_SEL, HUB_PWR_EN,
                         * TYPE_A_UP_SW_EN, VCC5V0_DEV_S0_EN,
                         * VCC5V0_SYS_S5_EN, the header's 5 V and 3.3 V */
/* F0B1C2's: P0_7 is an output, nMUX_EN, its pull-up not fitted; high (the
 * upper USB-C port's VBUS off) as the firmware starts it */
#define C2_MAIN_INPUTS  0x007f
#define C2_NMUX_EN      (1 << 7)

/*
 * What the RK3576's SARADC reads, on Rockchip's ladder of eleven codes
 * (0, 416, 816, 1231, 1658, 2048, 2437, 2862, 3279, 3680, 4095). Channel 0
 * is SARADC_VIN0_BOOT, which its boot ROM reads for its boot media's order:
 * the board's divider has UFS, then the microSD card, then USB (Rockchip's
 * config 8, 2862, the order the docs give), and MASKROM_EN (BOOT0) pulls it
 * to ground (config 1: USB, the MaskROM). Channel 1 is BOOT1, the MCU's PWM
 * on GPIO4 (12 bits, 2 kHz) through a filter: the firmware's levels are the
 * ladder's codes, so the code is its duty. Channel 2 is the board's
 * revision, a divider U-Boot reads (0-208 f0b0c1, 209-616 f0b1c2, the
 * halfway points between codes): 0 and 416. The others: 0.
 */
#define SARADC_BOOT_ORDER   2862

/*
 * The UART between the chips, made the first time either chip's end is
 * asked for (@end 0: the RK3576's UART4; 1: the MCU's UART0): the line
 * between them, the launcher's linux4.sock (the fourth serial port)
 * watching and typing at UART4's end
 */
static Chardev *flipper_one_uart_link(FlipperOneState *s, int end)
{
    if (!s->uart_link[0]) {
        fo_uart_link_new(&s->uart_link[0], &s->uart_link[1], &s->uart4_tap,
                         serial_hd(3));
    }
    return s->uart_link[end];
}

static int flipper_one_saradc(void *opaque, int ch)
{
    FlipperOneState *s = opaque;
    int duty;

    switch (ch) {
    case 0:
        return s->maskrom_strap ? 0 : SARADC_BOOT_ORDER;
    case 1:
        duty = rp2350_pwm_duty(&s->mcu, 4);
        if (duty < 0) {                         /* (a plain pin) */
            duty = (s->mcu.pin_level >> 4) & 1 ? 65535 : 0;
        }
        return (duty * 4095 + 32767) / 65535;
    case 2:
        return strcmp(s->rev ?: FO_REV_DEFAULT, "f0b1c2") ? 0 : 416;
    }
    return 0;
}

static void flipper_one_usb20_sel(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->usb20_sel = level;
    flipper_one_usb_data(s);
}

/* an input of the main board's expander: the charger's INT (pin 2) and the
 * FUSB302's (pin 3), open drain, low when asserted */
static void flipper_one_main_input(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->main_inputs = deposit32(s->main_inputs, n, 1, level);
    pcal6416_set_pins(s->main_expander, s->main_inputs);
}

/* the FUSB302's INT_N: the main expander's P0_3; on F0B1C2 the RK3576's
 * GPIO0_B5 (the tree's usbc0 interrupt) and the MCU's GPIO34 too */
static void flipper_one_pd_int(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    flipper_one_main_input(s, 3, level);
    if (s->c2) {
        rp2350_pin_drive(&s->mcu, C2_PD_INT, level ? -1 : 0);
        rk3576_gpio_in(&s->rk3576, 0, 13, level);
    }
}

/*
 * The upper ports, USB-A and USB-C2 (the hub's ports 2 and 3), as the main
 * expander powers them (the device trees: vusb_typea_up on its P1_2,
 * vcc5v0_device_s0 on P1_3, F0B1C2's vusb_typec_up on P0_7, active low): a
 * device plugged in connects with its connector's VBUS. USB-A's switch
 * passes VCC5V0_DEVICE_S0 while P1_2 is high; USB-C2's while the mux sees
 * a sink there (its ID) and, on F0B1C2, nMUX_EN is low ("USB-C2's switch
 * turns on when nMUX_EN is low and the mux sees a sink", the firmware's
 * power service); on F0B0C1, whose P0_7 is an input, the mux's ID alone (as
 * assumed). Each switch's power-good goes to the expander, high while its
 * VBUS is up (P0_6, P0_5). The mux's VDD5 is VCC5V0_DEVICE_S0; its INT_N
 * the RK3576's GPIO1_C0 on F0B0C1, the expander's P0_4 on F0B1C2 (their
 * trees' usbmux interrupt). Not modelled: the hub's own 1.1 V (P1_1) and
 * reset, F0B0C1's mux holding the bus without VDD5 (its tree keeps the rail
 * on for that), the switches' faults.
 */
static void flipper_one_upper(FlipperOneState *s)
{
    bool a, c;

    hd3ss3220_power(s->usb_mux, s->dev5v);      /* (its ID may follow) */
    a = s->dev5v && s->usba_en;
    c = s->dev5v && s->mux_dfp && (s->nmux_low || !s->c2);
    for (int i = 0; i < 2; i++) {
        if (s->hub[i]) {
            sl6341_vbus(s->hub[i], 2, a);
            sl6341_vbus(s->hub[i], 3, c);
        }
    }
    flipper_one_main_input(s, 6, a);
    flipper_one_main_input(s, 5, c);
}

static void flipper_one_dev5v(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->dev5v = level;
    flipper_one_upper(s);
}

static void flipper_one_usba_en(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->usba_en = level;
    flipper_one_upper(s);
}

static void flipper_one_nmux(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->nmux_low = level;                        /* (the "low" output) */
    flipper_one_upper(s);
}

static void flipper_one_mux_id(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    s->mux_dfp = !level;
    flipper_one_upper(s);
}

static void flipper_one_mux_int(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    if (s->c2) {
        flipper_one_main_input(s, 4, level);
    } else {
        rk3576_gpio_in(&s->rk3576, 1, 16, level);
    }
}

/* a device plugged into USB-C2 or pulled out: the mux sees its Rd */
static void flipper_one_hub_plug(void *opaque, struct USBDevice *hub,
                                 int port, bool in)
{
    FlipperOneState *s = opaque;

    if (port == 3) {
        s->c2_in[hub == s->hub[1]] = in;
        hd3ss3220_sink(s->usb_mux, s->c2_in[0] || s->c2_in[1]);
    }
}

/* the expanders' INT and the touchpad's RDY: open drain, the board's
 * pull-ups on GPIO46, GPIO39 and GPIO9; the main expander's goes to the
 * RK3576's GPIO2_A7 as well (the tree's gpio_expander interrupt) */
static void flipper_one_buttons_int(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rp2350_pin_drive(&s->mcu, 46, level ? -1 : 0);
}

static void flipper_one_main_int(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rp2350_pin_drive(&s->mcu, 39, level ? -1 : 0);
    rk3576_gpio_in(&s->rk3576, 2, 7, level);
}

/* the LoRa module's RP2350 and its SX1262: NSS (GP3) and NRESET (GP15)
 * the radio's inputs, BUSY (GP2) and DIO1 (GP20) the RP2350's */
static void lora_nss(void *opaque, int pin, bool level, int64_t when_ns)
{
    FlipperOneState *s = opaque;

    qemu_set_irq(qdev_get_gpio_in_named(s->lora_radio, SSI_GPIO_CS, 0),
                 level);
}

static void lora_nreset(void *opaque, int pin, bool level, int64_t when_ns)
{
    FlipperOneState *s = opaque;

    qemu_set_irq(qdev_get_gpio_in_named(s->lora_radio, "nreset", 0), level);
}

static void lora_busy(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rp2350_pin_drive(&s->lora_mcu, 2, level);
}

static void lora_dio1(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rp2350_pin_drive(&s->lora_mcu, 20, level);
}

/* CPU_INT (GPIO35, F0B1C2's GPIO42; open drain, the board's pull-up): the
 * RK3576's GPIO2_A6, and the host link */
static void flipper_one_cpu_int(void *opaque, int pin, bool level,
                                int64_t when_ns)
{
    FlipperOneState *s = opaque;

    rk3576_gpio_in(&s->rk3576, 2, 6, level);
    fo_host_int(s->host, level);
}

/* the LED chains' supplies: the control expander's pins 15, 14, 13; on
 * F0B1C2 through the boost GPIO11 enables */
static void flipper_one_leds_supply(FlipperOneState *s)
{
    for (int c = 0; c < FO_LED_CHAINS; c++) {
        fo_leds_power(&s->leds, c,
                      s->led_switch[c] && (s->led_boost || !s->c2));
    }
}

static void flipper_one_led_power(void *opaque, int chain, int level)
{
    FlipperOneState *s = opaque;

    s->led_switch[chain] = level;
    flipper_one_leds_supply(s);
}

static void flipper_one_led_boost(void *opaque, int pin, bool level,
                                  int64_t when_ns)
{
    FlipperOneState *s = opaque;

    s->led_boost = level;
    flipper_one_leds_supply(s);
}

/* a pin's share of the time high, 0 ... 65535: its PWM's, or its level */
static int flipper_one_pin_share(FlipperOneState *s, int pin)
{
    int duty = rp2350_pwm_duty(&s->mcu, pin);

    return duty >= 0 ? duty : (s->mcu.pin_level >> pin) & 1 ? 65535 : 0;
}

/* F0B1C2's Power LED (the panel's LED 4): red while GPIO10 is high or let
 * go (its gate's pull-up), green while GPIO24 is low, blue while GPIO35 is,
 * each its share of the time; dark without the board's supply */
static void flipper_one_power_led(FlipperOneState *s)
{
    int r, g, b;

    if (!s->c2) {
        return;
    }
    if (s->off) {
        fo_panel_led(s->panel, FO_POWER_LED, 0);
        return;
    }
    r = flipper_one_pin_share(s, C2_LED_RED);
    g = 65535 - flipper_one_pin_share(s, C2_LED_GREEN);
    b = 65535 - flipper_one_pin_share(s, C2_LED_BLUE);
    fo_panel_led(s->panel, FO_POWER_LED,
                 (r * 255 + 32767) / 65535 << 16 |
                 (g * 255 + 32767) / 65535 << 8 | (b * 255 + 32767) / 65535);
}

static void flipper_one_power_led_pin(void *opaque, int pin, bool level,
                                      int64_t when_ns)
{
    flipper_one_power_led(opaque);
}

/*
 * The Linux side's rail (VCC5V0_SYS_S5, the main expander's pin 12): what
 * the board draws from the battery, assumed: 40 mA with it off (the MCU, the
 * screen), 400 mA with it on (about 3 W)
 */
static void fo_rk_power(FlipperOneState *s, int want);
enum { RK_OFF, RK_ON, RK_RESTART };

static void flipper_one_host_power(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    fo_battery_update(&s->battery);             /* up to now, as it was */
    s->battery.load_ma = s->off ? 0 : level ? 400 : 40;
    fo_battery_update(&s->battery);
    if (s->linux_boot && level != s->rk_rail) {
        s->rk_rail = level;
        fo_rk_power(s, level ? RK_ON : RK_OFF);
    }
    s->rk_rail = level;
}

/*
 * The expanders' RESET: GPIO43 (the control bus's), GPIO38 (the main
 * board's), open drain with the board's pull-ups; a low resets a chip only
 * when it lasts. The firmware's open-drain setup of the pins drives them
 * low for a few instructions (OUTOVER low before it lets the pin go): the
 * chips would be reset at every MCU start, and the main one's rails with
 * them, where the firmware has a powered host run on across an MCU
 * restart. On the board that glitch does not reset them. Here a low resets
 * them once it has lasted 20 ms: the virtual clock follows the host's, and
 * the glitch's few instructions are two writes to IO_BANK0, each needing
 * the BQL, which the RK3576's eight cores keep busy while Linux boots (a
 * 100 us threshold once let the glitch reset the main expander, and cut
 * the Linux side's rail as it started). The firmware's own resets hold it
 * 50 ms.
 */
#define EXPANDER_RESET_NS   (20 * SCALE_MS)

static void flipper_one_buttons_reset(void *opaque)
{
    FlipperOneState *s = opaque;

    qemu_set_irq(qdev_get_gpio_in(DEVICE(s->buttons), 0), 0);
}

static void flipper_one_main_reset(void *opaque)
{
    FlipperOneState *s = opaque;

    qemu_set_irq(qdev_get_gpio_in(DEVICE(s->main_expander), 0), 0);
}

static void flipper_one_expander_reset(void *opaque, int pin, bool level,
                                       int64_t when_ns)
{
    FlipperOneState *s = opaque;
    int i = pin == 43 ? 0 : 1;
    I2CSlave *dev = i ? s->main_expander : s->buttons;

    if (!level) {
        timer_mod(s->expander_reset[i], when_ns + EXPANDER_RESET_NS);
    } else {
        timer_del(s->expander_reset[i]);
        qemu_set_irq(qdev_get_gpio_in(DEVICE(dev), 0), 1);
    }
}

static void flipper_one_touch_rdy(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rp2350_pin_drive(&s->mcu, 9, level ? -1 : 0);
}

/* the haptic driver: its EN is GPIO7; its motor, the window's to show */
static void flipper_one_haptic_en(void *opaque, int pin, bool level,
                                  int64_t when_ns)
{
    FlipperOneState *s = opaque;

    qemu_set_irq(qdev_get_gpio_in(DEVICE(s->haptic), 0), level);
}

static void flipper_one_haptic(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    fo_panel_haptic(s->panel, level);
}

/* the screen's backlight: GPIO6's PWM, or its level as a plain pin (F0B1C2:
 * the STI9287CA's EN/PWM, GPIO13: on while high, a PWM's share its
 * brightness, its 100 kΩ pull-down keeping it off); and F0B1C2's Power
 * LED, on PWMs too */
static void flipper_one_pwm(void *opaque)
{
    FlipperOneState *s = opaque;
    int duty = s->off ? 0 : flipper_one_pin_share(s, FO_BL_PIN(s));

    fo_panel_backlight(s->panel, (duty * 255 + 32767) / 65535);
    flipper_one_power_led(s);
}

static void flipper_one_backlight_pin(void *opaque, int pin, bool level,
                                      int64_t when_ns)
{
    flipper_one_pwm(opaque);
}

/*
 * The rails the five INA4230s on the main bus measure, four each, in their
 * order (0x40, 0x41, 0x43, 0x44, 0x46; as the device tree and the MCU
 * firmware name them), with their shunts, and the RK806 regulator that is
 * each (the control board's 3.3 V is none of its). A rail is up while the
 * RK3576 runs and its regulator is on, the control board's 3.3 V while the
 * board has its supply: the NPU's rail is off unless Linux turns it on, as
 * on the device; here the GPU's too, which Panfrost lets go when the GPU
 * (not modelled) does not answer, where a real one keeps it up.
 *
 * What a rail reads is a real one's: the sbc-bench run of a rev. F0B0C1
 * (RESEARCH.md), its voltages, and its currents as Flipper OS idles; the
 * CPU rails and the card's I/O rail at the voltage their regulator puts
 * out (cpufreq's for the clock; 3.3 V, or 1.8 V for a card at UHS), the
 * NPU's too. Eight channels read their current negative on that board, the
 * same in each of its readings (their shunts the other way round to the
 * monitor's inputs), and so here. On the two CPU rails so much more for
 * each core of the cluster that is running (not waiting for an interrupt)
 * as a channel is read, at the cluster's top clock; at a lower one less
 * (rk3576_cluster_current). (The run's two snapshots of the CPU rails, at
 * rest and under load, differ by a few mA; but over its benchmarks their
 * energy counters gained 1.17 W on average on the big cluster's rail and
 * 0.38 W on the little one's, against some 0.1 W at rest.)
 */
static const struct {
    const char *name;
    uint32_t shunt_uohm;
    int8_t reg;                         /* its RK806 regulator; -1 none */
    bool vsel;                          /* at the regulator's voltage, not
                                           at mv */
    uint16_t mv;
    int32_t ua;                         /* at rest; < 0: it reads negative */
    int8_t cluster;                     /* a CPU rail's: 0 the A53s, 1 the
                                           A72s; -1 */
    uint16_t ma_per_core;
} fo_rails[20] = {
    { "VDD_0V75_S3",         50000, RK806_NLDO(1),  0,  748,    -2000, -1 },
    { "VCC3V3_CONTROL",      10000, -1,             0, 3330,    41000, -1 },
    { "VDD0V85_DDR_S0",      20000, RK806_DCDC(10), 0,  857,  -250000, -1 },
    { "VCC_3V3_S3",          10000, RK806_DCDC(4),  0, 3290,   274000, -1 },
    { "VDDQ0V51_DDR_S0",     20000, RK806_DCDC(6),  0,  507,    17000, -1 },
    { "VDD0V75_NPU_S0",      10000, RK806_DCDC(2),  1,    0,     5000, -1 },
    { "VDD0V75_GPU_S0",      20000, RK806_DCDC(5),  0,  753,    -9000, -1 },
    { "VDD0V75_LOGIC_S0",    20000, RK806_DCDC(7),  0,  758,  -140000, -1 },
    { "VDD0V75_CPU_BIG_S0",  10000, RK806_DCDC(1),  1,    0,   118000,  1,
      350 },
    { "VDDA_1V2_S0",         50000, RK806_PLDO(3),  0, 1190,      540, -1 },
    { "VCCA_1V8_S0",         20000, RK806_PLDO(1),  0, 1800,   109000, -1 },
    { "VDD0V75_CPU_LIT_S0",  10000, RK806_DCDC(3),  1,    0,   -95000,  0,
      120 },
    { "VDDA_0V75_S0",        50000, RK806_NLDO(5),  0,  752,   -13000, -1 },
    { "VDDA_0V85_S0",        20000, RK806_NLDO(4),  0,  844,  -241000, -1 },
    { "VDDA0V75_HDMI_S0",    20000, RK806_NLDO(3),  0,  833,     4000, -1 },
    { "VDDA0V85_DDR_PLL_S0", 50000, RK806_NLDO(2),  0,  848,     6000, -1 },
    { "VCCA_3V3_S0",         20000, RK806_PLDO(4),  0, 3290,    -2000, -1 },
    { "VCCIO_3V3_SD_S0",     50000, RK806_PLDO(5),  1,    0,        0, -1 },
    { "VDD2_1V05_DDR_S3",    20000, RK806_DCDC(9),  0, 1050,    58000, -1 },
    { "VCC_1V8_S3",          20000, RK806_DCDC(8),  0, 1780,   262000, -1 },
};

static void flipper_one_rail(void *opaque, int rail, int32_t *mv,
                             int32_t *ua)
{
    FlipperOneState *s = opaque;
    int c = fo_rails[rail].cluster;
    int reg = fo_rails[rail].reg;
    int uv = reg < 0 ? fo_rails[rail].mv * 1000 : 0;
    double core_ma = 0;

    *mv = *ua = 0;
    if (s->off || (reg >= 0 && !s->rk_on)) {
        return;
    }
    if (reg >= 0 && !(uv = rk806_output_uv(s->pmic, reg))) {
        return;                                 /* (its regulator is off) */
    }
    *mv = fo_rails[rail].vsel ? uv / 1000 : fo_rails[rail].mv;
    if (c >= 0) {
        for (int i = 0; i < 4; i++) {
            if (!qatomic_read(&CPU(&s->rk3576.cpu[c * 4 + i])->halted)) {
                core_ma += fo_rails[rail].ma_per_core;
            }
        }
        core_ma *= rk3576_cluster_current(&s->rk3576, c);
    }
    *ua = fo_rails[rail].ua + (fo_rails[rail].ua < 0 ? -1 : 1) *
                              (int32_t)(core_ma * 1000 + 0.5);
}

/* the microSD card's I/O rail: the RK806's PLDO5 (vccio_3v3_sd_s0), 3.3 V
 * or, for a card at UHS, 1.8 V */
static int flipper_one_sd_io_mv(void *opaque)
{
    FlipperOneState *s = opaque;

    return s->rk_on ? rk806_output_uv(s->pmic, RK806_PLDO(5)) / 1000 : 0;
}

/* the main board's bus: the MCU's PIO I2C, and the RK3576's I2C2 */
static bool flipper_one_main_bus_claim(void *opaque, bool claim)
{
    FlipperOneState *s = opaque;

    return fo_i2c_pins_claim(&s->main_bus, claim);
}

/*
 * The link: the RK3576's I2C0 reaches the MCU's I2C1, which its firmware
 * serves in slave mode at 0x69 (its intercom). The MCU's controller takes
 * each byte when its FIFOs let it, holding SCL until then.
 */
static int flipper_one_link_start(void *opaque, uint8_t addr, bool read)
{
    FlipperOneState *s = opaque;

    return rp2350_i2c_target_start(&s->mcu, 1, addr, read) ? 1 : -1;
}

static int flipper_one_link_write(void *opaque, uint8_t byte)
{
    FlipperOneState *s = opaque;

    return rp2350_i2c_target_write(&s->mcu, 1, byte);
}

static int flipper_one_link_read(void *opaque, uint8_t *byte)
{
    FlipperOneState *s = opaque;

    return rp2350_i2c_target_read(&s->mcu, 1, byte);
}

static void flipper_one_link_nack(void *opaque)
{
    FlipperOneState *s = opaque;

    rp2350_i2c_target_nack(&s->mcu, 1);
}

static void flipper_one_link_stop(void *opaque)
{
    FlipperOneState *s = opaque;

    rp2350_i2c_target_stop(&s->mcu, 1);
}

static void flipper_one_link_release(void *opaque)
{
    FlipperOneState *s = opaque;

    rk_i2c_release(&s->rk3576.i2c[0]);
}

/*
 * The display link: Flipper OS sends a frame over SPI0 (CS0) between
 * "active" going low and back high, the RK3576's GPIO0_D1 (pin 25); the
 * frame then goes to the MCU as the RK3576 sends it, edge by edge on its
 * GPIO25 (active), 26 (SCK) and 28 (MOSI) (host_spi.c), after the frame
 * before it. Frames that come while two wait to go are dropped. And a
 * frame the same as the last one sent, within a second of it, is not sent
 * again: the MCU's screen would not change, and its PIO's capture of a
 * frame is the machine's dearest work. (U-Boot redraws its unchanging boot
 * menu five times a second, each frame a word at a time into SPI0's FIFO:
 * captured, they kept its core waiting on the BQL, and its keys unread.)
 */
#define FRAME_SAME_MS   1000
#define FRAME_MAX       65536

static void flipper_one_spi0_out(void *opaque, int cs, const uint8_t *data,
                                 int len)
{
    FlipperOneState *s = opaque;

    if (s->frame_active && (cs & 1) && s->frame->len + len <= FRAME_MAX) {
        g_byte_array_append(s->frame, data, len);
    }
}

static void flipper_one_rk_gpio(void *opaque, int bank, int pin, bool level)
{
    FlipperOneState *s = opaque;

    if ((bank == 1 && pin == 29) ||             /* GPIO1_D5: the MT7921's
                                                   PMU_EN (rfkill's) */
        (s->c2 && bank == 2 && pin == 13)) {    /* GPIO2_B5: its 3.3 V
                                                   (F0B1C2) */
        if (bank == 1) {
            s->wifi_pmu = level;
        } else {
            s->wifi_3v3 = level;
        }
        if (s->mt7921) {
            mt7921_power(s->mt7921, s->wifi_pmu && s->wifi_3v3);
        }
        return;
    }
    if (bank == 4 && pin == 0) {                /* GPIO4_A0: the M.2 slot's
                                                   W_DISABLE2# (rfkill's
                                                   "M.2 WWAN (WDISABLE2)"):
                                                   the modem's GNSS */
        if (s->rm520n) {
            rm520n_gnss_line(s->rm520n, level);
        }
        return;
    }
    if (bank == 2 && pin == 12) {               /* GPIO2_B4: W_DISABLE1#
                                                   (rfkill's "M.2 WWAN"):
                                                   airplane mode, low */
        if (s->rm520n) {
            rm520n_w_disable1(s->rm520n, !level);
        }
        return;
    }
    if ((bank == 0 && pin == 9) || (bank == 2 && pin == 11) ||
        (bank == 3 && pin == 16)) {
        /* GPIO0_B1, GPIO2_B3, GPIO3_C0: the M.2 slot's 3.3 V (vcc3v3_m2),
         * its FULL_CARD_POWER_OFF# and RESET# (Linux's tree has the supply
         * on, and holds the two released, high) */
        bool on;

        if (bank == 0) {
            s->m2_vcc = level;
        } else if (bank == 2) {
            s->m2_power = level;
        } else {
            s->m2_unreset = level;
        }
        on = s->m2_vcc && s->m2_power && s->m2_unreset;
        if (s->rm520n && on != s->m2_on) {
            s->m2_on = on;
            qemu_log("flipper-one: %" PRId64 " ms: the M.2 slot's card is "
                     "%s\n", qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                     on ? "on" : "off");
            rm520n_power(s->rm520n, on);
        }
        return;
    }
    if (bank != 0 || pin != 25) {
        return;
    }
    if (!level) {                               /* active: a frame */
        s->frame_active = true;
        g_byte_array_set_size(s->frame, 0);
    } else if (s->frame_active) {
        s->frame_active = false;
        int64_t now = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);

        if (!s->frame->len) {
            return;
        }
        if (s->last_frame && s->last_frame->len == s->frame->len &&
            now - s->last_frame_ms < FRAME_SAME_MS &&
            !memcmp(s->last_frame->data, s->frame->data, s->frame->len)) {
            s->frames_same++;
            return;
        }
        if (fo_host_spi_waiting(&s->linux_frames) >= 2) {
            s->frames_dropped++;
            return;
        }
        if (!s->last_frame) {
            s->last_frame = g_byte_array_sized_new(FO_LCD_H * (FO_LCD_W + 2));
        }
        g_byte_array_set_size(s->last_frame, 0);
        g_byte_array_append(s->last_frame, s->frame->data, s->frame->len);
        s->last_frame_ms = now;
        fo_host_spi_send(&s->linux_frames, s->frame);   /* (its now) */
        s->frame = g_byte_array_sized_new(FO_LCD_H * (FO_LCD_W + 2));
    }
}

static void flipper_one_frame_sent(void *opaque)
{
    FlipperOneState *s = opaque;

    s->frames_sent++;
}

/*
 * The RK3576 has its supply when the MCU switches VCC5V0_SYS_S5 on (the
 * main expander's pin 12), as on the device. At the machine's start its
 * cores are off; the kernel (-kernel, as QEMU loads it) starts when the
 * rail comes on, from its images in DRAM as they were loaded (put back
 * each time after the first: a run writes over them). Or U-Boot does
 * (uboot=on), as on the device: at each start the machine leaves what the
 * DDR blob leaves, loads U-Boot from the microSD card as SPL does (fo_spl)
 * and starts it at EL2, as TF-A starts BL33. Without its rail, or after
 * Linux's PSCI SYSTEM_OFF, the cores are off and its devices as at
 * power-on, and the PMU's always-on registers lost; SYSTEM_RESET starts it
 * again. The MCU runs on through all of it.
 */
static void fo_rk_save_images(FlipperOneState *s)
{
    AddressSpace *as = &address_space_memory;
    MemTxAttrs attrs = MEMTXATTRS_UNSPECIFIED;
    uint64_t ksize = 0;
    uint32_t dtsize = 0;
    struct {
        hwaddr addr;
        size_t len;
    } r[4];

    /* the kernel's Image header says its size, the DTB's its own */
    address_space_read(as, s->binfo.entry + 16, attrs, &ksize, 8);
    address_space_read(as, s->binfo.dtb_start + 4, attrs, &dtsize, 4);
    r[0].addr = s->binfo.loader_start;
    r[0].len = 0x1000;
    r[1].addr = s->binfo.entry;
    r[1].len = MIN(le64_to_cpu(ksize) ?: 64 * MiB, 256 * MiB);
    r[2].addr = s->binfo.initrd_start;
    r[2].len = s->binfo.initrd_size;
    r[3].addr = s->binfo.dtb_start;
    r[3].len = MIN(be32_to_cpu(dtsize), 4 * MiB);
    for (int i = 0; i < 4; i++) {
        if (!r[i].len) {
            continue;
        }
        s->rk_images[s->rk_nimages].addr = r[i].addr;
        s->rk_images[s->rk_nimages].len = r[i].len;
        s->rk_images[s->rk_nimages].data = g_malloc(r[i].len);
        address_space_read(as, r[i].addr, attrs,
                           s->rk_images[s->rk_nimages].data, r[i].len);
        s->rk_nimages++;
    }
}

static void fo_rk_restore_images(FlipperOneState *s)
{
    for (int i = 0; i < s->rk_nimages; i++) {
        address_space_write(&address_space_memory, s->rk_images[i].addr,
                            MEMTXATTRS_UNSPECIFIED, s->rk_images[i].data,
                            s->rk_images[i].len);
    }
}

/*
 * ... at a restart: the boot CPU's safe work (every other CPU out of its
 * loop), which it does before it runs again. Every translated block goes
 * first: they are the last run's, and the images written over them (~100
 * MB) invalidated them page by page, 10 s with the main loop held.
 */
static void fo_rk_restore_work(CPUState *cpu, run_on_cpu_data data)
{
    if (tcg_enabled()) {
        tb_flush__exclusive_or_serial();
    }
    fo_rk_restore_images(data.host_ptr);
}

/*
 * U-Boot proper, as SPL loads it on the device: from the microSD card's
 * u-boot.itb (a FIT at sector 16384, its images' data after its tree or in
 * it), the configuration for the board's revision (compatible
 * "flipper,one-rev-REV"; the FIT's default if none is), U-Boot at its load
 * address and that configuration's device tree right after it, where U-Boot
 * looks for its own. TF-A's images are left: the machine is TF-A (QEMU's
 * PSCI, the SCMI server). Its entry; 0 if there is nothing SPL would start
 * (the boot ROM would go on to its USB mode).
 */
#define FO_SPL_FIT      (16384 * 512)
#define FO_SPL_FIT_MAX  (64 * KiB)

static bool fo_fit_addr(const void *fit, int node, const char *name,
                        hwaddr *addr)
{
    int len;
    const fdt32_t *p = fdt_getprop(fit, node, name, &len);

    if (!p || (len != 4 && len != 8)) {
        return false;
    }
    *addr = len == 8 ? (hwaddr)fdt32_to_cpu(p[0]) << 32 | fdt32_to_cpu(p[1])
                     : fdt32_to_cpu(p[0]);
    return true;
}

/* an image of the FIT into DRAM at *@addr, or at its own load address if
 * that is 0: its length, 0 if it cannot be */
static uint32_t fo_spl_image(FlipperOneState *s, const void *fit, int node,
                             int64_t data_at, hwaddr *addr)
{
    const char *comp = fdt_getprop(fit, node, "compression", NULL);
    g_autofree uint8_t *buf = NULL;
    const void *data;
    hwaddr pos, size;
    int len;

    if ((comp && strcmp(comp, "none")) ||
        (!*addr && !fo_fit_addr(fit, node, "load", addr))) {
        return 0;
    }
    data = fdt_getprop(fit, node, "data", &len);
    if (!data) {
        if (!fo_fit_addr(fit, node, "data-size", &size) || !size ||
            size > 64 * MiB) {
            return 0;
        }
        if (fo_fit_addr(fit, node, "data-position", &pos)) {
            pos += FO_SPL_FIT;
        } else if (fo_fit_addr(fit, node, "data-offset", &pos)) {
            pos += data_at;
        } else {
            return 0;
        }
        len = size;
        buf = g_malloc(len);
        if (blk_pread(s->boot_blk, pos, len, buf, 0) < 0) {
            return 0;
        }
        data = buf;
    }
    address_space_write(&address_space_memory, *addr, MEMTXATTRS_UNSPECIFIED,
                        data, len);
    return len;
}

static hwaddr fo_spl_fail(const char *why)
{
    qemu_log("flipper-one: SPL: %s\n", why);
    return 0;
}

/*
 * What the boot ROM boots, in the order SARADC_VIN0_BOOT gives it (the
 * board's config 8: UFS, then the microSD card, then USB): a medium with
 * Rockchip's RKNS image (DDR init and SPL) 32 KiB in, the UFS read through
 * its enabled boot LU. Its u-boot-rockchip.bin there has the FIT for SPL at
 * 8 MiB on both.
 */
#define FO_RKNS_AT      0x8000

static bool fo_bootable(BlockBackend *blk)
{
    uint8_t magic[4];

    return blk && blk_is_inserted(blk) &&
           blk_pread(blk, FO_RKNS_AT, sizeof(magic), magic, 0) >= 0 &&
           !memcmp(magic, "RKNS", 4);
}

/*
 * The UFS's enabled boot LU: bBootLunEn, as the device's own state keeps
 * it (patch 0017's nvram: A until something switches it), and the LU its
 * configuration gives that boot LUN ID (patch 0030's, kept beside it);
 * none while its boot feature is off (bBootEnable), as a device ships
 */
static BlockBackend *fo_ufs_boot_lu(void)
{
    BlockBackend *nv = blk_by_name("ufsnv");
    uint8_t buf[512];
    int en = 1;

    if (nv && blk_pread(nv, 0, sizeof(buf), buf, 0) >= 0 &&
        !memcmp(buf, "QUFSNV01", 8)) {
        en = buf[8];
        if (!memcmp(buf + 16, "QUFSCF01", 8)) {
            const uint8_t *cfg = buf + 24;

            for (int i = 0; i < 8 && cfg[3] && en; i++) {
                const uint8_t *p = cfg + 0x16 + i * 0x1a;
                g_autofree char *id = i ? g_strdup_printf("ufs%d", i)
                                        : g_strdup("ufs");

                if (p[0] && p[1] == en) {
                    return blk_by_name(id);
                }
            }
            return NULL;
        }
    }
    return en == 1 ? blk_by_name("ufs1") : en == 2 ? blk_by_name("ufs2")
                                                   : NULL;
}

/* the medium the boot ROM boots (boot_blk): false if none has an image,
 * and it falls back to its USB download */
static bool fo_boot_rom(FlipperOneState *s)
{
    s->boot_blk = fo_ufs_boot_lu();
    if (!fo_bootable(s->boot_blk)) {
        s->boot_blk = s->sd_blk;
    }
    if (!fo_bootable(s->boot_blk)) {
        s->boot_blk = NULL;
        qemu_log("flipper-one: the boot ROM finds nothing to boot on the "
                 "UFS's boot LU or the microSD card: it waits in its MaskROM, "
                 "for a USB download\n");
        return false;
    }
    qemu_log("flipper-one: the boot ROM boots %s\n",
             s->boot_blk == s->sd_blk ? "the microSD card"
                                      : "the UFS's boot LU");
    return true;
}

/* SPL, from the medium the boot ROM chose: U-Boot proper from its FIT */
static hwaddr fo_spl(FlipperOneState *s)
{
    g_autofree char *compat = g_strdup_printf("flipper,one-rev-%s",
                                              s->rev ?: FO_REV_DEFAULT);
    g_autofree uint8_t *fit = NULL;
    uint8_t head[sizeof(struct fdt_header)];
    int images, confs, conf = -1, node, uboot = -1;
    const char *name, *os;
    hwaddr addr = 0, entry, fdt_at;
    uint32_t len, size;

    if (blk_pread(s->boot_blk, FO_SPL_FIT, sizeof(head), head, 0) < 0 ||
        fdt_magic(head) != FDT_MAGIC) {
        return fo_spl_fail("no u-boot.itb 8 MiB in");
    }
    size = fdt_totalsize(head);
    if (size < sizeof(head) || size > FO_SPL_FIT_MAX) {
        return fo_spl_fail("u-boot.itb's tree is not one SPL takes");
    }
    fit = g_malloc(size);
    if (blk_pread(s->boot_blk, FO_SPL_FIT, size, fit, 0) < 0 ||
        fdt_check_header(fit)) {
        return fo_spl_fail("u-boot.itb's tree is not one SPL takes");
    }
    images = fdt_path_offset(fit, "/images");
    confs = fdt_path_offset(fit, "/configurations");
    if (images < 0 || confs < 0) {
        return fo_spl_fail("u-boot.itb has no images or configurations");
    }
    fdt_for_each_subnode(node, fit, confs) {
        const char *c = fdt_getprop(fit, node, "compatible", NULL);

        if (c && !strcmp(c, compat)) {
            conf = node;
            break;
        }
    }
    if (conf < 0) {
        name = fdt_getprop(fit, confs, "default", NULL);
        conf = name ? fdt_subnode_offset(fit, confs, name) : -1;
        qemu_log("flipper-one: SPL: no configuration for %s: the default\n",
                 compat);
        if (conf < 0) {
            return fo_spl_fail("u-boot.itb has no default configuration");
        }
    }
    /* U-Boot: of the configuration's images, the one whose OS is U-Boot */
    for (int i = 0; uboot < 0; i++) {
        name = fdt_stringlist_get(fit, conf, "loadables", i, NULL);
        if (!name && !i) {
            name = fdt_getprop(fit, conf, "firmware", NULL);
        }
        if (!name) {
            break;
        }
        node = fdt_subnode_offset(fit, images, name);
        os = node >= 0 ? fdt_getprop(fit, node, "os", NULL) : NULL;
        if (os && !strcmp(os, "u-boot")) {
            uboot = node;
        }
    }
    if (uboot < 0) {
        name = fdt_getprop(fit, conf, "firmware", NULL);
        node = name ? fdt_subnode_offset(fit, images, name) : -1;
        os = node >= 0 ? fdt_getprop(fit, node, "os", NULL) : NULL;
        if (os && !strcmp(os, "u-boot")) {
            uboot = node;
        }
    }
    if (uboot < 0 || !(len = fo_spl_image(s, fit, uboot, FO_SPL_FIT +
                                          ROUND_UP(size, 4), &addr))) {
        return fo_spl_fail("no U-Boot in u-boot.itb that SPL could load");
    }
    entry = addr;
    fo_fit_addr(fit, uboot, "entry", &entry);
    name = fdt_getprop(fit, conf, "fdt", NULL);
    node = name ? fdt_subnode_offset(fit, images, name) : -1;
    fdt_at = ROUND_UP(addr + len, 8);
    if (node < 0 || !fo_spl_image(s, fit, node, FO_SPL_FIT + ROUND_UP(size, 4),
                                  &fdt_at)) {
        return fo_spl_fail("no device tree for U-Boot in u-boot.itb");
    }
    qemu_log("flipper-one: SPL: U-Boot at 0x%" HWADDR_PRIx ", %s after it\n",
             addr, (const char *)fdt_getprop(fit, conf, "description", NULL)
                   ?: name);
    return entry;
}

/*
 * The Flipper OS installer, as rockusb's download-boot starts it on the
 * device: a FIT for U-Boot's SPL in its Falcon mode, whose configuration for
 * the board's revision has the kernel (zstd), its ramdisk and its device
 * tree, besides TF-A's BL31 (falcon=FILE). The machine is SPL and TF-A here,
 * as for U-Boot (fo_spl): the kernel decompressed to its load address, the
 * ramdisk and the tree to theirs, the tree given the memory (after TF-A's 2
 * MiB, as the direct boot has it: SPL adds the node; the tree's /chosen
 * already has the ramdisk and the kernel's arguments), and the kernel
 * started at EL2 with the tree's address in x0, PSCI and SCMI the machine's
 * own. Its entry, 0 if it cannot be.
 */
#define FO_FALCON_KERNEL_MAX    (128 * MiB)

static const uint8_t *fo_falcon_data(FlipperOneState *s, int node,
                                     size_t *len)
{
    const void *fit = s->falcon_fit;
    hwaddr off, size;
    int l;
    const void *data = fdt_getprop(fit, node, "data", &l);

    if (data) {
        *len = l;
        return data;
    }
    if (!fo_fit_addr(fit, node, "data-size", &size)) {
        return NULL;
    }
    if (fo_fit_addr(fit, node, "data-offset", &off)) {
        off += ROUND_UP(fdt_totalsize(fit), 4);
    } else if (!fo_fit_addr(fit, node, "data-position", &off)) {
        return NULL;
    }
    if (off > s->falcon_len || size > s->falcon_len - off) {
        return NULL;
    }
    *len = size;
    return s->falcon_fit + off;
}

/*
 * The kernel's tree, as the machine gives it (a direct boot, or SPL's
 * Falcon mode): its CPUs' idle states that power a core down (the RK3576's
 * cpu-sleep: PSCI's power-down, its local timer stopped) unavailable, as
 * firmware does with a state it does not provide. QEMU's PSCI does a
 * CPU_SUSPEND as a WFI and returns, which Linux takes for a failed entry,
 * after its whole way into and out of a power-down state for nothing: the
 * CPU PM notifiers (the GIC's per-CPU state saved and restored), the tick
 * handed to the broadcast timer and back. Idle, QEMU took 2.6 times the
 * host CPU, and an IPI to an idle core four times as long (log 106).
 * Linux idles with WFI then, as with no idle states. Not with deep-idle=on:
 * the tree as it is, the device's.
 */
static int fo_fdt_idle_states(FlipperOneState *s, void *fdt)
{
    int node = -1, err;

    if (s->deep_idle) {
        return 0;
    }
    while ((node = fdt_node_offset_by_compatible(fdt, node,
                                                 "arm,idle-state")) >= 0) {
        err = fdt_setprop_string(fdt, node, "status", "disabled");
        if (err) {
            return err;
        }
    }
    return 0;
}

/* an image of the configuration to its load address: its end, 0 if not */
static hwaddr fo_falcon_image(FlipperOneState *s, int node, bool tree)
{
    const void *fit = s->falcon_fit;
    const char *comp = fdt_getprop(fit, node, "compression", NULL);
    g_autofree uint8_t *buf = NULL;
    const uint8_t *data;
    size_t len;
    hwaddr load;

    if (!fo_fit_addr(fit, node, "load", &load) ||
        !(data = fo_falcon_data(s, node, &len))) {
        return 0;
    }
    if (comp && !strcmp(comp, "zstd")) {
        unsigned long long n = ZSTD_getFrameContentSize(data, len);

        if (n == ZSTD_CONTENTSIZE_ERROR || n == ZSTD_CONTENTSIZE_UNKNOWN ||
            n > FO_FALCON_KERNEL_MAX) {
            return 0;
        }
        buf = g_malloc(n);
        if (ZSTD_isError(ZSTD_decompress(buf, n, data, len))) {
            return 0;
        }
        data = buf;
        len = n;
    } else if (comp && strcmp(comp, "none")) {
        return 0;
    }
    if (tree) {                         /* the memory, as SPL adds it */
        hwaddr base = RK3576_DRAM_BASE + RK3576_TFA_SIZE;
        uint64_t size = MACHINE(s)->ram_size - RK3576_TFA_SIZE;
        fdt32_t reg[4] = {
            cpu_to_fdt32(base >> 32), cpu_to_fdt32(base),
            cpu_to_fdt32(size >> 32), cpu_to_fdt32(size),
        };
        uint8_t *t = g_malloc(len + 1024);
        int m;

        if (fdt_open_into(data, t, len + 1024) ||
            (m = fdt_add_subnode(t, 0, "memory@40200000")) < 0 ||
            fdt_setprop_string(t, m, "device_type", "memory") ||
            fdt_setprop(t, m, "reg", reg, sizeof(reg)) ||
            fo_fdt_idle_states(s, t) || fdt_pack(t)) {
            g_free(t);
            return 0;
        }
        g_free(buf);
        buf = t;
        data = t;
        len = fdt_totalsize(t);
    }
    address_space_write(&address_space_memory, load, MEMTXATTRS_UNSPECIFIED,
                        data, len);
    return load + len;
}

static hwaddr fo_falcon_boot(FlipperOneState *s)
{
    g_autofree char *compat = g_strdup_printf("flipper,one-rev-%s",
                                              s->rev ?: FO_REV_DEFAULT);
    const void *fit = s->falcon_fit;
    const char *name, *type;
    int images, confs, conf = -1, node;
    hwaddr entry = 0, fdt_at = 0;

    if (s->falcon_len < sizeof(struct fdt_header) || fdt_check_header(fit) ||
        fdt_totalsize(fit) > s->falcon_len) {
        return fo_spl_fail("the installer is not a FIT");
    }
    images = fdt_path_offset(fit, "/images");
    confs = fdt_path_offset(fit, "/configurations");
    if (images < 0 || confs < 0) {
        return fo_spl_fail("the installer's FIT has no images or "
                           "configurations");
    }
    fdt_for_each_subnode(node, fit, confs) {
        if (!fdt_stringlist_search(fit, node, "compatible", compat)) {
            conf = node;
            break;
        }
    }
    if (conf < 0) {
        return fo_spl_fail("the installer has no configuration for this "
                           "board's revision");
    }
    /* its loadables (TF-A's left out: the machine is it) and its tree */
    for (int i = 0; (name = fdt_stringlist_get(fit, conf, "loadables", i,
                                                NULL)); i++) {
        node = fdt_subnode_offset(fit, images, name);
        type = node >= 0 ? fdt_getprop(fit, node, "type", NULL) : NULL;
        if (!type || !strcmp(type, "firmware")) {
            continue;
        }
        if (!fo_falcon_image(s, node, false)) {
            return fo_spl_fail("an image of the installer could not be "
                               "loaded");
        }
        if (!strcmp(type, "kernel") &&
            !fo_fit_addr(fit, node, "entry", &entry)) {
            fo_fit_addr(fit, node, "load", &entry);
        }
    }
    name = fdt_getprop(fit, conf, "fdt", NULL);
    node = name ? fdt_subnode_offset(fit, images, name) : -1;
    if (node < 0 || !fo_fit_addr(fit, node, "load", &fdt_at) ||
        !fo_falcon_image(s, node, true)) {
        return fo_spl_fail("no device tree in the installer");
    }
    if (!entry) {
        return fo_spl_fail("no kernel in the installer");
    }
    s->entry_x0 = fdt_at;
    qemu_log("flipper-one: SPL (Falcon): the kernel at 0x%" HWADDR_PRIx
             ", %s at 0x%" HWADDR_PRIx "\n", entry,
             (const char *)fdt_getprop(fit, conf, "description", NULL) ?: name,
             fdt_at);
    return entry;
}

/* ... the installer's file (falcon=FILE), read once */
static hwaddr fo_falcon(FlipperOneState *s)
{
    g_autoptr(GError) err = NULL;

    if (!s->falcon_fit &&
        !g_file_get_contents(s->falcon, (char **)&s->falcon_fit,
                             &s->falcon_len, &err)) {
        return fo_spl_fail(err->message);
    }
    return fo_falcon_boot(s);
}

/* the first FIT (a tree with images and configurations) in @data, with
 * what follows it (its images' data, if they are outside it) */
static const uint8_t *fo_find_fit(const uint8_t *data, size_t len,
                                  size_t *fit_len)
{
    for (size_t at = 0; at + sizeof(struct fdt_header) <= len; at += 4) {
        const void *t = data + at;

        if (fdt_magic(t) == FDT_MAGIC && fdt_totalsize(t) <= len - at &&
            !fdt_check_header(t) && fdt_path_offset(t, "/images") >= 0 &&
            fdt_path_offset(t, "/configurations") >= 0) {
            *fit_len = len - at;
            return t;
        }
    }
    return NULL;
}

static void fo_rk_cpu_off(ARMCPU *cpu)
{
    arm_set_cpu_power_state(cpu, PSCI_OFF);
    CPU(cpu)->halted = 1;
}

/* in the main loop, the cores stopped: off, on, or started again */
/* the RK3576's CPUs as TF-A leaves them: CPU 0 at @entry (x0: entry_x0),
 * the others off, for PSCI's CPU_ON; all of them off with no @entry. The
 * vCPUs paused. */
static void fo_rk_start(FlipperOneState *s, hwaddr entry)
{
    if (entry) {
        rk_scmi_reset(&s->rk3576.scmi);         /* (TF-A's start) */
    }
    for (int i = 0; i < RK3576_NCPUS; i++) {
        ARMCPU *cpu = &s->rk3576.cpu[i];
        CPUState *cs = CPU(cpu);

        cpu_reset(cs);
        if (entry && i == 0) {
            arm_emulate_firmware_reset(cs, 2);  /* as QEMU's own direct boot,
                                                   or TF-A to BL33 */
            cpu_set_pc(cs, entry);
            cpu->env.xregs[0] = s->entry_x0;
            arm_rebuild_hflags(&cpu->env);
        } else {
            fo_rk_cpu_off(cpu);
        }
    }
    s->rk_on = entry != 0;
}

/*
 * What the boot ROM's USB download runs (rk3576_maskrom.c). 0x471 code, for
 * SRAM, is the DDR blob (or its like): the machine does its work
 * (rk3576_ddr_blob()), and the boot ROM waits for the next. 0x472 code, for
 * DRAM, is SPL: the machine plays U-Boot's SPL in its Falcon mode on the
 * FIT that the payload has after SPL's code, as rockusb's download-boot of
 * the Flipper OS installer's loader has it (fo_falcon_boot()). The boot ROM
 * is left then, whatever comes of it. 0x472 code with no FIT is a usbplug,
 * as a Rockchip loader for rkdeveloptool has one: the machine plays that
 * too, Rockusb's Loader mode on USB0 (rk_maskrom_loader()), the UFS's LU 0
 * behind it (or the card, if Rockusb switches to it). Its reset restarts
 * the RK3576.
 */
static void fo_maskrom_run(void *opaque, uint16_t code, const uint8_t *data,
                           size_t len)
{
    FlipperOneState *s = opaque;
    bool running = runstate_is_running();
    const uint8_t *fit = NULL;
    size_t fit_len = 0;
    hwaddr entry = 0;

    if (code == 0x471) {
        rk3576_ddr_blob(&s->rk3576, MACHINE(s)->ram_size);
        s->dram_up = true;
        qemu_log("flipper-one: %" PRId64 " ms: the boot ROM's 0x471 code "
                 "ran: the DRAM is up (the machine's DDR blob)\n",
                 qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
        return;
    }
    if (s->dram_up && !(fit = fo_find_fit(data, len, &fit_len))) {
        qemu_log("flipper-one: %" PRId64 " ms: the boot ROM's 0x472 code has "
                 "no FIT: a usbplug, which the machine plays: Rockusb's Loader "
                 "mode on USB0, %s behind it\n",
                 qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                 blk_by_name("ufs") ? "the UFS's LU 0" : "the microSD card");
        rk_maskrom_loader(&s->rk3576.maskrom, blk_by_name("ufs"), s->sd_blk);
        return;
    }
    s->in_maskrom = false;                      /* SPL's from here */
    rk_maskrom_set(&s->rk3576.maskrom, false);
    flipper_one_usb_data(s);
    s->entry_x0 = 0;
    if (!s->dram_up) {
        fo_spl_fail("0x472 code with the DRAM not up (no 0x471 code before "
                    "it): it cannot run");
    } else {
        g_free(s->falcon_fit);
        s->falcon_fit = g_memdup2(fit, fit_len);
        s->falcon_len = fit_len;
        s->falcon_done = true;
        entry = fo_falcon_boot(s);
    }
    if (running) {
        pause_all_vcpus();
    }
    fo_rk_start(s, entry);
    if (running) {
        resume_all_vcpus();
    }
    qemu_log("flipper-one: %" PRId64 " ms: the RK3576 %s\n",
             qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
             entry ? "starts what the boot ROM's USB download gave it"
                   : "has nothing to start");
    fo_panel_rk3576(s->panel, s->rk_on);
}

static void fo_rk_power_bh(void *opaque)
{
    FlipperOneState *s = opaque;
    bool running = runstate_is_running();
    int want = s->rk_want;
    hwaddr entry = 0;

    s->entry_x0 = 0;
    if (want != RK_OFF && !s->rk_rail) {
        want = RK_OFF;
    }
    if (want == RK_ON && s->rk_on && !s->rk_lost) {
        return;                                 /* (on already) */
    }
    s->rk_lost = false;
    rk_maskrom_set(&s->rk3576.maskrom, false);  /* (its USB0 goes, to come
                                                   back if it is still due) */
    if (running) {
        pause_all_vcpus();
    }
    rk3576_reset_devices(&s->rk3576);
    s->frame_active = false;
    if (s->last_frame) {                        /* (a new start's first frame
                                                   goes, whatever it is) */
        g_byte_array_set_size(s->last_frame, 0);
    }
    /* the boot ROM's USB download: BOOT0 low at the reset, or the boot mode
     * that asks for it (Linux's `reboot maskrom`) */
    s->in_maskrom = want != RK_OFF &&
                    (rk3576_brom_download(&s->rk3576) || s->maskrom_strap);
    s->dram_up = false;
    if (want == RK_OFF) {
        rk3576_power_lost(&s->rk3576);
    } else if (s->in_maskrom) {
        /* its boot ROM in its USB download mode, the strap read at the
         * reset: nothing starts until a computer sends something */
    } else if (s->falcon && !s->falcon_done) {  /* ... SPL in Falcon mode */
        s->falcon_done = true;                  /* (the download's: once) */
        rk3576_ddr_blob(&s->rk3576, MACHINE(s)->ram_size);
        entry = fo_falcon(s);
    } else if (s->uboot || s->falcon) {         /* the DDR blob, then SPL */
        s->in_maskrom = !fo_boot_rom(s);
        if (!s->in_maskrom) {
            rk3576_ddr_blob(&s->rk3576, MACHINE(s)->ram_size);
            entry = fo_spl(s);
        }
    } else {
        if (!s->rk_nimages) {
            fo_rk_save_images(s);               /* the first start: as loaded */
        } else {
            async_safe_run_on_cpu(CPU(&s->rk3576.cpu[0]), fo_rk_restore_work,
                                  RUN_ON_CPU_HOST_PTR(s));
        }
        /* (the DDR blob's words, which the device has at any boot and
         * Linux's DFI reads; the blob's ATAG is U-Boot's alone) */
        rk3576_ddr_words(&s->rk3576, MACHINE(s)->ram_size);
        entry = s->binfo.loader_start;
    }
    fo_rk_start(s, entry);
    if (running) {
        resume_all_vcpus();
    }
    rk_maskrom_set(&s->rk3576.maskrom, s->in_maskrom);
    flipper_one_usb_data(s);
    qemu_log("flipper-one: %" PRId64 " ms: the RK3576 %s\n",
             qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
             want == RK_OFF ? "is off" :
             s->in_maskrom ? "waits in its MaskROM: its USB download, USB0 "
                             "a device for the computer on the cable" :
             !entry ? "has nothing to start" :
             want == RK_ON ? "starts" : "starts again");
    fo_panel_rk3576(s->panel, s->rk_on);
}

static void fo_rk_power(FlipperOneState *s, int want)
{
    if (want == RK_OFF) {
        s->rk_lost = true;              /* (on again before the BH: a restart) */
    }
    s->rk_want = want;
    qemu_bh_schedule(s->rk_power_bh);
}

/* a machine reset: QEMU's direct boot has started the kernel's core; it
 * waits for its rail (the expanders are as reset: the rail off) */
static void flipper_one_rk3576_gate(void *opaque)
{
    FlipperOneState *s = opaque;

    s->rk_rail = s->rk_on = s->rk_lost = false;
    rk3576_power_lost(&s->rk3576);
    for (int i = 0; i < RK3576_NCPUS; i++) {
        fo_rk_cpu_off(&s->rk3576.cpu[i]);
    }
    fo_panel_rk3576(s->panel, false);
}

/*
 * Linux's PSCI calls that are the RK3576's alone (QEMU patch 0005): on the
 * device TF-A turns the SoC off or resets it, and the MCU's rail stays on;
 * here the board does, and the core that called stops, as PSCI has it. And
 * the SMC that TF-A answers besides PSCI: SCMI (rk3576_scmi.c).
 */
#define PSCI_SYSTEM_OFF         0x84000008u
#define PSCI_SYSTEM_RESET       0x84000009u
#define PSCI_SYSTEM_RESET2      0x84000012u
#define PSCI_64BIT              0x40000000u
#define PSCI_FEATURES           0x8400000au
#define SMCCC_VERSION           0x80000000u
#define SMCCC_ARCH_FEATURES     0x80000001u

static bool flipper_one_psci(ARMCPU *cpu, void *opaque)
{
    FlipperOneState *s = opaque;
    uint32_t fn;

    if (!is_a64(&cpu->env)) {
        return false;
    }
    fn = cpu->env.xregs[0];
    /* SMCCC 1.1, as TF-A has it (QEMU's PSCI does not): Linux calls its
     * firmware's other services through it, SCMI among them; no
     * ARCH_WORKAROUND (each would be an SMC at every exception entry) */
    if (fn == PSCI_FEATURES && cpu->env.xregs[1] == SMCCC_VERSION) {
        cpu->env.xregs[0] = 0;
        return true;
    }
    if (fn == SMCCC_VERSION) {
        cpu->env.xregs[0] = 0x10001;
        return true;
    }
    if (fn == SMCCC_ARCH_FEATURES) {
        cpu->env.xregs[0] = (uint64_t)-1;       /* NOT_SUPPORTED */
        return true;
    }
    if (fn == RK3576_SCMI_SMC) {                /* TF-A's SCMI server */
        rk_scmi_call(&s->rk3576.scmi);
        cpu->env.xregs[0] = 0;                  /* SMCCC: done */
        return true;
    }
    switch (fn & ~PSCI_64BIT) {
    case PSCI_SYSTEM_OFF:
        fo_rk_power(s, RK_OFF);
        break;
    case PSCI_SYSTEM_RESET:
    case PSCI_SYSTEM_RESET2:
        fo_rk_power(s, RK_RESTART);
        break;
    default:
        return false;
    }
    arm_set_cpu_off(arm_cpu_mp_affinity(cpu));  /* it stops now, as in PSCI */
    return true;
}

/* the Ethernet PHYs' INTB, low while asserted: GPIO1_C1 and GPIO1_C2 */
static void flipper_one_phy_int(void *opaque, int n, int level)
{
    FlipperOneState *s = opaque;

    rk3576_gpio_in(&s->rk3576, 1, 17 + n, !level);
}

/* the RK3576's CRU resets it (its TSADC's TSHUT): as TF-A's SYSTEM_RESET */
static void flipper_one_rk_cru_reset(void *opaque)
{
    fo_rk_power(opaque, RK_RESTART);
}

/* Rockusb's reset, as a usbplug does it (rk3576_maskrom.c): @op 3 into the
 * MaskROM (the boot mode, as Linux's `reboot maskrom` writes it), 2 off (as
 * TF-A's SYSTEM_OFF), the others a reset */
static void flipper_one_rockusb_reset(void *opaque, int op)
{
    FlipperOneState *s = opaque;

    if (op == 3) {
        rk3576_brom_download_ask(&s->rk3576);
    }
    fo_rk_power(s, op == 2 ? RK_OFF : RK_RESTART);
}

/* the RK3576's cores, with no kernel to start: reset, and off */
static void flipper_one_rk3576_reset(void *opaque)
{
    RK3576State *soc = opaque;

    for (int i = 0; i < RK3576_NCPUS; i++) {
        cpu_reset(CPU(&soc->cpu[i]));
    }
}

/*
 * The kernel's tree, booted directly: its /chosen gets a seed for the RNG
 * (from this PC, or -seed's), as U-Boot gives one on the device, so that
 * its entropy is there from the start. Not U-Boot's seed for KASLR: on
 * these cores (no E0PD) KASLR forces KPTI, which still costs a boot some
 * time, if far less since its flips keep QEMU's TLB (patch 0024; `run
 * --uboot` has it, as the device does). Its CPUs' power-down idle states
 * go (fo_fdt_idle_states). The images are kept as loaded, so each start
 * of this run has the same seed.
 */
static void flipper_one_modify_dtb(const struct arm_boot_info *info,
                                   void *fdt)
{
    FlipperOneState *s = container_of(info, FlipperOneState, binfo);
    uint8_t rng[32];
    int chosen;

    fo_fdt_idle_states(s, fdt);
    chosen = fdt_path_offset(fdt, "/chosen");
    if (chosen < 0 || qemu_guest_getrandom(rng, sizeof(rng), NULL)) {
        return;
    }
    fdt_setprop(fdt, chosen, "rng-seed", rng, sizeof(rng));
}

/*
 * The CPU, the RK3576, and its DRAM at 0x40000000 (-m: 4 GiB unless told,
 * or 8 or 16, the campaign's upgrades; the UFS's size is ufs-gb's).
 * A kernel (-kernel, -dtb, -initrd, -append) starts on it when the MCU
 * switches its rail on, as U-Boot would start it: at EL2, PSCI from QEMU
 * over SMC; or U-Boot from its microSD card (uboot=on); without either its
 * cores stay off.
 */
static void flipper_one_rk3576(FlipperOneState *s, MachineState *ms)
{
    object_initialize_child(OBJECT(ms), "rk3576", &s->rk3576, TYPE_RK3576);
    s->rk3576.uart4_chr = flipper_one_uart_link(s, 0);
    /* its UFS's own state (patch 0017): -drive if=none,id=ufsnv; the
     * Flipper One's 64 GB (or 128) in whole 4 MiB allocation units (patch
     * 0030) */
    s->rk3576.ufs_nvram = blk_by_name("ufsnv");
    s->rk3576.ufs_boot_enable = true;
    s->rk3576.ufs_capacity = (uint64_t)FO_UFS_AUS(s) * FO_UFS_AU;
    s->rk3576.ufs_factory = s->ufs_factory;
    s->rk3576.saradc_in = flipper_one_saradc;
    s->rk3576.saradc_in_opaque = s;
    qdev_prop_set_bit(DEVICE(&s->rk3576), "start-on",
                      ms->kernel_filename != NULL || s->uboot ||
                      s->falcon);
    /* its I2C2 is the main board's bus, the MCU's PIO I2C's too */
    object_property_set_link(OBJECT(&s->rk3576), "i2c2-bus",
                             OBJECT(s->main_bus.bus), &error_abort);
    sysbus_realize(SYS_BUS_DEVICE(&s->rk3576), &error_fatal);
    s->hdmi = s->panel->hdmi;                   /* (a monitor from the start) */
    rk3576_hdmi_plug(&s->rk3576, s->hdmi);
    memory_region_add_subregion(get_system_memory(), RK3576_DRAM_BASE,
                                ms->ram);
    /* its USB0's gadget pulls D+ up for the computer plugged in */
    s->rk3576.usb[0].pullup_fn = fo_usb_host_pullup;
    s->rk3576.usb[0].pullup_opaque = s->usb_host;
    s->rk3576.maskrom.pullup_fn = fo_usb_host_pullup;
    s->rk3576.maskrom.pullup_opaque = s->usb_host;
    s->rk3576.maskrom.run = fo_maskrom_run;
    s->rk3576.maskrom.run_opaque = s;
    s->rk3576.maskrom.reset = flipper_one_rockusb_reset;
    s->rk3576.maskrom.reset_opaque = s;
    /* the MCU on I2C0, its PMIC on I2C1, its real-time clock on I2C8 */
    s->link = (RkI2cTarget){
        .start = flipper_one_link_start, .write = flipper_one_link_write,
        .read = flipper_one_link_read, .nack = flipper_one_link_nack,
        .stop = flipper_one_link_stop, .opaque = s,
    };
    rk3576_i2c_target(&s->rk3576, 0, &s->link);
    rp2350_i2c_target_on_release(&s->mcu, 1, flipper_one_link_release, s);
    rk3576_i2c_arbiter(&s->rk3576, 2, flipper_one_main_bus_claim, s);
    /* a microSD card (-drive if=sd): its detect switch, GPIO0_A7, low; a
     * UHS-I card, as a real one's runs (SDR104 at 1.8 V), its I/O rail the
     * RK806's PLDO5 */
    {
        DriveInfo *di = drive_get(IF_SD, 0, 0);

        if (di) {
            DeviceState *card = qdev_new(TYPE_SD_CARD);

            qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(di),
                                    &error_fatal);
            qdev_prop_set_bit(card, "uhs", true);
            s->rk3576.sdmmc.io_mv = flipper_one_sd_io_mv;
            s->rk3576.sdmmc.io_opaque = s;
            qdev_realize_and_unref(card,
                                   BUS(dw_mshc_bus(&s->rk3576.sdmmc)),
                                   &error_fatal);
            rk3576_gpio_in(&s->rk3576, 0, 7, false);
            s->sd_blk = blk_by_legacy_dinfo(di);
        }
    }
    /*
     * The UFS, provisioned as the Flipper OS installer's scheme has it (as if
     * it had done it once: a factory-fresh one it would provision first),
     * LU 0-7 each on its own drive (-drive if=none,id=ufsN, the launcher's),
     * which the device sizes as its configuration has it: LU 0, the
     * system's, what the others leave; LU 1 and 2, boot LUs A and B
     * (enhanced1, 16 MiB), which the boot ROM loads from, bBootLunEn picking
     * one; LU 3, recovery (enhanced1, 128 MiB); the others disabled. Each
     * with its data protected against a power failure and thin
     * provisioning, as the scheme asks. Once the device keeps a
     * configuration (its nvram), that is what it has; one written to it
     * (as the installer does on a factory-fresh one) takes effect at its
     * next initialisation (patch 0030)
     */
    {
        const struct {
            const char *id;
            uint8_t boot, mem;
            uint32_t units;
        } lus[] = {
            { "ufs", 0, 0, FO_UFS_AUS(s) - 40 }, { "ufs1", 1, 3, 4 },
            { "ufs2", 2, 3, 4 }, { "ufs3", 0, 3, 32 }, { "ufs4" },
            { "ufs5" }, { "ufs6" }, { "ufs7" },
        };

        for (int i = 0; i < ARRAY_SIZE(lus); i++) {
            BlockBackend *blk = blk_by_name(lus[i].id);
            DeviceState *lu;

            if (!blk) {
                continue;
            }
            lu = qdev_new("ufs-lu");
            qdev_prop_set_drive_err(lu, "drive", blk, &error_fatal);
            qdev_prop_set_uint8(lu, "lun", i);
            qdev_prop_set_bit(lu, "enabled", lus[i].units != 0);
            qdev_prop_set_uint32(lu, "alloc-units", lus[i].units);
            qdev_prop_set_uint8(lu, "boot-lun-id", lus[i].boot);
            qdev_prop_set_uint8(lu, "memory-type", lus[i].mem);
            qdev_prop_set_uint8(lu, "data-reliability", 1);
            qdev_prop_set_uint8(lu, "provisioning-type", 2);    /* thin */
            qdev_realize_and_unref(lu, rk3576_ufs_bus(&s->rk3576),
                                   &error_fatal);
        }
    }
    /* the display link: SPI0's frames to the MCU */
    s->frame = g_byte_array_sized_new(FO_LCD_H * (FO_LCD_W + 2));
    fo_host_spi_init(&s->linux_frames, &s->mcu, flipper_one_frame_sent, s);
    rk_spi_set_out(&s->rk3576.spi0, flipper_one_spi0_out, s);
    s->rk3576.gpio_out = flipper_one_rk_gpio;
    s->rk3576.gpio_out_opaque = s;
    /*
     * The board's USB hub on USB1 (sl6341.c): its USB 2.0 hub on USB1's
     * USB 2 port ("1"), its SuperSpeed hub on the USB 3 one ("2"); the USB-A
     * and USB-C2 connectors on their ports 2 and 3. The MT7921 (its Wi-Fi
     * and Bluetooth), USB 3.0, on the SuperSpeed hub's port 1 ("2.1"). Its
     * PMU_EN is GPIO1_D5, which the device tree's rfkill-gpio "Onboard
     * WiFi+BT" drives (blocked by default): pulled down, the chip off until
     * Linux unblocks it. Its wake lines to the host, GPIO1_C6 (Bluetooth)
     * and C7 (Wi-Fi), low to wake, are pulled up: high
     */
    {
        BusState *usb1 = BUS(&s->rk3576.usb[1].xhci.xhci.bus);
        DeviceState *bt = qdev_new(TYPE_MT7921);

        for (int i = 0; i < 2; i++) {
            DeviceState *hub = qdev_new(TYPE_SL6341);

            qdev_prop_set_string(hub, "port", i ? "2" : "1");
            qdev_prop_set_bit(hub, "super", i);
            qdev_realize_and_unref(hub, usb1, &error_fatal);
            s->hub[i] = USB_DEVICE(hub);
            sl6341_on_plug(s->hub[i], flipper_one_hub_plug, s);
        }
        flipper_one_upper(s);           /* (its ports' VBUS as it is now) */
        qdev_prop_set_string(bt, "port", "2.1");
        /* (its access point's uplink: a -nic of model mt7921, if any) */
        qemu_configure_nic_device(bt, false, "mt7921");
        qdev_realize_and_unref(bt, usb1, &error_fatal);
        s->mt7921 = USB_DEVICE(bt);
        /* a 5G modem in the M.2 slot (Key B), its USB on the hub's port 4
         * (USB 3: the SuperSpeed hub's), its data a -nic of model rm520n,
         * if any */
        if (s->modem) {
            DeviceState *m = qdev_new(TYPE_RM520N);

            qdev_prop_set_string(m, "port", "2.4");
            qemu_configure_nic_device(m, false, "rm520n");
            qdev_realize_and_unref(m, usb1, &error_fatal);
            s->rm520n = USB_DEVICE(m);
        }
        /* a GPIO module, the LoRa module: an RP2350 of its own (its CPU
         * cluster 3), its firmware in its flash (-machine lora=FLASH), on
         * the GPIO header's USB 2.0 (the hub's port 1: "1.1"), powered by
         * the header's 5 V, which is its VBUS */
        if (s->lora) {
            DeviceState *mod;

            object_initialize_child(OBJECT(ms), "lora-mcu", &s->lora_mcu,
                                    TYPE_RP2350);
            mod = DEVICE(&s->lora_mcu);
            qdev_prop_set_string(mod, "bootrom", ms->firmware);
            qdev_prop_set_string(mod, "flash", s->lora);
            if (s->lora_otp) {
                qdev_prop_set_string(mod, "otp", s->lora_otp);
            }
            qdev_prop_set_uint32(mod, "cluster-id", 3);
            qdev_connect_clock_in(mod, "sysclk", s->mcu_clk);
            sysbus_realize(SYS_BUS_DEVICE(mod), &error_fatal);
            s->lora_usb = qdev_new(TYPE_FO_USB_DEV);
            qdev_prop_set_string(s->lora_usb, "port", "1.1");
            qdev_realize_and_unref(s->lora_usb, usb1, &error_fatal);
            s->lora_mcu.usb.pullup_fn = fo_usb_dev_pullup;
            s->lora_mcu.usb.pullup_opaque = s->lora_usb;
            fo_usb_dev_connect(s->lora_usb, &rp2350_usb_ops, &s->lora_mcu);
            rp2350_usb_vbus(&s->lora_mcu, true);
            /* no battery on the module (Meshtastic's Pico 2 build reads a
             * battery's divider on AIN0, GP26): 0 V there */
            s->lora_mcu.adc_mv[0] = 0;
            /* its radio, an SX1262 on SPI1, wired as Meshtastic's Pico 2
             * build wants it (Waveshare's SX1262 board): NSS GP3, BUSY
             * GP2, DIO1 GP20, NRESET GP15 (the radio's own pull-up; NSS
             * the board's); the air a chardev (-machine lora-air=ID) */
            s->lora_radio = qdev_new(TYPE_SX1262);
            if (s->lora_air) {
                Chardev *chr = qemu_chr_find(s->lora_air);

                if (!chr) {
                    error_report("flipper-one: lora-air: no chardev '%s'",
                                 s->lora_air);
                    exit(1);
                }
                qdev_prop_set_chr(s->lora_radio, "air", chr);
            }
            ssi_realize_and_unref(s->lora_radio,
                                  rp2350_spi_bus(&s->lora_mcu, 1),
                                  &error_fatal);
            s->lora_mcu.ext_pullup |= 1ull << 3 | 1ull << 15;
            rp2350_pin_listen(&s->lora_mcu, 3, lora_nss, s);
            rp2350_pin_listen(&s->lora_mcu, 15, lora_nreset, s);
            qdev_connect_gpio_out_named(s->lora_radio, "busy", 0,
                                        qemu_allocate_irq(lora_busy, s, 0));
            qdev_connect_gpio_out_named(s->lora_radio, "dio1", 0,
                                        qemu_allocate_irq(lora_dio1, s, 0));
        }
        rk3576_gpio_in(&s->rk3576, 1, 29, false);
        rk3576_gpio_in(&s->rk3576, 1, 22, true);
        rk3576_gpio_in(&s->rk3576, 1, 23, true);
        /* F0B1C2: the MT7921's 3.3 V off until Linux drives its enable (its
         * pull assumed down: the tree's pinctrl has none); F0B0C1's is on */
        s->wifi_3v3 = !s->c2;
        if (s->c2) {
            rk3576_gpio_in(&s->rk3576, 2, 13, false);
        }
        /* the M.2 slot's supply, power and reset, pulled down: the card off
         * until Linux drives them */
        rk3576_gpio_in(&s->rk3576, 0, 9, false);
        rk3576_gpio_in(&s->rk3576, 2, 11, false);
        rk3576_gpio_in(&s->rk3576, 3, 16, false);
    }
    s->rk3576.cru_reset = flipper_one_rk_cru_reset;
    s->rk3576.cru_reset_opaque = s;
    for (int i = 0; i < 2; i++) {
        qdev_connect_gpio_out_named(DEVICE(&s->rk3576.gmac[i]), "phy-int", 0,
                                    qemu_allocate_irq(flipper_one_phy_int,
                                                      s, i));
    }
    s->pmic = i2c_slave_create_simple(rk3576_i2c_bus(&s->rk3576, 1), "rk806",
                                      0x23);
    i2c_slave_create_simple(rk3576_i2c_bus(&s->rk3576, 8), "hym8563", 0x51);
    /* the audio codec on I2C6, on SAI2's I2S link: -global
     * nau8822.audiodev=ID for where its sound goes, -global
     * nau8822.mic=FILE.wav for what its internal microphone hears */
    {
        DeviceState *codec = qdev_new(TYPE_NAU8822);
        RkSaiState *sai = rk3576_sai(&s->rk3576, 2);

        s->codec = codec;

        qdev_prop_set_uint8(codec, "address", 0x1a);
        i2c_slave_realize_and_unref(I2C_SLAVE(codec),
                                    rk3576_i2c_bus(&s->rk3576, 6),
                                    &error_fatal);
        nau8822_link(codec, rk_sai_lrck, sai);
        rk_sai_set_sink(sai, nau8822_dac, codec);
        rk_sai_set_source(sai, nau8822_adc, codec);
        nau8822_micbias(codec, flipper_one_mic_bias, s);
    }
    if ((s->uboot != 0) + (ms->kernel_filename != NULL) +
        (s->falcon != NULL) > 1) {
        error_report("flipper-one: one of uboot=on, falcon=FILE, -kernel");
        exit(1);
    }
    if (!ms->kernel_filename && !s->uboot && !s->falcon) {
        qemu_register_reset(flipper_one_rk3576_reset, &s->rk3576);
        return;
    }
    /* the kernel's memory after the 2 MiB that are TF-A's (its SCMI shared
     * memory among them), as the loader gives it; with U-Boot, QEMU loads
     * nothing (SPL's part is fo_spl()) and gives its PSCI */
    s->binfo.ram_size = ms->ram_size - RK3576_TFA_SIZE;
    s->binfo.loader_start = RK3576_DRAM_BASE + RK3576_TFA_SIZE;
    s->binfo.board_id = -1;
    s->binfo.psci_conduit = QEMU_PSCI_CONDUIT_SMC;
    s->binfo.firmware_loaded = s->uboot || s->falcon;
    s->binfo.modify_dtb = flipper_one_modify_dtb;
    arm_load_kernel(&s->rk3576.cpu[0], ms, &s->binfo);
    /* (after arm_load_kernel's: reset handlers run in that order) */
    s->linux_boot = true;
    s->rk_power_bh = qemu_bh_new(fo_rk_power_bh, s);
    qemu_register_reset(flipper_one_rk3576_gate, s);
    for (int i = 0; i < RK3576_NCPUS; i++) {
        s->rk3576.cpu[i].psci_hook = flipper_one_psci;
        s->rk3576.cpu[i].psci_hook_opaque = s;
    }
}

static void flipper_one_init(MachineState *ms)
{
    FlipperOneState *s = FLIPPER_ONE(ms);
    DeviceState *mcu;
    I2CSlave *dev;

    s->c2 = !strcmp(s->rev ?: FO_REV_DEFAULT, "f0b1c2");
    if (!ms->firmware) {
        error_report("flipper-one: -bios FILE is the RP2350's boot ROM "
                     "(bootrom-combined.bin, 32 KiB)");
        exit(1);
    }
    {
        int ranks, row;
        bool row_3_4;

        if (!rk3576_ddr_geometry(ms->ram_size, &ranks, &row, &row_3_4)) {
            error_report("flipper-one: -m: the RK3576's LPDDR5: 4G, 8G or "
                         "16G as the Flipper One is sold (or another power "
                         "of two from 512M, or 3/4 of one)");
            exit(1);
        }
    }
    if (s->ufs_gb != 64 && s->ufs_gb != 128) {
        error_report("flipper-one: ufs-gb: 64, or 128 (the 16 GB model's)");
        exit(1);
    }
    /* the MCU's system clock: 150 MHz, as its firmware sets it */
    s->mcu_clk = clock_new(OBJECT(ms), "mcu-clk");
    clock_set_hz(s->mcu_clk, 150 * 1000 * 1000);

    object_initialize_child(OBJECT(ms), "mcu", &s->mcu, TYPE_RP2350);
    s->mcu.uart0_chr = flipper_one_uart_link(s, 1);
    mcu = DEVICE(&s->mcu);
    qdev_prop_set_string(mcu, "bootrom", ms->firmware);
    if (s->flash) {
        qdev_prop_set_string(mcu, "flash", s->flash);
    }
    if (s->otp) {
        qdev_prop_set_string(mcu, "otp", s->otp);
    }
    qdev_prop_set_bit(mcu, "bootsel", s->bootsel);
    qdev_connect_clock_in(mcu, "sysclk", s->mcu_clk);
    sysbus_realize(SYS_BUS_DEVICE(mcu), &error_fatal);

    /* the firmware's log UART: a PIO program's, on GPIO41 (F0B1C2: GPIO44)
     * at 1.5 Mbaud */
    if (s->log_id) {
        Chardev *chr = qemu_chr_find(s->log_id);

        if (!chr) {
            error_report("flipper-one: log: no chardev '%s'", s->log_id);
            exit(1);
        }
        qemu_chr_fe_init(&s->log, chr, &error_fatal);
        rp2350_pin_uart(&s->mcu, FO_LOG_TX(s), 1500000, &s->log);
    }

    /* the front panel: -global flipper-one-panel.link=CHARDEV for a window */
    s->panel = FLIPPER_ONE_PANEL(qdev_new(TYPE_FLIPPER_ONE_PANEL));
    object_property_add_child(OBJECT(ms), "panel", OBJECT(s->panel));
    qdev_realize_and_unref(DEVICE(s->panel), NULL, &error_fatal);
    s->panel->hdmi = s->hdmi_at_start;

    /* the RK3576's side of its link to the MCU, for a program until it is
     * emulated: -global flipper-one-host.link=CHARDEV (I2C1 at 0x69, CPU_INT
     * on GPIO35, F0B1C2's GPIO42) */
    s->host = FLIPPER_ONE_HOST(qdev_new(TYPE_FLIPPER_ONE_HOST));
    s->host->soc = &s->mcu;
    s->host->i2c = 1;
    s->host->addr = 0x69;
    object_property_add_child(OBJECT(ms), "host", OBJECT(s->host));
    qdev_realize_and_unref(DEVICE(s->host), NULL, &error_fatal);
    s->mcu.ext_pullup |= 1ull << FO_CPU_INT(s);
    rp2350_pin_listen(&s->mcu, FO_CPU_INT(s), flipper_one_cpu_int, s);

    /* the screen: its controller on HSTX, its backlight on GPIO6's PWM
     * (F0B1C2: GPIO13's); F0B1C2's Power LED on GPIO10, 24 and 35 */
    fo_jd9853_init(&s->display, &s->mcu, s->panel);
    s->mcu.adc_mv[7] = 0;                       /* the jack: empty */
    s->mcu.pwm_fn = flipper_one_pwm;
    rp2350_pin_listen(&s->mcu, FO_BL_PIN(s), flipper_one_backlight_pin, s);
    if (s->c2) {
        static const int led[3] = { C2_LED_RED, C2_LED_GREEN, C2_LED_BLUE };

        s->mcu.ext_pullup |= 1ull << C2_LED_RED;
        for (int i = 0; i < 3; i++) {
            rp2350_pin_listen(&s->mcu, led[i], flipper_one_power_led_pin, s);
        }
        rp2350_pin_listen(&s->mcu, C2_LED_BOOST, flipper_one_led_boost, s);
    }

    /* the control bus (I2C0, GPIO20/21): the buttons' expander at 0x20,
     * the screen's supply at 0x47 (not on F0B1C2), the touchpad's
     * controller at 0x56, the haptic driver at 0x5A */
    s->mcu.ext_pullup |= (1ull << 46) | (1ull << 9);
    if (!s->c2) {
        i2c_slave_create_simple(rp2350_i2c_bus(&s->mcu, 0), "tps62868x",
                                0x47);
    }
    s->haptic = i2c_slave_create_simple(rp2350_i2c_bus(&s->mcu, 0),
                                        "drv2605l", 0x5a);
    qdev_connect_gpio_out(DEVICE(s->haptic), 0,
                          qemu_allocate_irq(flipper_one_haptic, s, 0));
    rp2350_pin_listen(&s->mcu, 7, flipper_one_haptic_en, s);
    s->buttons = i2c_slave_create_simple(rp2350_i2c_bus(&s->mcu, 0),
                                         "pcal6416", 0x20);
    qdev_connect_gpio_out(DEVICE(s->buttons), 0,
                          qemu_allocate_irq(flipper_one_buttons_int, s, 0));
    fo_leds_init(&s->leds, &s->mcu, s->panel, s->c2);
    for (int chain = 0; chain < FO_LED_CHAINS; chain++) {
        qdev_connect_gpio_out_named(DEVICE(s->buttons), "pins", 15 - chain,
            qemu_allocate_irq(flipper_one_led_power, s, chain));
    }
    s->touchpad = i2c_slave_create_simple(rp2350_i2c_bus(&s->mcu, 0),
                                          "iqs7211e", 0x56);
    qdev_connect_gpio_out(DEVICE(s->touchpad), 0,
                          qemu_allocate_irq(flipper_one_touch_rdy, s, 0));
    s->panel->input = flipper_one_input;
    s->panel->input_opaque = s;
    s->mcu.pwm_opaque = s;

    /* the main bus (a PIO program's I2C on GPIO22/23): the main board's
     * expander at 0x20 (its INT on GPIO39; its pin 12 the Linux side's
     * rail), the USB-C port's PD PHY at 0x22 and port controller at 0x47,
     * the system rail's monitor at 0x45, the battery's gauge at 0x55, its
     * charger at 0x6B */
    fo_i2c_pins_init(&s->main_bus, &s->mcu, 22, 23, "main-i2c");
    s->mcu.ext_pullup |= (1ull << 39) | (1ull << 38) | (1ull << 43);
    s->main_expander = i2c_slave_create_simple(s->main_bus.bus, "pcal6416",
                                               0x20);
    qdev_connect_gpio_out(DEVICE(s->main_expander), 0,
                          qemu_allocate_irq(flipper_one_main_int, s, 0));
    qdev_connect_gpio_out_named(DEVICE(s->main_expander), "pins", 12,
                                qemu_allocate_irq(flipper_one_host_power, s,
                                                  0));
    qdev_connect_gpio_out_named(DEVICE(s->main_expander), "pins", 15,
                                qemu_allocate_irq(flipper_one_maskrom, s, 0));
    /* pins 0-7 are inputs, the board's faults, interrupts and power-goods,
     * open drain: pulled up. 8-15 are enables (the rails, the USB mux,
     * MASKROM_EN): pulled down, so that they are off while the expander's
     * pins are inputs. The firmware's init reads them back and keeps what
     * it finds: across an MCU restart the levels the expander still drives
     * (Linux runs on); from a cold start, nothing on */
    s->main_inputs = s->c2 ? C2_MAIN_INPUTS : MAIN_INPUTS;
    if (!s->bootsel) {
        pcal6416_preset(s->main_expander, s->main_inputs,
                        MAIN_HOST_ON | (s->c2 ? C2_NMUX_EN : 0));
    }
    s->battery.load_ma = 40;
    bq28z620_attach(i2c_slave_create_simple(s->main_bus.bus, "bq28z620",
                                            0x55), &s->battery);
    s->charger = i2c_slave_new("bq2579x", 0x6b);
    qdev_prop_set_bit(DEVICE(s->charger), "bq25798", s->c2);
    i2c_slave_realize_and_unref(s->charger, s->main_bus.bus, &error_fatal);
    bq2579x_attach(s->charger, &s->battery);
    bq2579x_on_supply(s->charger, flipper_one_supply, s);
    s->power_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, flipper_one_power_back,
                                  s);
    qdev_connect_gpio_out(DEVICE(s->charger), 0,
                          qemu_allocate_irq(flipper_one_main_input, s, 2));
    dev = i2c_slave_new("ina219", 0x45);        /* (its shunt: 4 or 10 mΩ) */
    qdev_prop_set_uint32(DEVICE(dev), "shunt-uohm", s->c2 ? 10000 : 4000);
    i2c_slave_realize_and_unref(dev, s->main_bus.bus, &error_fatal);
    ina219_attach(dev, &s->battery);
    for (int i = 0; i < 5; i++) {
        static const uint8_t addr[5] = { 0x40, 0x41, 0x43, 0x44, 0x46 };
        int rail[4];
        uint32_t shunt[4];

        for (int c = 0; c < 4; c++) {
            rail[c] = 4 * i + c;
            shunt[c] = fo_rails[4 * i + c].shunt_uohm;
        }
        ina4230_attach(i2c_slave_create_simple(s->main_bus.bus, "ina4230",
                                               addr[i]),
                       flipper_one_rail, s, rail, shunt);
    }
    s->usb_pd = i2c_slave_create_simple(s->main_bus.bus, "fusb302", 0x22);
    if (s->c2) {
        s->mcu.ext_pullup |= 1ull << C2_PD_INT;
    }
    qdev_connect_gpio_out(DEVICE(s->usb_pd), 0,
                          qemu_allocate_irq(flipper_one_pd_int, s, 0));
    s->pd = fo_pd_charger_new(s->usb_pd, flipper_one_vbus,
                              flipper_one_pd_report, s);
    s->usb_mux = i2c_slave_create_simple(s->main_bus.bus, "hd3ss3220", 0x47);
    qdev_connect_gpio_out_named(DEVICE(s->usb_mux), "int", 0,
                                qemu_allocate_irq(flipper_one_mux_int, s, 0));
    qdev_connect_gpio_out_named(DEVICE(s->usb_mux), "id", 0,
                                qemu_allocate_irq(flipper_one_mux_id, s, 0));
    /* the upper ports' power (flipper_one_upper): P1_2, P1_3, and on
     * F0B1C2 P0_7 low */
    qdev_connect_gpio_out_named(DEVICE(s->main_expander), "pins", 10,
                                qemu_allocate_irq(flipper_one_usba_en, s, 0));
    qdev_connect_gpio_out_named(DEVICE(s->main_expander), "pins", 11,
                                qemu_allocate_irq(flipper_one_dev5v, s, 0));
    if (s->c2) {
        qdev_connect_gpio_out_named(DEVICE(s->main_expander), "low", 7,
                                    qemu_allocate_irq(flipper_one_nmux, s,
                                                      0));
    }
    fo_battery_start(&s->battery);

    /* the USB-C port's USB 2: the mux (the main expander's pin 8), and the
     * computer at the cable's end: -global flipper-one-usb-host.cdc=CHARDEV
     * for the CDC serial port it finds */
    qdev_connect_gpio_out_named(DEVICE(s->main_expander), "pins", 8,
                                qemu_allocate_irq(flipper_one_usb20_sel, s,
                                                  0));
    s->usb_host = qdev_new(TYPE_FO_USB_HOST);
    object_property_add_child(OBJECT(ms), "usb-host", OBJECT(s->usb_host));
    qdev_realize_and_unref(s->usb_host, NULL, &error_fatal);
    s->mcu.usb.pullup_fn = fo_usb_host_pullup;
    s->mcu.usb.pullup_opaque = s->usb_host;
    s->expander_reset[0] = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        flipper_one_buttons_reset, s);
    s->expander_reset[1] = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        flipper_one_main_reset, s);
    rp2350_pin_listen(&s->mcu, 43, flipper_one_expander_reset, s);
    rp2350_pin_listen(&s->mcu, 38, flipper_one_expander_reset, s);

    flipper_one_rk3576(s, ms);
}

static char *flipper_one_get_flash(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->flash);
}

static void flipper_one_set_flash(Object *obj, const char *value, Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->flash);
    s->flash = g_strdup(value);
}

static char *flipper_one_get_otp(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->otp);
}

static void flipper_one_set_otp(Object *obj, const char *value, Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->otp);
    s->otp = g_strdup(value);
}

static char *flipper_one_get_log(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->log_id);
}

static void flipper_one_set_log(Object *obj, const char *value, Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->log_id);
    s->log_id = g_strdup(value);
}

static void flipper_one_get_battery(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    int32_t value = fo_battery_percent(&FLIPPER_ONE(obj)->battery);

    visit_type_int32(v, name, &value, errp);
}

static void flipper_one_set_battery(Object *obj, Visitor *v, const char *name,
                                    void *opaque, Error **errp)
{
    int32_t value;

    if (!visit_type_int32(v, name, &value, errp)) {
        return;
    }
    if (value < 0 || value > 100) {
        error_setg(errp, "battery: a charge from 0 to 100 (%%)");
        return;
    }
    fo_battery_set_percent(&FLIPPER_ONE(obj)->battery, value);
}

static void flipper_one_instance_init(Object *obj)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    s->battery.design_mah = 3100;               /* (the device tree's) */
    s->ambient_dc = 250;                        /* 25 °C */
    s->battery.temp_dk = 2982;
    fo_battery_set_percent(&s->battery, 80);
    s->ufs_gb = 64;
}

static void flipper_one_get_ufs_gb(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &FLIPPER_ONE(obj)->ufs_gb, errp);
}

static void flipper_one_set_ufs_gb(Object *obj, Visitor *v, const char *name,
                                   void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &FLIPPER_ONE(obj)->ufs_gb, errp);
}

static bool flipper_one_get_bootsel(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->bootsel;
}

static void flipper_one_set_bootsel(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->bootsel = value;
}

static bool flipper_one_get_hdmi(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->hdmi_at_start;
}

static void flipper_one_set_hdmi(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->hdmi_at_start = value;
}

static bool flipper_one_get_ufs_factory(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->ufs_factory;
}

static void flipper_one_set_ufs_factory(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->ufs_factory = value;
}

static char *flipper_one_get_lora_otp(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->lora_otp);
}

static void flipper_one_set_lora_otp(Object *obj, const char *value,
                                     Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->lora_otp);
    s->lora_otp = g_strdup(value);
}

static char *flipper_one_get_lora_air(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->lora_air);
}

static void flipper_one_set_lora_air(Object *obj, const char *value,
                                     Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->lora_air);
    s->lora_air = g_strdup(value);
}

static char *flipper_one_get_lora(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->lora);
}

static void flipper_one_set_lora(Object *obj, const char *value, Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->lora);
    s->lora = g_strdup(value);
}

static bool flipper_one_get_modem(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->modem;
}

static void flipper_one_set_modem(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->modem = value;
}

static bool flipper_one_get_deep_idle(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->deep_idle;
}

static void flipper_one_set_deep_idle(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->deep_idle = value;
}

static bool flipper_one_get_uboot(Object *obj, Error **errp)
{
    return FLIPPER_ONE(obj)->uboot;
}

static void flipper_one_set_uboot(Object *obj, bool value, Error **errp)
{
    FLIPPER_ONE(obj)->uboot = value;
}

static char *flipper_one_get_falcon(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->falcon);
}

static void flipper_one_set_falcon(Object *obj, const char *value,
                                   Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    g_free(s->falcon);
    s->falcon = *value ? g_strdup(value) : NULL;
}

static char *flipper_one_get_rev(Object *obj, Error **errp)
{
    return g_strdup(FLIPPER_ONE(obj)->rev ?: FO_REV_DEFAULT);
}

static void flipper_one_set_rev(Object *obj, const char *value, Error **errp)
{
    FlipperOneState *s = FLIPPER_ONE(obj);

    if (strcmp(value, "f0b0c1") && strcmp(value, "f0b1c2")) {
        error_setg(errp, "rev: f0b0c1 or f0b1c2");
        return;
    }
    g_free(s->rev);
    s->rev = g_strdup(value);
}

static void flipper_one_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Flipper One: its MCU (a Raspberry Pi RP2350B) and its CPU "
               "(a Rockchip RK3576)";
    mc->init = flipper_one_init;
    mc->default_ram_size = 4 * GiB;             /* the RK3576's DRAM: 4 GB,
                                                   or 8 or 16 as upgrades */
    mc->default_ram_id = "flipper-one.dram";
    /* the RP2350's two cores and the RK3576's eight, and a module's RP2350's
     * two (-machine lora=...): TCG makes room for as many threads as this
     * says, and the cores it has are the board's */
    mc->default_cpus = 2 + RK3576_NCPUS + 2;
    mc->min_cpus = 2 + RK3576_NCPUS;
    mc->max_cpus = 2 + RK3576_NCPUS + 2;
    object_class_property_add_str(oc, "lora", flipper_one_get_lora,
                                  flipper_one_set_lora);
    object_class_property_set_description(oc, "lora",
        "A LoRa module on the GPIO header: its RP2350's flash image (its "
        "firmware, and what the firmware keeps there)");
    object_class_property_add_str(oc, "lora-otp", flipper_one_get_lora_otp,
                                  flipper_one_set_lora_otp);
    object_class_property_set_description(oc, "lora-otp",
        "The LoRa module's RP2350's OTP image (its IDs: the chip's own from "
        "the first run)");
    object_class_property_add_str(oc, "lora-air", flipper_one_get_lora_air,
                                  flipper_one_set_lora_air);
    object_class_property_set_description(oc, "lora-air",
        "The LoRa module's air: a chardev's id (scripts/lora_air.py at its "
        "other end)");
    object_class_property_add_str(oc, "flash", flipper_one_get_flash,
                                  flipper_one_set_flash);
    object_class_property_set_description(oc, "flash",
        "The image of the MCU's 16 MiB QSPI flash (raw; scripts/uf2.py "
        "writes one from a recovery .uf2)");
    object_class_property_add_str(oc, "otp", flipper_one_get_otp,
                                  flipper_one_set_otp);
    object_class_property_set_description(oc, "otp",
        "The image of the MCU's OTP (its 4096 rows, raw, 16 KiB), which a "
        "blank one becomes as the chip leaves the factory: its IDs");
    object_class_property_add_str(oc, "log", flipper_one_get_log,
                                  flipper_one_set_log);
    object_class_property_set_description(oc, "log",
        "Chardev id that gets the MCU firmware's log (its log UART, a PIO "
        "program on GPIO41 at 1.5 Mbaud)");
    object_class_property_add_bool(oc, "bootsel", flipper_one_get_bootsel,
                                   flipper_one_set_bootsel);
    object_class_property_set_description(oc, "bootsel",
        "Start with the RP2350's BOOTSEL held (and let it go after): its "
        "boot ROM's USB mode");
    object_class_property_add(oc, "battery", "int", flipper_one_get_battery,
                              flipper_one_set_battery, NULL, NULL);
    object_class_property_set_description(oc, "battery",
        "The battery's charge at the start, 0 to 100 (%); 80 unless told");
    object_class_property_add_bool(oc, "uboot", flipper_one_get_uboot,
                                   flipper_one_set_uboot);
    object_class_property_set_description(oc, "uboot",
        "Start the RK3576 at U-Boot proper from its microSD card, as SPL "
        "loads it from u-boot.itb (sector 16384), the machine in TF-A's "
        "place and the DDR blob's (in -kernel's stead)");
    object_class_property_add_str(oc, "falcon", flipper_one_get_falcon,
                                  flipper_one_set_falcon);
    object_class_property_set_description(oc, "falcon",
        "Start the RK3576 at a FIT for SPL's Falcon mode, as the Flipper OS "
        "installer is: its kernel, ramdisk and device tree, as SPL and TF-A "
        "would");
    object_class_property_add_str(oc, "rev", flipper_one_get_rev,
                                  flipper_one_set_rev);
    object_class_property_set_description(oc, "rev",
        "The board's revision, as its device trees name it (f0b1c2 unless "
        "told, or f0b0c1): the configuration of u-boot.itb that SPL takes");
    object_class_property_add_bool(oc, "deep-idle", flipper_one_get_deep_idle,
                                   flipper_one_set_deep_idle);
    object_class_property_set_description(oc, "deep-idle",
        "Keep the CPUs' power-down idle states (cpu-sleep) in the kernel's "
        "tree, in a direct boot or SPL's Falcon mode: the device's tree as "
        "it is. QEMU's PSCI runs them as a WFI; without them Linux idles "
        "with WFI, and spares itself their way in and out");
    object_class_property_add_bool(oc, "ufs-factory",
                                   flipper_one_get_ufs_factory,
                                   flipper_one_set_ufs_factory);
    object_class_property_set_description(oc, "ufs-factory",
        "Its UFS as its maker ships it, until it is provisioned: one LU, all "
        "of it, its boot feature off (the device's own state decides once it "
        "has one: a new device's)");
    object_class_property_add(oc, "ufs-gb", "uint32", flipper_one_get_ufs_gb,
                              flipper_one_set_ufs_gb, NULL, NULL);
    object_class_property_set_description(oc, "ufs-gb",
        "Its UFS's size in GB: 64 unless told, or 128, as the model with "
        "16 GB of DRAM has it (-m 16G)");
    object_class_property_add_bool(oc, "modem", flipper_one_get_modem,
                                   flipper_one_set_modem);
    object_class_property_set_description(oc, "modem",
        "A 5G modem in the M.2 slot: a Quectel RM520N-GL, its QMI interface "
        "on the board's hub (port 4), on while Linux holds the slot's power "
        "and reset lines released; its data through a -nic of model rm520n");
    object_class_property_add_bool(oc, "hdmi", flipper_one_get_hdmi,
                                   flipper_one_set_hdmi);
    object_class_property_set_description(oc, "hdmi",
        "A monitor in the HDMI port from the start (the panel link's "
        "\"hdmi 1|0\" plugs one in and out); its picture, the VOP's video "
        "port 0, is QEMU's first graphic console");
}

static const TypeInfo flipper_one_types[] = {
    {
        .name = TYPE_FLIPPER_ONE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(FlipperOneState),
        .instance_init = flipper_one_instance_init,
        .class_init = flipper_one_class_init,
        .interfaces = aarch64_machine_interfaces,
    },
};
DEFINE_TYPES(flipper_one_types)
