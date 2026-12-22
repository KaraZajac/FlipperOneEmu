/*
 * The RP2350's system blocks, and the register blocks they are made of
 *
 *   RESETS    a peripheral is out of reset as soon as it is let go
 *   ROSC      the ring oscillator: running and stable; its random bit
 *   TRNG      its entropy registers always hold fresh random words (QEMU's
 *             guest random source: -seed makes them repeat)
 *   SHA256    the accelerator: SHA-256 a 64-byte block at a time, as the
 *             words come, with its byte swap of what is written (the SUM
 *             registers are the hash's words as they are: the boot ROM and
 *             the SDK swap them themselves)
 *   POWMAN    registers that want the password 0x5afe in their top half
 *             (scratch and boot registers aside); a power-on reset
 *   TICKS     its six tick generators (the cores', TIMER0's and 1's, the
 *             watchdog's, RISC-V's), stopped from a reset; ENABLE starts
 *             one, RUNNING says so. Each ticks every 1 µs, what the boot
 *             ROM and the SDK set CYCLES for (clk_ref's MHz): CYCLES is
 *             kept, not acted on. The timers and the watchdog count only
 *             while their tick runs
 *   WATCHDOG  LOAD a count of 1 µs ticks (the SDK's and the boot ROM's
 *             tick); with ENABLE, its tick running, it runs down (CTRL's
 *             TIME; held while it does not), and at 0 the
 *             chip resets, as TRIGGER resets it at once: keeping the
 *             watchdog's scratch registers and POWMAN's boot ones (where
 *             the boot ROM and the firmware leave the next start's kind: a
 *             reboot into BOOTSEL, a flash update), REASON TIMER or FORCE,
 *             POWMAN's HAD_POR clear. Its debug pauses are QEMU's own: the
 *             virtual clock stands still while gdb has the machine
 *
 * Copyright (c) 2026, Kara Zajac
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "qemu/osdep.h"
#include "system/runstate.h"
#include "qemu/bswap.h"
#include "qemu/guest-random.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include <zlib.h>
#include "rp2350.h"

/* ------------------------------------------------------ register blocks */

static uint32_t rp2_block_get(RP2Block *b, hwaddr reg)
{
    if (b->read) {
        return b->read(b, reg);
    }
    return reg < RP2_REGS * 4 ? b->regs[reg / 4] : 0;
}

static uint64_t rp2_block_read(void *opaque, hwaddr addr, unsigned size)
{
    RP2Block *b = opaque;
    uint32_t v = rp2_block_get(b, addr & 0xffc);

    return extract32(v, (addr & 3) * 8, size * 8);
}

static void rp2_block_write(void *opaque, hwaddr addr, uint64_t value,
                            unsigned size)
{
    RP2Block *b = opaque;
    hwaddr reg = addr & 0xffc;
    uint32_t v = value;

    if (b->raw && !(addr >> 12) && b->raw(b, addr, value, size)) {
        return;
    }
    if (size == 1) {
        v = (v & 0xff) * 0x01010101u;
    } else if (size == 2) {
        v = (v & 0xffff) * 0x00010001u;
    }
    switch (addr >> 12) {
    case 1:
        v ^= rp2_block_get(b, reg);
        break;
    case 2:
        v |= rp2_block_get(b, reg);
        break;
    case 3:
        v = rp2_block_get(b, reg) & ~v;
        break;
    }
    if (b->write) {
        b->write(b, reg, v);
    } else if (reg < RP2_REGS * 4) {
        b->regs[reg / 4] = v;
    }
}

static const MemoryRegionOps rp2_block_ops = {
    .read = rp2_block_read,
    .write = rp2_block_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

void rp2_block_init(RP2350State *s, RP2Block *b, const char *name,
                    hwaddr base, RP2ReadFn *read, RP2WriteFn *write)
{
    b->soc = s;
    b->read = read;
    b->write = write;
    memory_region_init_io(&b->mr, OBJECT(s), &rp2_block_ops, b, name,
                          0x4000);
    /*
     * All of the SoC's blocks are one QEMU device, whose re-entrancy guard
     * would refuse the DMA (its register write starting a transfer) the
     * block it writes to: as on the chip, a block may be reached from
     * another's access.
     */
    b->mr.disable_reentrancy_guard = true;
    memory_region_add_subregion(&s->bus, base, &b->mr);
}

#define RS(b) ((b)->soc)

/* ---------------------------------------------------------------- RESETS */

#define RESETS_ALL 0x1fffffffu

static uint32_t resets_read(RP2Block *b, hwaddr reg)
{
    switch (reg) {
    case 0x8:                                       /* RESET_DONE */
        return ~b->regs[0] & RESETS_ALL;
    default:
        return reg < 0x8 ? b->regs[reg / 4] : 0;
    }
}

static void resets_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    switch (reg) {
    case 0x0:                                       /* RESET */
    case 0x4:                                       /* WDSEL */
        b->regs[reg / 4] = value & RESETS_ALL;
        break;
    }
}

/* ------------------------------------------------------------------ ROSC */

static uint32_t rosc_read(RP2Block *b, hwaddr reg)
{
    uint8_t bit;

    switch (reg) {
    case 0x1c:                                      /* STATUS */
        return 0x80000000u | 0x10000 | 0x1000;      /* stable, running */
    case 0x20:                                      /* RANDOMBIT */
        qemu_guest_getrandom_nofail(&bit, 1);
        return bit & 1;
    case 0x24:                                      /* COUNT: done */
        return 0;
    default:
        return reg < 0x28 ? b->regs[reg / 4] : 0;
    }
}

/* ------------------------------------------------------------ ACCESSCTRL */

/*
 * Who may reach each bus endpoint: a register an endpoint (ROM, XIP, the
 * SRAMs, then each peripheral), its bits NSU, NSP, SU, SP, CORE0, CORE1,
 * DMA, DBG. Written with 0xacce in the upper half, else not at all; the
 * memories start open to all, the peripherals to Secure code only. What
 * they say is kept and read back (the boot ROM grants its NonSecure USB
 * boot the USB controller, and checks the grant before it lets that code
 * hand it a buffer in the USB controller's RAM); the bus does not filter
 * by them (the IDAU exempts the peripherals).
 */
#define ACCESSCTRL_FIRST    0x14            /* ROM */
#define ACCESSCTRL_MEMORIES 0x40            /* ... XIP_MAIN, SRAM0-9 */
#define ACCESSCTRL_LAST     0xe8            /* XIP_AUX */

static void accessctrl_reset_values(RP2Block *b)
{
    memset(b->regs, 0, sizeof(b->regs));
    for (hwaddr r = ACCESSCTRL_FIRST; r <= ACCESSCTRL_LAST; r += 4) {
        b->regs[r / 4] = r <= ACCESSCTRL_MEMORIES ? 0xff : 0xfc;
    }
}

static void accessctrl_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    if ((value >> 16) != 0xacce) {
        return;                                     /* no password: ignored */
    }
    if (reg == 0x08) {                              /* CFGRESET */
        if (value & 1) {
            accessctrl_reset_values(b);
        }
    } else if (reg == 0x0c || reg == 0x10) {        /* GPIO_NSMASK0/1 */
        b->regs[reg / 4] = value;                   /* (all 32 bits) */
    } else if (reg < RP2_REGS * 4) {
        b->regs[reg / 4] = value & 0xffff;
    }
}

/* ------------------------------------------------------------------- OTP */

/*
 * OTP's registers: the 64 pages' software locks (SW_LOCKn: SEC in bits 1:0,
 * NSEC in 3:2; a write is ORed in, a lock only tightens), each from its
 * page's lock row at reset, which the boot ROM tightens from the OTP's page
 * settings and reads back before its USB boot. The rest keep what is
 * written.
 *
 * The OTP itself: 4096 rows of 24 bits, the device's own (the "otp" file:
 * each row's raw value, 32-bit little-endian), read through its four
 * windows (OTP_DATA_*): ECC reads (a row's 16 data bits, at 2 bytes a row;
 * its bit-repair-by-polarity bits both set: the row inverted) and raw ones
 * (its 24 bits, at 4 bytes a row), each also guarded. A blank one is
 * manufactured when the device first starts, as the factory leaves a
 * chip: CHIPID0-3 (its public 64-bit ID, which the boot ROM's
 * get_sys_info and BOOTSEL's USB serial number give) and RANDID0-7
 * random, NUM_GPIOS (48: the QFN80's), INFO_CRC0/1 over them, each with
 * its ECC (the boot ROM's Hamming code). Its oscillators' calibrations
 * are left blank.
 *
 * Programming, as the boot ROM's otp_access does it (raw, its ECC its
 * own), through SBPI: an instruction (SBPI_INSTR, EXEC) writes or reads a
 * byte of a target's registers (the DAP's: the row in CQ0-1, its 24 bits
 * in DR0, DR1 and ECC; the PMC's: CTRL_STATUS, never busy) or gives the PMC
 * a command; START programs the row, its bits ORed in (a fuse is only
 * ever set), and the image keeps it. Each instruction is done at once
 * (SBPI_STATUS: INSTR_DONE, cleared by writing 1s).
 */
#define OTP_ROWS            4096

/* a row's 22 bits from its 16 data bits: the boot ROM's ECC */
static uint32_t otp_ecc(uint16_t x)
{
    static const uint32_t parity[6] = {
        0x0ad5b, 0x0366d, 0x0c78e, 0x007f0, 0x0f800, 0x1fffff,
    };
    uint32_t p = x;

    for (int i = 0; i < 6; i++) {
        p |= (ctpop32(p & parity[i]) & 1) << (16 + i);
    }
    return p;
}

static uint16_t otp_row_data(RP2350State *s, int row)
{
    uint32_t r = s->otp_rows[row % OTP_ROWS] & 0xffffff;

    return (r >> 22) == 3 ? ~r : r;             /* (BRP: inverted) */
}

static uint64_t otp_data_read(void *opaque, hwaddr addr, unsigned size)
{
    RP2350State *s = opaque;
    uint64_t v = 0;

    for (unsigned i = 0; i < size; i++) {
        hwaddr a = (addr + i) & 0x3fff;
        uint8_t byte;

        if (!(((addr + i) >> 14) & 1)) {        /* ECC: 2 bytes a row */
            byte = a < 2 * OTP_ROWS ? otp_row_data(s, a / 2) >> (a & 1) * 8
                                    : 0;
        } else {                                /* raw: 4 bytes a row */
            byte = (s->otp_rows[a / 4] & 0xffffff) >> (a & 3) * 8;
        }
        v |= (uint64_t)byte << (i * 8);
    }
    return v;
}

static void otp_data_write(void *opaque, hwaddr addr, uint64_t value,
                           unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "rp2350: OTP data written at 0x%04x: "
                  "it is programmed through SBPI\n", (unsigned)addr);
}

static const MemoryRegionOps otp_data_ops = {
    .read = otp_data_read,
    .write = otp_data_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

/* as a chip leaves the factory: its IDs, its GPIOs, their CRC */
static void otp_manufacture(RP2350State *s)
{
    uint16_t info[0x36] = { 0 };
    uint8_t bytes[sizeof(info)];
    uint32_t crc;

    qemu_guest_getrandom_nofail(info, 12 * sizeof(info[0]));  /* CHIPID,
                                                                 RANDID */
    info[0x18] = 48;                            /* NUM_GPIOS: the QFN80 */
    for (int r = 0; r < 0x36; r++) {            /* (rows 0-0x35, as the */
        stw_le_p(bytes + 2 * r, info[r]);       /* ECC window has them) */
    }
    crc = crc32(0, bytes, sizeof(bytes));
    for (int r = 0; r < 0x36; r++) {
        s->otp_rows[r] = info[r] ? otp_ecc(info[r]) : 0;
    }
    s->otp_rows[0x36] = otp_ecc(crc & 0xffff);  /* INFO_CRC0, 1 */
    s->otp_rows[0x37] = otp_ecc(crc >> 16);
}

bool rp2350_otp_realize(RP2350State *s, Error **errp)
{
    uint8_t buf[OTP_ROWS * 4];
    bool blank = true;

    memset(s->otp_rows, 0, sizeof(s->otp_rows));
    s->otp_fd = -1;
    if (s->otp_path) {
        ssize_t n;

        s->otp_fd = open(s->otp_path, O_RDWR);
        if (s->otp_fd < 0) {
            error_setg_errno(errp, errno, "rp2350: otp %s", s->otp_path);
            return false;
        }
        memset(buf, 0, sizeof(buf));
        n = pread(s->otp_fd, buf, sizeof(buf), 0);
        if (n < 0) {
            error_setg_errno(errp, errno, "rp2350: otp %s", s->otp_path);
            return false;
        }
        for (int r = 0; r < OTP_ROWS; r++) {
            s->otp_rows[r] = ldl_le_p(buf + 4 * r) & 0xffffff;
        }
    }
    for (int r = 0; r < 4; r++) {
        blank &= !s->otp_rows[r];               /* (CHIPID: none yet) */
    }
    if (blank) {
        otp_manufacture(s);
        for (int r = 0; r < OTP_ROWS; r++) {
            stl_le_p(buf + 4 * r, s->otp_rows[r]);
        }
        if (s->otp_fd >= 0 &&
            pwrite(s->otp_fd, buf, sizeof(buf), 0) != sizeof(buf)) {
            warn_report("rp2350: otp %s: not written", s->otp_path);
        }
    }
    memory_region_init_io(&s->otp_data, OBJECT(s), &otp_data_ops, s,
                          "rp2350.otp_data", 0x10000);
    memory_region_add_subregion(&s->bus, 0x40130000, &s->otp_data);
    return true;
}
#define OTP_TARGET_DAP      0x02
#define OTP_TARGET_PMC      0x3a
#define SBPI_INSTR_DONE     0x10
#define SBPI_RDATA_VLD      0x01

static void otp_row_save(RP2350State *s, int row)
{
    uint8_t b[4];

    stl_le_p(b, s->otp_rows[row]);
    if (s->otp_fd >= 0 && pwrite(s->otp_fd, b, 4, row * 4) != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "rp2350: OTP row 0x%03x not kept\n",
                      row);
    }
}

/* an SBPI instruction, done at once */
static void otp_sbpi(RP2350State *s, uint32_t instr)
{
    uint8_t target = instr >> 16, cmd = instr >> 8, wdata = instr;
    bool wr = instr & (1u << 29), payload = instr & (1u << 28);
    uint8_t *regs = target == OTP_TARGET_DAP ? s->otp_dap :
                    target == OTP_TARGET_PMC ? s->otp_pmc : NULL;
    uint32_t *status = &s->otp.regs[0x124 / 4];

    if (regs && payload && wr && (cmd & 0xc0) == 0xc0) {   /* a write */
        regs[cmd & 0x3f] = wdata;
    } else if (regs && payload && !wr && (cmd & 0xc0) == 0x80) {
        s->otp.regs[0x114 / 4] =                            /* a read */
            target == OTP_TARGET_PMC && (cmd & 0x3f) == 0x3f ? 0
                                                    : regs[cmd & 0x3f];
        *status |= SBPI_RDATA_VLD;
    } else if (target == OTP_TARGET_PMC && !payload && cmd == 0x01) {
        uint32_t row = s->otp_dap[0x3c] | (s->otp_dap[0x3d] & 0x0f) << 8;
        uint32_t data = s->otp_dap[0x00] | s->otp_dap[0x01] << 8 |
                        s->otp_dap[0x20] << 16;

        s->otp_rows[row] |= data;                   /* START: programmed */
        otp_row_save(s, row);
    }
    *status |= SBPI_INSTR_DONE;
}

static void otp_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    if (reg < 0x100) {
        b->regs[reg / 4] |= value & 0xf;            /* SW_LOCK0 ... 63 */
    } else if (reg == 0x100) {                      /* SBPI_INSTR */
        b->regs[reg / 4] = value & ~(1u << 30);
        if (value & (1u << 30)) {                   /* EXEC */
            otp_sbpi(b->soc, value);
        }
    } else if (reg == 0x124) {                      /* SBPI_STATUS: W1C */
        b->regs[reg / 4] &= ~value;
    } else if (reg < RP2_REGS * 4) {
        b->regs[reg / 4] = value;
    }
}

/* ------------------------------------------------------------------ TRNG */

static uint32_t trng_read(RP2Block *b, hwaddr reg)
{
    uint32_t v;

    switch (reg) {
    case 0x104:                                     /* RNG_ISR */
    case 0x110:                                     /* TRNG_VALID */
        return 1;                                   /* EHR_VALID */
    case 0x114 ... 0x128:                           /* EHR_DATA0..5 */
        qemu_guest_getrandom_nofail(&v, sizeof(v));
        return v;
    case 0x1b8:                                     /* TRNG_BUSY */
    case 0x140:                                     /* TRNG_SW_RESET */
        return 0;
    case 0x1c0:                                     /* RNG_VERSION */
        return 0x000000ef;
    default:
        return reg < RP2_REGS * 4 ? b->regs[reg / 4] : 0;
    }
}

/* ---------------------------------------------------------------- SHA256 */

#define SHA_CSR_START       0x1
#define SHA_CSR_WDATA_RDY   0x2
#define SHA_CSR_SUM_VLD     0x4
#define SHA_CSR_BSWAP       0x1000
#define SHA_CSR_KEEP        (0x0300 | SHA_CSR_BSWAP)    /* DMA_SIZE, BSWAP */

static const uint32_t sha_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static const uint32_t sha_h0[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

static void sha_block(RP2SHA *h)
{
    uint32_t w[64], v[8], t1, t2;

    memcpy(w, h->w, sizeof(h->w));
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(v, h->h, sizeof(v));
    for (int i = 0; i < 64; i++) {
        t1 = v[7] + (ror32(v[4], 6) ^ ror32(v[4], 11) ^ ror32(v[4], 25)) +
             ((v[4] & v[5]) ^ (~v[4] & v[6])) + sha_k[i] + w[i];
        t2 = (ror32(v[0], 2) ^ ror32(v[0], 13) ^ ror32(v[0], 22)) +
             ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(&v[1], &v[0], 7 * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) {
        h->h[i] += v[i];
    }
}

static uint32_t sha256_read(RP2Block *b, hwaddr reg)
{
    RP2SHA *h = &RS(b)->sha;
    uint32_t csr = b->regs[0];

    switch (reg) {
    case 0x0:                                       /* CSR */
        return (csr & SHA_CSR_KEEP) | SHA_CSR_WDATA_RDY |
               (h->n == 0 && h->nbytes == 0 ? SHA_CSR_SUM_VLD : 0);
    case 0x8 ... 0x24:          /* SUM0..7, as computed: BSWAP is input's */
        return h->h[(reg - 0x8) / 4];
    default:
        return 0;
    }
}

static void sha256_word(RP2Block *b, uint32_t value)
{
    RP2SHA *h = &RS(b)->sha;

    h->w[h->n++] = b->regs[0] & SHA_CSR_BSWAP ? bswap32(value) : value;
    if (h->n == 16) {
        sha_block(h);
        h->n = 0;
    }
}

static void sha256_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    RP2SHA *h = &RS(b)->sha;

    switch (reg) {
    case 0x0:                                       /* CSR */
        b->regs[0] = value & SHA_CSR_KEEP;
        if (value & SHA_CSR_START) {
            memcpy(h->h, sha_h0, sizeof(h->h));
            h->n = h->nbytes = 0;
            h->acc = 0;
        }
        break;
    case 0x4:                                       /* WDATA: a whole word */
        sha256_word(b, value);
        break;
    }
}

/*
 * WDATA takes bytes and half-words too, packed into a word in the order
 * they come (as from consecutive addresses of a little-endian word), which
 * is then as a word written whole: the boot ROM pads with bytes and ends
 * with the length's words.
 */
static bool sha256_raw(RP2Block *b, hwaddr addr, uint32_t value,
                       unsigned size)
{
    RP2SHA *h = &RS(b)->sha;

    if ((addr & 0xffc) != 0x4 || (size == 4 && h->nbytes == 0)) {
        return false;
    }
    for (unsigned i = 0; i < size; i++) {
        h->acc |= ((value >> (i * 8)) & 0xff) << (h->nbytes * 8);
        if (++h->nbytes == 4) {
            sha256_word(b, h->acc);
            h->acc = 0;
            h->nbytes = 0;
        }
    }
    return true;
}

/* ---------------------------------------------------------------- POWMAN */

#define POWMAN_PASSWORD     0x5afe0000u
#define POWMAN_CHIP_RESET   (0x2c / 4)
#define POWMAN_HAD_POR      0x00010000u

static uint32_t powman_read(RP2Block *b, hwaddr reg)
{
    switch (reg) {
    case 0x8:                                       /* VREG_STS: ok */
        return 0x10;
    default:
        return reg < RP2_REGS * 4 ? b->regs[reg / 4] : 0;
    }
}

static void powman_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    if (reg >= 0xb0 && reg <= 0xdc) {               /* SCRATCH0-7, BOOT0-3 */
        b->regs[reg / 4] = value;
        return;
    }
    if ((value & 0xffff0000u) != POWMAN_PASSWORD) {
        b->regs[0] = 1;                             /* BADPASSWD */
        return;
    }
    value &= 0xffff;
    switch (reg) {
    case 0x0:                                       /* BADPASSWD: W1C */
        b->regs[0] &= ~value;
        break;
    case 0x2c:                                      /* CHIP_RESET */
        b->regs[POWMAN_CHIP_RESET] =
            (b->regs[POWMAN_CHIP_RESET] & ~0x11u) | (value & 0x11u);
        break;
    default:
        if (reg < RP2_REGS * 4) {
            b->regs[reg / 4] = value;
        }
    }
}

/* -------------------------------------------------------------- WATCHDOG */

#define WD_ENABLE           0x40000000u
#define WD_TRIGGER          0x80000000u
#define WD_TIME             0x00ffffffu

static void watchdog_reset_chip(RP2350State *s, uint32_t reason)
{
    s->watchdog_fired = true;
    s->watchdog_reason = reason;
    timer_del(s->watchdog_timer);
    rp2350_reset_request(s);
}

static void watchdog_expired(void *opaque)
{
    watchdog_reset_chip(opaque, 0x1);               /* REASON: TIMER */
}

/* its count runs down: enabled, and its tick (TICKS') running */
static bool watchdog_running(RP2350State *s)
{
    return (s->watchdog.regs[0] & WD_ENABLE) &&
           s->tick_running[RP2_TICK_WATCHDOG];
}

/* what is left of the count, in its 1 µs ticks */
static uint32_t watchdog_time(RP2350State *s)
{
    int64_t left = s->watchdog_due - qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!watchdog_running(s)) {
        return s->watchdog_left;                    /* (held) */
    }
    return MAX(left, 0) / 1000;
}

static void watchdog_run(RP2350State *s, uint32_t count)
{
    s->watchdog_left = count;
    s->watchdog_due = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (int64_t)count * 1000;
    if (watchdog_running(s)) {
        timer_mod(s->watchdog_timer, s->watchdog_due);
    } else {
        timer_del(s->watchdog_timer);
    }
}

/* ---------------------------------------------------------------- TICKS */

#define TICK_ENABLE         0x1u
#define TICK_RUNNING        0x2u

static uint32_t ticks_read(RP2Block *b, hwaddr reg)
{
    int g = reg / 12;

    if (g >= RP2_TICKS) {
        return 0;
    }
    switch (reg % 12) {
    case 0x0:                                       /* CTRL */
        return (b->regs[reg / 4] & TICK_ENABLE) |
               (b->soc->tick_running[g] ? TICK_RUNNING : 0);
    case 0x4:                                       /* CYCLES */
        return b->regs[reg / 4];
    default:                                        /* COUNT */
        return 0;
    }
}

/* a generator started or stopped: what counts on its tick, told */
static void ticks_set(RP2350State *s, int g, bool running)
{
    uint32_t left;

    if (s->tick_running[g] == running) {
        return;
    }
    if (g == RP2_TICK_TIMER0 || g == RP2_TICK_TIMER1) {
        s->tick_running[g] = running;
        rp2350_timer_tick(s, g - RP2_TICK_TIMER0, running);
    } else if (g == RP2_TICK_WATCHDOG) {
        left = watchdog_time(s);
        s->tick_running[g] = running;
        watchdog_run(s, left);
    } else {
        s->tick_running[g] = running;
    }
}

static void ticks_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    int g = reg / 12;

    if (g >= RP2_TICKS) {
        return;
    }
    switch (reg % 12) {
    case 0x0:                                       /* CTRL: ENABLE */
        b->regs[reg / 4] = value & TICK_ENABLE;
        break;
    case 0x4:                                       /* CYCLES */
        b->regs[reg / 4] = value & 0x1ff;
        break;
    default:                                        /* COUNT: read only */
        return;
    }
    ticks_set(b->soc, g, (b->regs[g * 3] & TICK_ENABLE) && b->regs[g * 3 + 1]);
}

static uint32_t watchdog_read(RP2Block *b, hwaddr reg)
{
    if (reg == 0x0) {                               /* CTRL, TIME */
        return (b->regs[0] & ~WD_TIME) | watchdog_time(b->soc);
    }
    return reg < RP2_REGS * 4 ? b->regs[reg / 4] : 0;
}

static void watchdog_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    RP2350State *s = b->soc;
    uint32_t left;

    switch (reg) {
    case 0x0:                                       /* CTRL */
        left = watchdog_time(s);
        b->regs[0] = value & ~(WD_TRIGGER | WD_TIME);
        if (value & WD_TRIGGER) {
            watchdog_reset_chip(s, 0x2);            /* REASON: FORCE */
            break;
        }
        watchdog_run(s, left);                      /* on, off: from here */
        break;
    case 0x4:                                       /* LOAD */
        b->regs[1] = value & WD_TIME;
        watchdog_run(s, value & WD_TIME);
        break;
    case 0x8:                                       /* REASON: read only */
        break;
    default:
        if (reg <= 0x28) {
            b->regs[reg / 4] = value;
        }
    }
}

/* ------------------------------------------------------------------ XOSC */

#define XOSC_ENABLE         0xfab000u               /* CTRL.ENABLE = ENABLE */

static uint32_t xosc_read(RP2Block *b, hwaddr reg)
{
    uint32_t ctrl = b->regs[0];

    switch (reg) {
    case 0x4:                                       /* STATUS */
        return (ctrl & 3) | ((ctrl & 0xfff000) == XOSC_ENABLE
                             ? 0x80000000u | 0x1000 : 0);
    case 0x10:                                      /* COUNT: done */
        return 0;
    default:
        return reg < 0x14 ? b->regs[reg / 4] : 0;
    }
}

/* -------------------------------------------------------------------- PLL */

static uint32_t pll_read(RP2Block *b, hwaddr reg)
{
    switch (reg) {
    case 0x0:                                       /* CS: locked */
        return b->regs[0] | 0x80000000u;
    default:
        return reg < 0x20 ? b->regs[reg / 4] : 0;
    }
}

/* ---------------------------------------------------------------- CLOCKS */

static uint32_t clocks_read(RP2Block *b, hwaddr reg)
{
    switch (reg) {
    case 0x38:                              /* CLK_REF_SELECTED: its SRC */
        return 1u << (b->regs[0x30 / 4] & 3);
    case 0x44:                              /* CLK_SYS_SELECTED: its SRC */
        return 1u << (b->regs[0x3c / 4] & 1);
    case 0x08: case 0x14: case 0x20: case 0x2c:     /* no glitchless mux */
    case 0x50: case 0x5c: case 0x68: case 0x74:
        return 1;
    case 0xa4:                              /* FC0_STATUS: DONE */
        return 0x10;
    default:
        return reg < RP2_REGS * 4 ? b->regs[reg / 4] : 0;
    }
}

/* ------------------------------------------------------------------- PSM */

#define PSM_ALL     0x01ffffffu
#define PSM_PROC1   0x01000000u

static uint32_t psm_read(RP2Block *b, hwaddr reg)
{
    switch (reg) {
    case 0xc:                                       /* DONE */
        return ~b->regs[1] & PSM_ALL;
    default:
        return reg < 0xc ? b->regs[reg / 4] : 0;
    }
}

/* FRCE_OFF.PROC1 holds core 1 off; letting go restarts it in its ROM */
static void psm_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    uint32_t old = b->regs[1];

    switch (reg) {
    case 0x0: case 0x8:                             /* FRCE_ON, WDSEL */
        b->regs[reg / 4] = value & PSM_ALL;
        break;
    case 0x4:                                       /* FRCE_OFF */
        b->regs[1] = value & PSM_ALL;
        if ((old ^ b->regs[1]) & PSM_PROC1) {
            rp2350_core1_power(b->soc, !(b->regs[1] & PSM_PROC1));
        }
        break;
    }
}

/* ---------------------------------------------------------------- BOOTRAM */

/*
 * Its 1 KiB of RAM is a RAM region over this block; the registers: two
 * write-once words (bits are only set), and eight locks that work as SIO's
 * spinlocks do (a read claims, a write lets go; BOOTLOCK_STAT has 1 for
 * unclaimed).
 */
#define BOOTRAM_STAT    (0x808 / 4)

static uint32_t bootram_read(RP2Block *b, hwaddr reg)
{
    uint32_t bit;

    switch (reg) {
    case 0x80c ... 0x828:                           /* BOOTLOCKn: claim */
        bit = 1u << ((reg - 0x80c) / 4);
        if (!(b->regs[BOOTRAM_STAT] & bit)) {
            return 0;
        }
        b->regs[BOOTRAM_STAT] &= ~bit;
        return bit;
    default:
        return reg >= 0x800 && reg < 0x80c ? b->regs[reg / 4] : 0;
    }
}

static void bootram_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    switch (reg) {
    case 0x800: case 0x804:                         /* WRITE_ONCE0/1 */
        b->regs[reg / 4] |= value;
        break;
    case 0x808:                                     /* BOOTLOCK_STAT */
        b->regs[BOOTRAM_STAT] = value & 0xff;
        break;
    case 0x80c ... 0x828:                           /* BOOTLOCKn: let go */
        b->regs[BOOTRAM_STAT] |= 1u << ((reg - 0x80c) / 4);
        break;
    }
}

/* -------------------------------------------------------------------- ADC */

/*
 * One conversion at a time, done at once: READY is EN.  The inputs are
 * GPIO40-47 (AIN0-7) and the temperature sensor (AIN8), in adc_mv[]: what
 * the board puts on them.  RESULT and the FIFO have the 12 bits of the
 * selected one; ROBIN steps through the inputs it names.
 */
#define ADC_CS_EN           0x1
#define ADC_CS_START_ONCE   0x4
#define ADC_CS_START_MANY   0x8
#define ADC_CS_READY        0x100

static uint32_t adc_convert(RP2350State *s)
{
    int ain = (s->adc.regs[0] >> 12) & 0xf;
    uint32_t mv = ain < 9 ? s->adc_mv[ain] : 0;
    uint32_t robin = (s->adc.regs[0] >> 16) & 0x1ff;

    if (robin) {                                    /* the next one it names */
        for (int i = 1; i <= 9; i++) {
            int next = (ain + i) % 9;

            if ((robin >> next) & 1) {
                s->adc.regs[0] = deposit32(s->adc.regs[0], 12, 4, next);
                break;
            }
        }
    }
    return MIN(mv * 4096 / 3300, 4095);
}

static uint32_t adc_read(RP2Block *b, hwaddr reg)
{
    RP2350State *s = b->soc;

    switch (reg) {
    case 0x0:                                       /* CS */
        return (b->regs[0] & ~ADC_CS_READY) |
               (b->regs[0] & ADC_CS_EN ? ADC_CS_READY : 0);
    case 0x8:                                       /* FCS: never empty */
        return b->regs[2] | (b->regs[0] & ADC_CS_START_MANY ? 1u << 16 : 0x100);
    case 0xc:                                       /* FIFO */
        return adc_convert(s);
    default:
        return reg <= 0x20 ? b->regs[reg / 4] : 0;
    }
}

static void adc_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    RP2350State *s = b->soc;

    switch (reg) {
    case 0x0:                                       /* CS */
        b->regs[0] = value & ~(ADC_CS_START_ONCE | ADC_CS_READY | 0x600);
        if ((value & ADC_CS_START_ONCE) && (value & ADC_CS_EN)) {
            b->regs[1] = adc_convert(s);            /* RESULT */
        }
        break;
    case 0x4:                                       /* RESULT: read only */
        break;
    default:
        if (reg <= 0x20) {
            b->regs[reg / 4] = value;
        }
    }
}

/* ------------------------------------------------------------ PADS_BANK0 */

/* a pad's register: its pulls, its output disabled, its isolation, which the
 * Pico SDK lets go last as it sets a pin up: the pin's level follows */
static void pads_bank0_write(RP2Block *b, hwaddr reg, uint32_t value)
{
    uint32_t old = b->regs[reg / 4];

    b->regs[reg / 4] = value;
    if (value != old) {
        rp2350_pins_update(b->soc, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
}

/* --------------------------------------------------------------- IO_QSPI */

/*
 * The QSPI pins' functions: registers, but for the flash's chip select, whose
 * STATUS says what QMI drives on it (OUTTOPAD, OETOPAD, INFROMPAD): high
 * between the flash's transfers, which MicroPython waits for before it
 * changes QMI's timing.
 */
#define QSPI_SS_STATUS      0x18
#define STATUS_OUTTOPAD     0x00000200
#define STATUS_OETOPAD      0x00002000
#define STATUS_INFROMPAD    0x00020000

static uint32_t io_qspi_read(RP2Block *b, hwaddr reg)
{
    if (reg == QSPI_SS_STATUS) {
        return STATUS_OETOPAD | (b->soc->qmi.flash.selected ? 0 :
                                 STATUS_OUTTOPAD | STATUS_INFROMPAD);
    }
    return b->regs[reg / 4];
}

/* ------------------------------------------------------------------------ */

void rp2350_sys_realize(RP2350State *s)
{
    rp2_block_init(s, &s->resets, "rp2350.resets", 0x40020000,
                   resets_read, resets_write);
    rp2_block_init(s, &s->rosc, "rp2350.rosc", 0x400e8000, rosc_read, NULL);
    rp2_block_init(s, &s->trng, "rp2350.trng", 0x400f0000, trng_read, NULL);
    rp2_block_init(s, &s->otp, "rp2350.otp", 0x40120000, NULL, otp_write);
    rp2_block_init(s, &s->accessctrl, "rp2350.accessctrl", 0x40060000, NULL,
                   accessctrl_write);
    rp2_block_init(s, &s->sha256, "rp2350.sha256", 0x400f8000,
                   sha256_read, sha256_write);
    s->sha256.raw = sha256_raw;
    rp2_block_init(s, &s->powman, "rp2350.powman", 0x40100000,
                   powman_read, powman_write);
    rp2_block_init(s, &s->watchdog, "rp2350.watchdog", 0x400d8000,
                   watchdog_read, watchdog_write);
    rp2_block_init(s, &s->ticks, "rp2350.ticks", 0x40108000,
                   ticks_read, ticks_write);
    s->watchdog_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, watchdog_expired, s);
    rp2_block_init(s, &s->xosc, "rp2350.xosc", 0x40048000, xosc_read, NULL);
    rp2_block_init(s, &s->pll_sys, "rp2350.pll_sys", 0x40050000,
                   pll_read, NULL);
    rp2_block_init(s, &s->pll_usb, "rp2350.pll_usb", 0x40058000,
                   pll_read, NULL);
    rp2_block_init(s, &s->clocks, "rp2350.clocks", 0x40010000,
                   clocks_read, NULL);
    rp2_block_init(s, &s->psm, "rp2350.psm", 0x40018000, psm_read, psm_write);
    rp2_block_init(s, &s->bootram_regs, "rp2350.bootram-regs",
                   RP2350_BOOTRAM_BASE, bootram_read, bootram_write);
    rp2_block_init(s, &s->adc, "rp2350.adc", 0x400a0000, adc_read, adc_write);
    for (int i = 0; i < 8; i++) {
        s->adc_mv[i] = 3300;                        /* the GPIOs: pulled up */
    }
    s->adc_mv[8] = 706;                             /* the sensor: 27 C */
    /* the pads: kept (rp2350_gpio.c reads them); the QSPI pins' blocks too */
    rp2_block_init(s, &s->io_qspi, "rp2350.io_qspi", 0x40030000,
                   io_qspi_read, NULL);
    rp2_block_init(s, &s->pads_bank0, "rp2350.pads_bank0", 0x40038000,
                   NULL, pads_bank0_write);
    rp2_block_init(s, &s->pads_qspi, "rp2350.pads_qspi", 0x40040000,
                   NULL, NULL);
}

void rp2350_sys_reset(RP2350State *s)
{
    bool by_watchdog;

    memset(s->resets.regs, 0, sizeof(s->resets.regs));
    s->resets.regs[0] = RESETS_ALL;
    memset(s->rosc.regs, 0, sizeof(s->rosc.regs));
    s->rosc.regs[0] = 0xaa0;                        /* CTRL */
    memset(s->trng.regs, 0, sizeof(s->trng.regs));
    /*
     * SW_LOCKn start as its page's lock row has it (PAGEn_LOCK1: LOCK_S in
     * bits 1:0, LOCK_NS in 3:2, the byte three times over, each bit taken
     * by two of its three copies): a page locked is so from the next reset
     * on. (PAGEn_LOCK0's key locks are not modelled.)
     */
    memset(s->otp.regs, 0, sizeof(s->otp.regs));
    for (int n = 0; n < 64; n++) {
        uint32_t row = s->otp_rows[0xf81 + 2 * n];
        uint32_t a = row & 0xff, b = row >> 8 & 0xff, c = row >> 16 & 0xff;

        s->otp.regs[n] = ((a & b) | (a & c) | (b & c)) & 0xf;
    }
    memset(s->otp_dap, 0, sizeof(s->otp_dap));
    memset(s->otp_pmc, 0, sizeof(s->otp_pmc));
    accessctrl_reset_values(&s->accessctrl);
    memset(s->sha256.regs, 0, sizeof(s->sha256.regs));
    s->sha256.regs[0] = SHA_CSR_KEEP;               /* BSWAP, DMA_SIZE 2 */
    s->sha256.regs[0] &= ~0x0100u;
    memcpy(s->sha.h, sha_h0, sizeof(s->sha.h));
    s->sha.n = s->sha.nbytes = 0;
    s->sha.acc = 0;
    by_watchdog = s->watchdog_fired;
    if (by_watchdog) {
        /* the watchdog's: its scratch and POWMAN's scratch and boot
         * registers are kept, and so is CHIP_RESET's double tap/rescue */
        uint32_t keep_wd[8], keep_pm[12], chip_reset;

        memcpy(keep_wd, &s->watchdog.regs[0x0c / 4], sizeof(keep_wd));
        memcpy(keep_pm, &s->powman.regs[0xb0 / 4], sizeof(keep_pm));
        chip_reset = s->powman.regs[POWMAN_CHIP_RESET] & 0x11u;
        memset(s->powman.regs, 0, sizeof(s->powman.regs));
        memset(s->watchdog.regs, 0, sizeof(s->watchdog.regs));
        memcpy(&s->watchdog.regs[0x0c / 4], keep_wd, sizeof(keep_wd));
        memcpy(&s->powman.regs[0xb0 / 4], keep_pm, sizeof(keep_pm));
        s->powman.regs[POWMAN_CHIP_RESET] = chip_reset;
        s->watchdog.regs[0x08 / 4] = s->watchdog_reason;    /* REASON */
        s->watchdog_fired = false;
    } else {
        memset(s->powman.regs, 0, sizeof(s->powman.regs));
        s->powman.regs[POWMAN_CHIP_RESET] = POWMAN_HAD_POR;
        memset(s->watchdog.regs, 0, sizeof(s->watchdog.regs));
    }
    s->powman.regs[0x38 / 4] = 0xf;                 /* STATE */
    timer_del(s->watchdog_timer);                   /* stopped: ENABLE 0 */
    s->watchdog_left = 0;
    memset(s->ticks.regs, 0, sizeof(s->ticks.regs));    /* TICKS: stopped */
    memset(s->tick_running, 0, sizeof(s->tick_running));
    memset(s->xosc.regs, 0, sizeof(s->xosc.regs));
    s->xosc.regs[0xc / 4] = 0xc4;                   /* STARTUP */
    for (int i = 0; i < 2; i++) {
        RP2Block *pll = i ? &s->pll_usb : &s->pll_sys;

        memset(pll->regs, 0, sizeof(pll->regs));
        pll->regs[0] = 1;                           /* CS: REFDIV 1 */
        pll->regs[1] = 0x2d;                        /* PWR: all down */
        pll->regs[3] = 0x77000;                     /* PRIM: 7, 7 */
    }
    memset(s->clocks.regs, 0, sizeof(s->clocks.regs));
    for (hwaddr div = 0x04; div <= 0x70; div += 0xc) {
        s->clocks.regs[div / 4] = 0x10000;          /* CLK_x_DIV: 1 */
    }
    s->clocks.regs[0xbc / 4] = 0xffffffff;          /* ENABLED0/1 */
    s->clocks.regs[0xc0 / 4] = 0xffffffff;
    if (!by_watchdog) {
        memset(s->psm.regs, 0, sizeof(s->psm.regs));
    } else if (s->psm.regs[1] & PSM_PROC1) {
        /* the PSM made the watchdog's reset (WDSEL: what it resets) and
         * keeps its registers through it; the boot ROM reads WDSEL after
         * (a reset that left the oscillators running is one more before
         * its USB boot). A core 1 forced off stays off. */
        rp2350_core1_power(s, false);
    }
    memset(s->adc.regs, 0, sizeof(s->adc.regs));
    memset(s->bootram_regs.regs, 0, sizeof(s->bootram_regs.regs));
    s->bootram_regs.regs[BOOTRAM_STAT] = 0xff;
    memset(s->io_qspi.regs, 0, sizeof(s->io_qspi.regs));
    memset(s->pads_bank0.regs, 0, sizeof(s->pads_bank0.regs));
    for (int pin = 0; pin < 50; pin++) {            /* GPIOs, SWCLK, SWD */
        s->pads_bank0.regs[1 + pin] = 0x116;        /* ISO, PDE, SCHMITT */
    }
    memset(s->pads_qspi.regs, 0, sizeof(s->pads_qspi.regs));
}
