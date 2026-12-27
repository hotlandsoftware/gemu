/* GEMU's PC BIOS: the ROM image, the traps, POST, -boot and the boot
 * menu, and the small services (see pcbios.h). */
#include "pcbios_priv.h"
#include "gemu/dev/state.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TRAP(n) 0xFE, 0xFF, (n)
#define IRET 0xCF

/* Splash time with no splash-time=, as SeaBIOS waits with its menu on. */
#define DEFAULT_SPLASH_MS 2500

/* ── Talking to the CPU ─────────────────────────────────────────────────── */

static void push16(PcBios *b, uint16_t v) {
    X86Cpu *c = b->cpu;
    c->sp = (uint16_t)(c->sp - 2);
    wr16(b, lin(c->ss, c->sp), v);
}

void pcbios_ret_flag(PcBios *b, uint16_t flag, bool set) {
    X86Cpu *c = b->cpu;
    uint32_t a = lin(c->ss, (uint16_t)(c->sp + 4));
    uint16_t f = rd16(b, a);
    wr16(b, a, set ? (uint16_t)(f | flag) : (uint16_t)(f & ~flag));
}

void pcbios_soft_int(PcBios *b, uint8_t n) {
    X86Cpu *c = b->cpu;
    push16(b, c->flags);
    c->flags &= (uint16_t)~(X86_FLAG_IF | X86_FLAG_TF);
    push16(b, c->cs);
    push16(b, c->ip);
    c->ip = rd16(b, n * 4u);
    c->cs = rd16(b, n * 4u + 2);
}

void pcbios_wait(PcBios *b) {
    X86Cpu *c = b->cpu;
    c->ip = (uint16_t)(c->ip - 3);
    c->flags |= X86_FLAG_IF;
    c->halted = true;
}

uint32_t pcbios_ticks(PcBios *b) { return rd32(b, BDA + BDA_TICKS); }

static bool ticks_reached(PcBios *b, uint32_t deadline) {
    return (int32_t)(pcbios_ticks(b) - deadline) >= 0;
}

static uint32_t ms_to_ticks(long ms) {
    return (uint32_t)(((uint64_t)ms * 1193182u / 65536u + 999u) / 1000u);
}

/* PIT channel 2 at 896 Hz through the speaker; INT 08h stops it half a
 * second on. */
void pcbios_beep(PcBios *b) {
    outb(b, 0x43, 0xB6);
    outb(b, 0x42, 0x33);
    outb(b, 0x42, 0x05);
    outb(b, 0x61, (uint8_t)(inb(b, 0x61) | 0x03));
    b->st.beep_off = pcbios_ticks(b) + 9;
    if (!b->st.beep_off) b->st.beep_off = 1;
}

/* ── -boot ──────────────────────────────────────────────────────────────── */

static bool boot_onoff(const char *key, const char *val, bool *out) {
    if (!strcmp(val, "on")) *out = true;
    else if (!strcmp(val, "off")) *out = false;
    else {
        fprintf(stderr, "gemu: -boot: %s is on or off, not '%s'\n", key, val);
        return false;
    }
    return true;
}

/* A drive list: a, b and c, each once (QEMU's checks).  NULL: fine. */
static const char *boot_list_error(const char *val, char *buf, size_t len) {
    if (!*val || strlen(val) > 16) {
        snprintf(buf, len, "invalid boot device list '%s' (drive letters: a and b the "
                 "diskettes, c the first hard disk)", val);
        return buf;
    }
    for (const char *p = val; *p; p++) {
        if (!strchr("abc", *p)) {
            snprintf(buf, len, "Invalid boot device '%c' (drive letters: a and b the "
                     "diskettes, c the first hard disk)", *p);
            return buf;
        }
        if (strchr(p + 1, *p)) {
            snprintf(buf, len, "Boot device '%c' was given twice", *p);
            return buf;
        }
    }
    return NULL;
}

static bool boot_parse(PcBios *b, const char *spec) {
    b->reboot_ms = -1;
    b->splash_ms = -1;
    /* the menu's prompt and wait by default; a -boot without menu=on
     * boots straight away, as QEMU's does */
    b->menu = !spec;
    snprintf(b->order, sizeof b->order, "ac");
    if (!spec) return true;
    char buf[256];
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        if (eq) *eq = '\0';
        const char *key = eq ? tok : "order", *val = eq ? eq + 1 : tok;
        if (!strcmp(key, "order") || !strcmp(key, "once")) {
            char why[128];
            if (boot_list_error(val, why, sizeof why)) {
                fprintf(stderr, "gemu: -boot: %s\n", why);
                return false;
            }
            snprintf(!strcmp(key, "once") ? b->once : b->order, 17, "%s", val);
        } else if (!strcmp(key, "menu")) {
            if (!boot_onoff(key, val, &b->menu)) return false;
        } else if (!strcmp(key, "strict")) {
            if (!boot_onoff(key, val, &b->strict)) return false;
        } else if (!strcmp(key, "reboot-timeout")) {
            char *end;
            long ms = strtol(val, &end, 10);
            if (*end || end == val || ms < -1 || ms > 65535) {
                fprintf(stderr, "gemu: -boot: reboot-timeout is -1 (never) to 65535 ms, not '%s'\n", val);
                return false;
            }
            b->reboot_ms = ms;
        } else if (!strcmp(key, "splash-time")) {
            char *end;
            long ms = strtol(val, &end, 10);
            if (*end || end == val || ms < 0 || ms > 65535) {
                fprintf(stderr, "gemu: -boot: splash-time is 0 to 65535 ms, not '%s'\n", val);
                return false;
            }
            b->splash_ms = ms;
        } else if (!strcmp(key, "splash")) {
            /* no boot splash picture on this BIOS */
        } else {
            fprintf(stderr, "gemu: -boot: Invalid parameter '%s'\n", key);
            return false;
        }
    }
    return true;
}

bool pcbios_boot_set(PcBios *b, const char *list, char *err, size_t errlen) {
    if (boot_list_error(list, err, errlen)) return false;
    snprintf(b->order, sizeof b->order, "%s", list);
    b->st.once_used = 1;        /* the new list wins over a once= not yet used */
    return true;
}

const char *pcbios_boot_order(const PcBios *b) { return b->order; }

/* ── The boot devices ───────────────────────────────────────────────────── */

typedef struct { uint8_t drive; } BootDev;   /* a BIOS drive number */

/* Every drive, as the menu lists them: the diskettes, then the hard disks. */
static int boot_devices(PcBios *b, BootDev *out) {
    int n = 0;
    for (int u = 0; u < PCBIOS_MAX_FLOPPIES; u++)
        if (b->cfg.floppy[u]) out[n++].drive = (uint8_t)u;
    for (int u = 0; u < b->n_hd; u++) out[n++].drive = (uint8_t)(0x80 + u);
    return n;
}

static void size_text(uint64_t bytes, char *buf, size_t len) {
    if (bytes >= 10u * 1024 * 1024) snprintf(buf, len, "%lluM", (unsigned long long)(bytes >> 20));
    else snprintf(buf, len, "%lluK", (unsigned long long)(bytes >> 10));
}

static void device_name(PcBios *b, uint8_t drive, char *buf, size_t len) {
    char sz[24];
    if (drive < 0x80) {
        GemuDrive *d = b->cfg.floppy[drive];
        if (d && gemu_drive_inserted(d)) {
            size_text(gemu_drive_size(d), sz, sizeof sz);
            snprintf(buf, len, "Diskette %c: (%s)", 'A' + drive, sz);
        } else {
            snprintf(buf, len, "Diskette %c: (no diskette)", 'A' + drive);
        }
    } else {
        size_text(b->hd[drive - 0x80].sectors * 512u, sz, sizeof sz);
        snprintf(buf, len, "Hard disk %c: (%s)", 'C' + (drive - 0x80), sz);
    }
}

/* One try: the boot sector at 0000:7C00 and the CPU on it. */
static bool boot_from(PcBios *b, uint8_t drive) {
    X86Cpu *c = b->cpu;
    if (drive < 0x80 && !pcbios_floppy_inserted(b, drive)) return false;   /* no diskette: next */
    pcbios_puts(b, drive < 0x80 ? "Booting from Floppy...\r\n" : "Booting from Hard Disk...\r\n");
    int err = pcbios_read_boot_sector(b, drive);
    if (err) {
        pcbios_puts(b, "Boot failed: could not read the boot disk\r\n\r\n");
        return false;
    }
    /* a hard disk's master boot record has the signature; old DOS
     * diskettes' boot sectors don't */
    if (drive >= 0x80 && rd16(b, 0x7DFE) != 0xAA55) {
        pcbios_puts(b, "Boot failed: not a bootable disk\r\n\r\n");
        return false;
    }
    c->dx.x = drive;
    c->cs = 0;
    c->ip = 0x7C00;
    return true;
}

static void int19(PcBios *b) {
    BootDev devs[PCBIOS_MAX_FLOPPIES + PCBIOS_MAX_HARD_DISKS];
    int n = boot_devices(b, devs);
    bool tried[256] = { false };
    if (b->st.choice >= 0 && b->st.choice < n) {
        uint8_t d = devs[b->st.choice].drive;
        b->st.choice = -1;
        if (boot_from(b, d)) return;
    } else {
        const char *seq = !b->st.once_used && b->once[0] ? b->once : b->order;
        b->st.once_used = 1;
        for (const char *p = seq; *p; p++) {
            uint8_t d = *p == 'a' ? 0 : *p == 'b' ? 1 : 0x80;
            bool fitted = d < 0x80 ? b->cfg.floppy[d] != NULL : b->n_hd > 0;
            if (!fitted || tried[d]) continue;
            tried[d] = true;
            if (boot_from(b, d)) return;
        }
        if (!b->strict)
            for (int i = 0; i < n; i++)
                if (!tried[devs[i].drive]) {
                    tried[devs[i].drive] = true;
                    if (boot_from(b, devs[i].drive)) return;
                }
    }
    pcbios_soft_int(b, 0x18);   /* nothing to boot: INT 18h, as IBM's BIOS */
}

/* INT 18h: what an IBM PC starts Cassette BASIC with.  This BIOS has none:
 * SeaBIOS's message, then a wait - for reboot-timeout= and a reboot, or
 * for Ctrl+Alt+Del. */
static void int18(PcBios *b) {
    X86Cpu *c = b->cpu;
    switch (b->st.phase) {
    default:
        pcbios_puts(b, "No bootable device.");
        if (b->reboot_ms >= 0) {
            pcbios_printf(b, "  Retrying in %ld seconds.", (b->reboot_ms + 999) / 1000);
            b->st.deadline = pcbios_ticks(b) + ms_to_ticks(b->reboot_ms);
            b->st.phase = 11;
        } else {
            b->st.phase = 10;
        }
        pcbios_puts(b, "\r\n");
        /* the timer and keyboard, whatever the boot sector left masked */
        outb(b, 0x21, (uint8_t)(inb(b, 0x21) & 0xFC));
        pcbios_wait(b);
        return;
    case 10:
        pcbios_wait(b);
        return;
    case 11:
        if (!ticks_reached(b, b->st.deadline)) { pcbios_wait(b); return; }
        b->st.phase = 0;
        bda_w16(b, BDA_RESET_FLAG, 0);
        c->cs = 0xF000;
        c->ip = ROM_RESET;
        return;
    }
}

/* POST's last step before INT 19h: "Press ESC for boot menu.", the wait,
 * the menu. */
static void boot_menu(PcBios *b) {
    BootDev devs[PCBIOS_MAX_FLOPPIES + PCBIOS_MAX_HARD_DISKS];
    int n = boot_devices(b, devs);
    switch (b->st.phase) {
    case 0: {
        if (!b->menu || n == 0) {
            pcbios_puts(b, "\r\n");
            return;
        }
        long ms = b->splash_ms >= 0 ? b->splash_ms : DEFAULT_SPLASH_MS;
        pcbios_puts(b, "\r\nPress ESC for boot menu.\r\n\r\n");
        b->st.deadline = pcbios_ticks(b) + ms_to_ticks(ms);
        b->st.phase = 1;
    }   /* fall through */
    case 1: {
        int k;
        while ((k = pcbios_key_get(b)) >= 0)
            if ((k & 0xFF) == 0x1B) break;
        if (k >= 0) {
            pcbios_puts(b, "Select boot device:\r\n\r\n");
            for (int i = 0; i < n; i++) {
                char name[64];
                device_name(b, devs[i].drive, name, sizeof name);
                pcbios_printf(b, "%d. %s\r\n", i + 1, name);
            }
            pcbios_puts(b, "\r\n");
            b->st.menu_count = (uint8_t)n;
            b->st.phase = 2;
            pcbios_wait(b);
            return;
        }
        if (!ticks_reached(b, b->st.deadline)) { pcbios_wait(b); return; }
        b->st.phase = 0;
        return;
    }
    case 2: {
        int k = pcbios_key_get(b);
        int ch = k & 0xFF;
        if (k >= 0 && ch >= '1' && ch < '1' + b->st.menu_count && ch <= '9') {
            b->st.choice = (int8_t)(ch - '1');
        } else if (k < 0 || ch != 0x1B) {
            pcbios_wait(b);
            return;
        }
        b->st.phase = 0;
        return;
    }
    default:
        b->st.phase = 0;
        return;
    }
}

/* ── POST ───────────────────────────────────────────────────────────────── */

static void set_vec(PcBios *b, unsigned n, uint16_t seg, uint16_t off) {
    wr16(b, n * 4, off);
    wr16(b, n * 4 + 2, seg);
}

static void post(PcBios *b) {
    X86Cpu *c = b->cpu;
    b->st.phase = 0;
    b->st.opt_seg = 0;
    b->st.beep_off = 0;
    b->st.choice = -1;

    /* the chips */
    outb(b, 0xA0, 0x00);            /* NMI off */
    outb(b, 0x0D, 0x00);            /* DMA: master clear */
    outb(b, 0x08, 0x00);
    outb(b, 0x0B, 0x58);            /* channel 0: DRAM refresh, auto-init reads */
    outb(b, 0x0B, 0x41);
    outb(b, 0x0B, 0x42);
    outb(b, 0x0B, 0x43);
    outb(b, 0x0C, 0x00);
    outb(b, 0x00, 0x00); outb(b, 0x00, 0x00);
    outb(b, 0x01, 0xFF); outb(b, 0x01, 0xFF);
    outb(b, 0x0A, 0x00);
    outb(b, 0x43, 0x54);            /* PIT 1: the refresh requests, every 15 us */
    outb(b, 0x41, 18);
    outb(b, 0x43, 0x36);            /* PIT 0: 18.2 Hz */
    outb(b, 0x40, 0x00); outb(b, 0x40, 0x00);
    outb(b, 0x20, 0x13);            /* the 8259: edge, single, ICW4; vectors 08h-0Fh */
    outb(b, 0x21, 0x08);
    outb(b, 0x21, 0x09);            /* buffered, 8086 mode */
    outb(b, 0x21, 0xBC);            /* the timer, the keyboard, the diskette */
    outb(b, 0x63, 0x99);            /* the 8255: A and C in, B out */
    outb(b, 0x61, 0xC8);            /* the keyboard's shift register cleared */
    outb(b, 0x61, 0x48);            /* ... and its clock on; speaker off */

    /* the interrupt vectors */
    for (unsigned n = 0; n < 0x20; n++) set_vec(b, n, 0xF000, ROM_IRET);
    for (unsigned n = 0x20; n < 0x100; n++) set_vec(b, n, 0, 0);
    for (unsigned n = 0x0A; n <= 0x0F; n++) set_vec(b, n, 0xF000, ROM_D11);
    static const struct { uint8_t n; uint16_t off; } vecs[] = {
        { 0x02, ROM_NMI },   { 0x05, ROM_INT05 }, { 0x08, ROM_INT08 }, { 0x09, ROM_INT09 },
        { 0x0E, ROM_INT0E }, { 0x10, ROM_INT10 }, { 0x11, ROM_INT11 }, { 0x12, ROM_INT12 },
        { 0x13, ROM_INT13 }, { 0x14, ROM_INT14 }, { 0x15, ROM_INT15 }, { 0x16, ROM_INT16 },
        { 0x17, ROM_INT17 }, { 0x18, ROM_INT18 }, { 0x19, ROM_INT19 }, { 0x1A, ROM_INT1A },
        { 0x1D, ROM_VIDEO_TABLE }, { 0x1E, ROM_DISKETTE_TABLE }, { 0x1F, ROM_FONT8_HIGH },
        { 0x40, ROM_INT13 }, { 0x43, ROM_FONT8 },
    };
    for (size_t i = 0; i < sizeof vecs / sizeof vecs[0]; i++)
        set_vec(b, vecs[i].n, 0xF000, vecs[i].off);

    /* the BIOS data area */
    for (unsigned o = 0; o < 0x100; o++) bda_w8(b, o, 0);
    int ncom = 0;
    for (int i = 0; i < 2; i++)
        if (b->cfg.com[i]) bda_w16(b, BDA_COM + 2 * ncom++, b->cfg.com[i]);
    int nfd = 0;
    for (int u = 0; u < PCBIOS_MAX_FLOPPIES; u++)
        if (b->cfg.floppy[u]) nfd = u + 1;
    uint16_t equip = 0x000C;        /* the board's RAM banks all fitted */
    if (nfd) equip |= (uint16_t)(0x0001 | (nfd - 1) << 6);
    equip |= (uint16_t)(ncom << 9);
    if (b->cfg.fpu) equip |= 0x0002;
    bda_w16(b, BDA_EQUIP, equip);   /* the video bits: pcbios_video_init() */
    bda_w16(b, BDA_MEM, (uint16_t)b->cfg.ram_kb);
    bda_w16(b, BDA_KBHEAD, BDA_KBBUF);
    bda_w16(b, BDA_KBTAIL, BDA_KBBUF);
    bda_w16(b, BDA_KBSTART, BDA_KBBUF);
    bda_w16(b, BDA_KBEND, BDA_KBBUF + 32);
    for (int i = 0; i < 4; i++) {
        bda_w8(b, BDA_LPT_TIMEOUT + i, 0x14);
        bda_w8(b, BDA_COM_TIMEOUT + i, 0x01);
    }
    wr8(b, 0x500, 0);               /* print screen: idle */

    /* the stack IBM's POST uses, in the vectors' unused top */
    c->ss = 0x0030;
    c->sp = 0x0100;

    pcbios_video_init(b);
    pcbios_disk_init(b);
    pcbios_printf(b, "%s\r\n%uK RAM, %s CPU%s\r\n", b->cfg.name, b->cfg.ram_kb,
                  c->type == X86_CPU_8086 ? "8086" : "8088", b->cfg.fpu ? ", 8087 FPU" : "");
    /* NMI on, as IBM's POST leaves it: the 8087's INT (and a parity check)
     * gets through */
    outb(b, 0xA0, 0x80);
}

/* After POST: the option ROMs (2K steps from C0000h to EFFFFh, each with
 * 55 AA, its length in 512-byte blocks and a zero sum), each called at
 * offset 3 and returning to this trap for the next. */
static void option_roms(PcBios *b) {
    X86Cpu *c = b->cpu;
    for (uint32_t seg = b->st.opt_seg ? b->st.opt_seg : 0xC000; seg < 0xF000; seg += 0x80) {
        uint32_t a = seg << 4;
        if (rd8(b, a) != 0x55 || rd8(b, a + 1) != 0xAA) continue;
        uint32_t len = rd8(b, a + 2) * 512u;
        if (!len) continue;
        uint8_t sum = 0;
        for (uint32_t i = 0; i < len; i++) sum = (uint8_t)(sum + rd8(b, a + i));
        if (sum) continue;
        b->st.opt_seg = (uint16_t)(seg + ((len + 2047) / 2048) * 0x80);
        push16(b, c->cs);
        push16(b, (uint16_t)(c->ip - 3));
        c->cs = (uint16_t)seg;
        c->ip = 3;
        return;
    }
    b->st.opt_seg = 0;
}

/* ── The small services ─────────────────────────────────────────────────── */

static void int08(PcBios *b) {
    uint32_t t = pcbios_ticks(b) + 1;
    if (t >= TICKS_PER_DAY) {
        t = 0;
        bda_w8(b, BDA_MIDNIGHT, 1);
    }
    wr32(b, BDA + BDA_TICKS, t);
    uint8_t m = bda8(b, BDA_MOTOR_COUNT);
    if (m) {
        bda_w8(b, BDA_MOTOR_COUNT, --m);
        if (!m) {       /* the diskette motors off */
            bda_w8(b, BDA_MOTOR, (uint8_t)(bda8(b, BDA_MOTOR) & 0xF0));
            outb(b, 0x3F2, 0x0C);
        }
    }
    if (b->st.beep_off && t == b->st.beep_off) {
        outb(b, 0x61, (uint8_t)(inb(b, 0x61) & 0xFC));
        b->st.beep_off = 0;
    }
}

static void int1a(PcBios *b) {
    X86Cpu *c = b->cpu;
    switch (AH(c)) {
    case 0x00:
        c->cx.x = (uint16_t)(pcbios_ticks(b) >> 16);
        c->dx.x = (uint16_t)pcbios_ticks(b);
        AL(c) = bda8(b, BDA_MIDNIGHT);
        bda_w8(b, BDA_MIDNIGHT, 0);
        break;
    case 0x01:
        wr32(b, BDA + BDA_TICKS, (uint32_t)c->cx.x << 16 | c->dx.x);
        bda_w8(b, BDA_MIDNIGHT, 0);
        break;
    default:            /* no real-time clock */
        pcbios_ret_flag(b, X86_FLAG_CF, true);
        break;
    }
}

/* INT 14h: the 8250s at 40:00. */
static bool serial_wait(PcBios *b, bool ready) {
    if (ready) { b->st.retries = 0; return true; }
    if (++b->st.retries < 100000) {     /* about IBM's timeout */
        b->cpu->ip = (uint16_t)(b->cpu->ip - 3);
        return false;
    }
    b->st.retries = 0;
    return true;
}

static void int14(PcBios *b) {
    X86Cpu *c = b->cpu;
    if (c->dx.x > 3) return;
    uint16_t port = bda16(b, BDA_COM + 2 * c->dx.x);
    if (!port) return;
    static const uint16_t divisor[8] = { 1047, 768, 384, 192, 96, 48, 24, 12 };
    switch (AH(c)) {
    case 0x00: {
        uint16_t d = divisor[AL(c) >> 5];
        outb(b, port + 3, 0x80);
        outb(b, port, (uint8_t)d);
        outb(b, port + 1, (uint8_t)(d >> 8));
        outb(b, port + 3, AL(c) & 0x1F);
        outb(b, port + 1, 0x00);
        AH(c) = inb(b, port + 5);
        AL(c) = inb(b, port + 6);
        break;
    }
    case 0x01: {
        outb(b, port + 4, 0x03);
        uint8_t msr = inb(b, port + 6), lsr = inb(b, port + 5);
        bool ok = (msr & 0x30) == 0x30 && (lsr & 0x20);
        if (!serial_wait(b, ok)) return;
        if (ok) {
            outb(b, port, AL(c));
            AH(c) = lsr;
        } else {
            AH(c) = (uint8_t)(lsr | 0x80);
        }
        break;
    }
    case 0x02: {
        outb(b, port + 4, 0x01);
        uint8_t msr = inb(b, port + 6), lsr = inb(b, port + 5);
        bool ok = (msr & 0x20) && (lsr & 0x01);
        if (!serial_wait(b, ok)) return;
        if (ok) {
            AL(c) = inb(b, port);
            AH(c) = lsr & 0x1E;
        } else {
            AH(c) = (uint8_t)(lsr | 0x80);
        }
        break;
    }
    case 0x03:
        AH(c) = inb(b, port + 5);
        AL(c) = inb(b, port + 6);
        break;
    }
}

/* An interrupt with no handler: mask it, as IBM's D11 does. */
static void unexpected(PcBios *b) {
    outb(b, 0x20, 0x0B);
    uint8_t isr = inb(b, 0x20);
    if (!isr) {
        bda_w8(b, BDA_INTR_FLAG, 0xFF);
        return;
    }
    outb(b, 0x21, (uint8_t)(inb(b, 0x21) | (isr & 0xFB)));
    outb(b, 0x20, 0x20);
    bda_w8(b, BDA_INTR_FLAG, isr);
}

bool pcbios_trap(PcBios *b, X86Cpu *c) {
    if (c->cs != b->seg || rd8(b, lin(c->cs, (uint16_t)(c->ip - 1))) != 0xFF) return false;
    uint8_t fn = rd8(b, lin(c->cs, c->ip));
    if (b->video_rom && fn != T_VINIT && fn != T_INT10) return false;
    c->ip++;
    switch (fn) {
    case T_VINIT:  pcbios_video_rom_init(b); break;
    case T_POST:   post(b); break;
    case T_OPTROM: option_roms(b); break;
    case T_MENU:   boot_menu(b); break;
    case T_INT05:  wr8(b, 0x500, 0xFF); break;   /* no printer: print screen fails */
    case T_INT08:  int08(b); break;
    case T_INT09:  pcbios_int09(b); break;
    case T_PAUSE:  pcbios_pause(b); break;
    case T_D11:    unexpected(b); break;
    case T_INT0E:
        bda_w8(b, BDA_SEEK, (uint8_t)(bda8(b, BDA_SEEK) | 0x80));
        outb(b, 0x20, 0x20);
        break;
    case T_INT10:  pcbios_int10(b); break;
    case T_INT11:  c->ax.x = bda16(b, BDA_EQUIP); break;
    case T_INT12:  c->ax.x = bda16(b, BDA_MEM); break;
    case T_INT13:  pcbios_int13(b); break;
    case T_INT14:  int14(b); break;
    case T_INT15:  /* no cassette, no AT services */
        AH(c) = 0x86;
        pcbios_ret_flag(b, X86_FLAG_CF, true);
        break;
    case T_INT16:  pcbios_int16(b); break;
    case T_INT17:  break;   /* no printer adapter: 40:08 is empty */
    case T_INT18:  int18(b); break;
    case T_INT19:  int19(b); break;
    case T_INT1A:  int1a(b); break;
    default:
        c->ip = (uint16_t)(c->ip - 1);
        return false;
    }
    return true;
}

/* ── The ROM ────────────────────────────────────────────────────────────── */

static void put(PcBios *b, uint16_t at, const uint8_t *bytes, size_t n) {
    memcpy(b->rom + at, bytes, n);
}
#define PUT(at, ...) do { static const uint8_t code_[] = { __VA_ARGS__ }; \
                          put(b, (at), code_, sizeof code_); } while (0)

static void build_rom(PcBios *b) {
    memset(b->rom, 0xFF, sizeof b->rom);
    char text[96];
    snprintf(text, sizeof text, "%s", b->cfg.name);
    memcpy(b->rom + 0xE000, text, strlen(text) + 1);
    snprintf(text, sizeof text, "%s\r\n", b->cfg.name);
    memcpy(b->rom + ROM_BANNER, text, strlen(text) + 1);

    /* POST: the chips, the vectors, the BDA, the video, the disks; the
     * option ROMs; the boot menu; INT 19h */
    PUT(ROM_POST, 0xFA, TRAP(T_POST), 0xFB, TRAP(T_OPTROM), TRAP(T_MENU),
        0xCD, 0x19, 0xEB, 0xFE);
    PUT(ROM_NMI, IRET);
    PUT(ROM_INT19, TRAP(T_INT19), IRET);
    PUT(ROM_INT14, 0xFB, TRAP(T_INT14), IRET);
    PUT(ROM_INT16, 0xFB, TRAP(T_INT16), IRET);
    /* sti; push ax; trap; cli; mov al,20h; out 20h,al; trap (Pause); pop ax; iret */
    PUT(ROM_INT09, 0xFB, 0x50, TRAP(T_INT09), 0xFA, 0xB0, 0x20, 0xE6, 0x20,
        TRAP(T_PAUSE), 0x58, IRET);
    PUT(ROM_INT13, 0xFB, TRAP(T_INT13), IRET);
    PUT(ROM_INT0E, 0x50, TRAP(T_INT0E), 0x58, IRET);
    PUT(ROM_INT17, 0xFB, TRAP(T_INT17), IRET);
    PUT(ROM_INT10, 0xFB, TRAP(T_INT10), IRET);
    PUT(ROM_INT12, TRAP(T_INT12), IRET);
    PUT(ROM_INT11, TRAP(T_INT11), IRET);
    PUT(ROM_INT15, TRAP(T_INT15), IRET);
    PUT(ROM_INT1A, TRAP(T_INT1A), IRET);
    /* push ax; trap; int 1Ch; mov al,20h; out 20h,al; pop ax; iret */
    PUT(ROM_INT08, 0x50, TRAP(T_INT08), 0xCD, 0x1C, 0xB0, 0x20, 0xE6, 0x20, 0x58, IRET);
    PUT(ROM_D11, 0x50, TRAP(T_D11), 0x58, IRET);
    PUT(ROM_IRET, IRET);
    PUT(ROM_INT05, 0xFB, 0x50, TRAP(T_INT05), 0x58, IRET);
    PUT(ROM_INT18, TRAP(T_INT18), 0xEB, 0xFB);
    PUT(ROM_RESET, 0xEA, ROM_POST & 0xFF, ROM_POST >> 8, 0x00, 0xF0);
    memcpy(b->rom + ROM_DATE, "12/26/26", 8);
    b->rom[ROM_MODEL] = b->cfg.model;

    /* IBM's table of INT 08h-1Fh's handlers */
    static const uint16_t v08[24] = {
        ROM_INT08, ROM_INT09, ROM_D11, ROM_D11, ROM_D11, ROM_D11, ROM_INT0E, ROM_D11,
        ROM_INT10, ROM_INT11, ROM_INT12, ROM_INT13, ROM_INT14, ROM_INT15, ROM_INT16, ROM_INT17,
        ROM_INT18, ROM_INT19, ROM_INT1A, ROM_IRET, ROM_IRET, ROM_VIDEO_TABLE, ROM_DISKETTE_TABLE,
        ROM_FONT8_HIGH,
    };
    for (int i = 0; i < 24; i++) {
        b->rom[ROM_VECTORS + 2 * i] = (uint8_t)v08[i];
        b->rom[ROM_VECTORS + 2 * i + 1] = (uint8_t)(v08[i] >> 8);
    }

    pcbios_video_rom(b);
    pcbios_disk_rom(b);

    uint8_t sum = 0;    /* the ROM sums to zero */
    for (uint32_t i = 0; i < PCBIOS_ROM_SIZE - 1; i++) sum = (uint8_t)(sum + b->rom[i]);
    b->rom[PCBIOS_ROM_SIZE - 1] = (uint8_t)-sum;
}

/* The video option ROM: 55 AA, its 16K, the entry POST calls (far) at 3;
 * INT 10h's stub; the video tables at their offsets in F000's ROM. */
static void build_video_rom(PcBios *b) {
    memset(b->rom, 0xFF, sizeof b->rom);
    b->rom[0] = 0x55;
    b->rom[1] = 0xAA;
    b->rom[2] = PCBIOS_VIDEO_ROM_SIZE / 512;
    PUT(ROM_OPT_INIT, TRAP(T_VINIT), 0xCB);                 /* retf */
    static const char name[] = "GEMU VGA BIOS";
    memcpy(b->rom + ROM_OPT_NAME, name, sizeof name);
    PUT(ROM_OPT_INT10, 0xFB, TRAP(T_INT10), IRET);
    pcbios_video_rom(b);
    uint8_t sum = 0;
    for (uint32_t i = 0; i < PCBIOS_VIDEO_ROM_SIZE - 1; i++) sum = (uint8_t)(sum + b->rom[i]);
    b->rom[PCBIOS_VIDEO_ROM_SIZE - 1] = (uint8_t)-sum;
}

/* ── Lifecycle ──────────────────────────────────────────────────────────── */

PcBios *pcbios_new(const char *boot_spec) {
    PcBios *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    if (!boot_parse(b, boot_spec)) {
        free(b);
        return NULL;
    }
    b->st.choice = -1;
    b->seg = 0xF000;
    return b;
}

PcBios *pcbios_new_video_rom(void) {
    PcBios *b = pcbios_new(NULL);
    if (!b) return NULL;
    b->seg = (uint16_t)(PCBIOS_VIDEO_ROM_BASE >> 4);
    b->video_rom = true;
    return b;
}

void pcbios_configure_video_rom(PcBios *b, const PcBiosConfig *cfg, X86Cpu *cpu) {
    b->cfg = *cfg;
    b->cpu = cpu;
    build_video_rom(b);
}

void pcbios_free(PcBios *b) { free(b); }

void pcbios_configure(PcBios *b, const PcBiosConfig *cfg, X86Cpu *cpu) {
    b->cfg = *cfg;
    if (!b->cfg.name) b->cfg.name = "GEMU PC BIOS";
    if (!b->cfg.model) b->cfg.model = 0xFE;
    if (b->cfg.ram_kb > 640) b->cfg.ram_kb = 640;
    b->cpu = cpu;
    pcbios_hd_geometry(b);
    build_rom(b);
}

const uint8_t *pcbios_rom(const PcBios *b) { return b->rom; }

void pcbios_reset(PcBios *b) {
    uint8_t once = b->st.once_used;
    memset(&b->st, 0, sizeof b->st);
    b->st.once_used = once;
    b->st.choice = -1;
}

void pcbios_state_register(PcBios *b, GemuDevice *d) {
    GEMU_STATE_VAR(d, "phase", b->st.phase);
    GEMU_STATE_VAR(d, "once_used", b->st.once_used);
    GEMU_STATE_VAR(d, "choice", b->st.choice);
    GEMU_STATE_VAR(d, "menu_count", b->st.menu_count);
    GEMU_STATE_VAR(d, "deadline", b->st.deadline);
    GEMU_STATE_VAR(d, "beep_off", b->st.beep_off);
    GEMU_STATE_VAR(d, "retries", b->st.retries);
    GEMU_STATE_VAR(d, "opt_seg", b->st.opt_seg);
}

void pcbios_describe_disks(const PcBios *b, void (*line)(void *ud, const char *text), void *ud) {
    for (int u = 0; u < b->n_hd; u++) {
        char t[256];
        snprintf(t, sizeof t, "%s: %s (%u cylinders, %u heads, %u sectors, drive %02Xh)",
                 gemu_drive_name(b->cfg.hard_disk[u]), gemu_drive_filename(b->cfg.hard_disk[u]),
                 b->hd[u].cyls, b->hd[u].heads, b->hd[u].spt, 0x80 + u);
        line(ud, t);
    }
}
