/* GEMU's PC BIOS: the keyboard - INT 09h turns the 83-key keyboard's scan
 * codes into characters in the BIOS's buffer at 40:1E, INT 16h hands them
 * out.  The tables are the IBM PC's. */
#include "pcbios_priv.h"

/* 40:17 */
#define KF_RSHIFT 0x01
#define KF_LSHIFT 0x02
#define KF_CTRL   0x04
#define KF_ALT    0x08
#define KF_SCROLL 0x10
#define KF_NUM    0x20
#define KF_CAPS   0x40
#define KF_INSERT 0x80
/* 40:18 */
#define KF1_HOLD  0x08

#define K_ESC   0x01
#define K_CTRL  0x1D
#define K_LSH   0x2A
#define K_RSH   0x36
#define K_PRTSC 0x37
#define K_ALT   0x38
#define K_CAPS  0x3A
#define K_F1    0x3B
#define K_F10   0x44
#define K_NUM   0x45
#define K_SCRL  0x46
#define K_PAD7  0x47
#define K_INS   0x52
#define K_DEL   0x53

/* ASCII for scan codes 00h-53h, unshifted and shifted (0: none). */
static const char plain[0x55] =
    "\0\x1b" "1234567890-=\b\t"
    "qwertyuiop[]\r\0"
    "asdfghjkl;'`\0\\"
    "zxcvbnm,./\0*\0 \0"
    "\0\0\0\0\0\0\0\0\0\0\0\0"
    "\0\0\0-\0\0\0+\0\0\0\0\0";
static const char shifted[0x55] =
    "\0\x1b" "!@#$%^&*()_+\b\0"
    "QWERTYUIOP{}\r\0"
    "ASDFGHJKL:\"~\0|"
    "ZXCVBNM<>?\0\0\0 \0"
    "\0\0\0\0\0\0\0\0\0\0\0\0"
    "789-456+1230.";
/* Ctrl: ASCII, or 0 with the scan code in ctrl_scan. */
static const uint8_t ctrl_ascii[0x54] = {
    [0x01] = 0x1B, [0x07] = 0x1E, [0x0C] = 0x1F, [0x0E] = 0x7F, [0x1C] = 0x0A,
    [0x10] = 0x11, [0x11] = 0x17, [0x12] = 0x05, [0x13] = 0x12, [0x14] = 0x14,
    [0x15] = 0x19, [0x16] = 0x15, [0x17] = 0x09, [0x18] = 0x0F, [0x19] = 0x10,
    [0x1A] = 0x1B, [0x1B] = 0x1D,
    [0x1E] = 0x01, [0x1F] = 0x13, [0x20] = 0x04, [0x21] = 0x06, [0x22] = 0x07,
    [0x23] = 0x08, [0x24] = 0x0A, [0x25] = 0x0B, [0x26] = 0x0C,
    [0x2B] = 0x1C,
    [0x2C] = 0x1A, [0x2D] = 0x18, [0x2E] = 0x03, [0x2F] = 0x16, [0x30] = 0x02,
    [0x31] = 0x0E, [0x32] = 0x0D,
    [0x39] = 0x20,
};
static const uint8_t ctrl_scan[0x54] = {
    [0x03] = 0x03, [0x37] = 0x72,
    [0x3B] = 0x5E, [0x3C] = 0x5F, [0x3D] = 0x60, [0x3E] = 0x61, [0x3F] = 0x62,
    [0x40] = 0x63, [0x41] = 0x64, [0x42] = 0x65, [0x43] = 0x66, [0x44] = 0x67,
    [0x47] = 0x77, [0x49] = 0x84, [0x4B] = 0x73, [0x4D] = 0x74, [0x4F] = 0x75,
    [0x51] = 0x76,
};
/* The keypad's digits, for Alt+number. */
static const int8_t pad_digit[0x0D] = { 7, 8, 9, -1, 4, 5, 6, -1, 1, 2, 3, 0, -1 };

static uint16_t kb_next(PcBios *b, uint16_t p) {
    p = (uint16_t)(p + 2);
    return p >= bda16(b, BDA_KBEND) ? bda16(b, BDA_KBSTART) : p;
}

static void kb_store(PcBios *b, uint16_t key) {
    uint16_t tail = bda16(b, BDA_KBTAIL), next = kb_next(b, tail);
    if (next == bda16(b, BDA_KBHEAD)) {     /* full */
        pcbios_beep(b);
        return;
    }
    wr16(b, BDA + tail, key);
    bda_w16(b, BDA_KBTAIL, next);
}

int pcbios_key_get(PcBios *b) {
    uint16_t head = bda16(b, BDA_KBHEAD);
    if (head == bda16(b, BDA_KBTAIL)) return -1;
    uint16_t key = rd16(b, BDA + head);
    bda_w16(b, BDA_KBHEAD, kb_next(b, head));
    return key;
}

static void translate(PcBios *b, uint8_t sc, uint8_t f) {
    uint8_t ascii = 0, scan = sc;
    bool shift = f & (KF_LSHIFT | KF_RSHIFT);
    if (sc >= 0x54) return;
    if (f & KF_ALT) {
        if (sc >= K_PAD7 && sc <= K_DEL && pad_digit[sc - K_PAD7] >= 0) {
            bda_w8(b, BDA_ALTNUM, (uint8_t)(bda8(b, BDA_ALTNUM) * 10 + pad_digit[sc - K_PAD7]));
            return;
        }
        if (sc >= 0x02 && sc <= 0x0D) scan = (uint8_t)(sc + 0x76);         /* Alt+1..= */
        else if (sc >= K_F1 && sc <= K_F10) scan = (uint8_t)(sc + 0x2D);  /* Alt+F1.. */
        else if (sc == 0x39) ascii = ' ';
        else if (!((sc >= 0x10 && sc <= 0x19) || (sc >= 0x1E && sc <= 0x26) ||
                   (sc >= 0x2C && sc <= 0x32)))
            return;
    } else if (f & KF_CTRL) {
        ascii = ctrl_ascii[sc];
        if (!ascii) {
            if (!ctrl_scan[sc]) return;
            scan = ctrl_scan[sc];
        }
    } else if (sc >= K_F1 && sc <= K_F10) {
        if (shift) scan = (uint8_t)(sc + 0x19);    /* Shift+F1: 54h */
    } else if (sc >= K_PAD7) {
        bool digits = ((f & KF_NUM) != 0) != shift;
        if (sc == 0x4A || sc == 0x4E) ascii = (uint8_t)plain[sc];
        else if (digits) ascii = (uint8_t)shifted[sc];
        else if (sc == 0x4C) return;
    } else if (sc == 0x0F && shift) {
        /* Shift+Tab: 0F00h */
    } else {
        bool letter = (plain[sc] >= 'a' && plain[sc] <= 'z');
        bool up = shift;
        if (letter && (f & KF_CAPS)) up = !up;
        ascii = (uint8_t)(up ? shifted[sc] : plain[sc]);
        if (!ascii) return;
    }
    kb_store(b, (uint16_t)(scan << 8 | ascii));
}

void pcbios_int09(PcBios *b) {
    X86Cpu *c = b->cpu;
    uint8_t code = inb(b, 0x60);
    uint8_t pb = inb(b, 0x61);              /* the XT's acknowledge */
    outb(b, 0x61, (uint8_t)(pb | 0x80));
    outb(b, 0x61, pb);

    bool brk = code & 0x80;
    uint8_t sc = code & 0x7F;
    uint8_t f = bda8(b, BDA_KBFLAG), f1 = bda8(b, BDA_KBFLAG1);

    /* Pause: any other key goes on, and is gone */
    if ((f1 & KF1_HOLD) && !brk && sc != K_NUM) {
        bda_w8(b, BDA_KBFLAG1, (uint8_t)(f1 & ~KF1_HOLD));
        return;
    }

    uint8_t bit = sc == K_RSH ? KF_RSHIFT : sc == K_LSH ? KF_LSHIFT
                : sc == K_CTRL ? KF_CTRL : sc == K_ALT ? KF_ALT : 0;
    if (bit) {
        if (brk) {
            f = (uint8_t)(f & ~bit);
            if (bit == KF_ALT && bda8(b, BDA_ALTNUM)) {   /* Alt+number typed */
                kb_store(b, bda8(b, BDA_ALTNUM));
                bda_w8(b, BDA_ALTNUM, 0);
            }
        } else {
            f |= bit;
        }
        bda_w8(b, BDA_KBFLAG, f);
        return;
    }

    /* the lock keys: a press toggles, holding it doesn't repeat */
    uint8_t lock = sc == K_CAPS ? KF_CAPS : sc == K_NUM ? KF_NUM : sc == K_SCRL ? KF_SCROLL : 0;
    if (sc == K_INS && !brk) {
        bool digits = ((f & KF_NUM) != 0) != ((f & (KF_LSHIFT | KF_RSHIFT)) != 0);
        if (!(f & (KF_ALT | KF_CTRL)) && !digits) lock = KF_INSERT;
    } else if (sc == K_INS) {
        lock = KF_INSERT;
    }
    if (lock) {
        bool ctrl_special = (f & KF_CTRL) && (sc == K_NUM || sc == K_SCRL);
        if (brk) {
            bda_w8(b, BDA_KBFLAG1, (uint8_t)(f1 & ~lock));
            return;
        }
        if (!ctrl_special) {
            if (f1 & lock) return;          /* typematic repeat */
            bda_w8(b, BDA_KBFLAG1, (uint8_t)(f1 | lock));
            bda_w8(b, BDA_KBFLAG, (uint8_t)(f ^ lock));
            if (lock != KF_INSERT) return;
        }
    }
    if (brk) return;

    if ((f & (KF_CTRL | KF_ALT)) == (KF_CTRL | KF_ALT) && sc == K_DEL) {
        bda_w16(b, BDA_RESET_FLAG, 0x1234);     /* Ctrl+Alt+Del: the warm boot */
        c->cs = 0xF000;
        c->ip = ROM_POST;
        return;
    }
    if ((f & KF_CTRL) && sc == K_NUM && !(f & KF_ALT)) {    /* Ctrl+NumLock: Pause */
        bda_w8(b, BDA_KBFLAG1, (uint8_t)(f1 | KF1_HOLD));
        return;
    }
    if ((f & KF_CTRL) && sc == K_SCRL && !(f & KF_ALT)) {   /* Ctrl+Break */
        uint16_t start = bda16(b, BDA_KBSTART);
        bda_w16(b, BDA_KBHEAD, start);
        bda_w16(b, BDA_KBTAIL, start);
        bda_w8(b, BDA_BREAK, 0x80);
        kb_store(b, 0x0000);
        pcbios_soft_int(b, 0x1B);
        return;
    }
    if (sc == K_PRTSC && (f & (KF_LSHIFT | KF_RSHIFT)) && !(f & (KF_CTRL | KF_ALT))) {
        pcbios_soft_int(b, 0x05);               /* Shift+PrtSc */
        return;
    }
    translate(b, sc, f);
}

void pcbios_pause(PcBios *b) {
    if (bda8(b, BDA_KBFLAG1) & KF1_HOLD) pcbios_wait(b);
}

void pcbios_int16(PcBios *b) {
    X86Cpu *c = b->cpu;
    uint16_t head = bda16(b, BDA_KBHEAD);
    switch (AH(c)) {
    case 0x00: {
        int k = pcbios_key_get(b);
        if (k < 0) { pcbios_wait(b); return; }
        c->ax.x = (uint16_t)k;
        break;
    }
    case 0x01:
        if (head == bda16(b, BDA_KBTAIL)) {
            pcbios_ret_flag(b, X86_FLAG_ZF, true);
        } else {
            c->ax.x = rd16(b, BDA + head);
            pcbios_ret_flag(b, X86_FLAG_ZF, false);
        }
        break;
    case 0x02:
        AL(c) = bda8(b, BDA_KBFLAG);
        break;
    case 0x05: {        /* put a key in the buffer (the AT's) */
        uint16_t tail = bda16(b, BDA_KBTAIL), next = kb_next(b, tail);
        if (next == head) { AL(c) = 1; break; }
        wr16(b, BDA + tail, c->cx.x);
        bda_w16(b, BDA_KBTAIL, next);
        AL(c) = 0;
        break;
    }
    }
}
