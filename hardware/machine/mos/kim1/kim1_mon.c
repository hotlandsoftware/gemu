/* The KIM monitor, imitated - see kim1_mon.h. */
#include "kim1_mon.h"
#include "kim1_board.h"
#include "kim1_tape.h"
#include "gemu/util.h"

static int kim1_action_to_key_number(uint32_t bit) {
    switch (bit) {
    case KIM1_ACT_0:    return 0x00;
    case KIM1_ACT_1:    return 0x01;
    case KIM1_ACT_2:    return 0x02;
    case KIM1_ACT_3:    return 0x03;
    case KIM1_ACT_4:    return 0x04;
    case KIM1_ACT_5:    return 0x05;
    case KIM1_ACT_6:    return 0x06;
    case KIM1_ACT_7:    return 0x07;
    case KIM1_ACT_8:    return 0x08;
    case KIM1_ACT_9:    return 0x09;
    case KIM1_ACT_A:    return 0x0A;
    case KIM1_ACT_B:    return 0x0B;
    case KIM1_ACT_C:    return 0x0C;
    case KIM1_ACT_D:    return 0x0D;
    case KIM1_ACT_E:    return 0x0E;
    case KIM1_ACT_F:    return 0x0F;
    case KIM1_ACT_AD:   return 0x10;
    case KIM1_ACT_DA:   return 0x11;
    case KIM1_ACT_PLUS: return 0x12;
    case KIM1_ACT_GO:   return 0x13;
    case KIM1_ACT_PC:   return 0x14;
    default:            return -1;
    }
}

void kim1_queue_keypress(Kim1State *s, uint32_t newly_pressed) {
    if (!newly_pressed || s->kim_key_pending)
        return;

    for (int i = 0; i < KIM1_NUM_ACTIONS; i++) {
        uint32_t bit = 1u << i;
        if (!(newly_pressed & bit))
            continue;

        int key = kim1_action_to_key_number(bit);
        if (key >= 0) {
            kim1_panel_command(s, (uint8_t)key);
        } else if (bit == KIM1_ACT_RS) {
            mos6502_reset(s->cpu);
            kim1_reset_rriots(s);
        } else if (bit == KIM1_ACT_ST) {
            if (s->kim_running_user)
                s->kim_saved_pc = s->cpu->PC;
            s->kim_running_user = false;
            kim1_nmi(s);
        }
        return;
    }
}

uint32_t kim1_raw_key_to_action(uint32_t cp) {
    if (cp >= '0' && cp <= '9')
        return 1u << (cp - '0');
    if (cp >= 'a' && cp <= 'f')
        return 1u << (10 + cp - 'a');
    if (cp >= 'A' && cp <= 'F')
        return 1u << (10 + cp - 'A');
    switch (cp) {
    case '<': return KIM1_ACT_AD;
    case '>': return KIM1_ACT_DA;
    case 'p': case 'P': return KIM1_ACT_PC;
    case '+': return KIM1_ACT_PLUS;
    case 'g': case 'G': return KIM1_ACT_GO;
    case 's': case 'S': return KIM1_ACT_ST;
    case 'r': case 'R': return KIM1_ACT_RS;
    default: return 0;
    }
}

static void kim1_set_a_nz(Kim1State *s, uint8_t v) {
    s->cpu->A = v;
    s->cpu->P = (uint8_t)((s->cpu->P & ~(MOS6502_P_N | MOS6502_P_Z))
             | (v == 0 ? MOS6502_P_Z : 0)
             | (v & 0x80u ? MOS6502_P_N : 0));
}

void kim1_panel_refresh(Kim1State *s) {
    uint8_t data = kim1_mem_read(s->kim_panel_addr, s);
    s->ram[0xFB] = (uint8_t)(s->kim_panel_addr >> 8);
    s->ram[0xFA] = (uint8_t)s->kim_panel_addr;
    s->ram[0xF9] = data;
    kim1_update_monitor_display(s);
}

static void kim1_display_blank(Kim1State *s) {
    for (int i = 0; i < KIM1_NUM_DIGITS; i++)
        s->seg_cache[i] = 0;
}

void kim1_panel_command(Kim1State *s, uint8_t key) {
    if (s->kim_running_user && key != 0x15 && key != 0x16)
        return;

    if (key <= 0x0F) {
        if (s->kim_address_mode) {
            s->kim_panel_addr = (uint16_t)((s->kim_panel_addr << 4) | key);
        } else {
            uint8_t data = (uint8_t)((kim1_mem_read(s->kim_panel_addr, s) << 4) | key);
            kim1_mem_write(s->kim_panel_addr, data, s);
        }
        kim1_panel_refresh(s);
        return;
    }

    switch (key) {
    case 0x10: /* AD */
        s->kim_address_mode = true;
        kim1_panel_refresh(s);
        break;
    case 0x11: /* DA */
        s->kim_address_mode = false;
        kim1_panel_refresh(s);
        break;
    case 0x12: /* + */
        s->kim_panel_addr++;
        kim1_panel_refresh(s);
        break;
    case 0x13: /* GO */
        s->kim_saved_pc = s->kim_panel_addr;
        s->cpu->PC = s->kim_panel_addr;
        s->kim_running_user = true;
        kim1_display_blank(s);
        break;
    case 0x14: /* PC */
        s->kim_panel_addr = s->kim_saved_pc;
        s->kim_address_mode = true;
        kim1_panel_refresh(s);
        break;
    default:
        break;
    }
}

uint8_t kim1_hex_to_segments(uint8_t v) {
    static const uint8_t segs[16] = {
        0x3Fu, /* 0: a b c d e f     */
        0x06u, /* 1: b c             */
        0x5Bu, /* 2: a b d e g       */
        0x4Fu, /* 3: a b c d g       */
        0x66u, /* 4: b c f g         */
        0x6Du, /* 5: a c d f g       */
        0x7Du, /* 6: a c d e f g     */
        0x07u, /* 7: a b c           */
        0x7Fu, /* 8: a b c d e f g   */
        0x6Fu, /* 9: a b c d f g     */
        0x77u, /* A: a b c e f g     */
        0x7Cu, /* b: c d e f g       */
        0x39u, /* C: a d e f         */
        0x5Eu, /* d: b c d e g       */
        0x79u, /* E: a d e f g       */
        0x71u, /* F: a e f g         */
    };
    return segs[v & 0x0Fu];
}

void kim1_update_monitor_display(Kim1State *s) {
    uint8_t fb = s->ram[0xFB];
    uint8_t fa = s->ram[0xFA];
    uint8_t f9 = s->ram[0xF9];

    s->seg_cache[0] = kim1_hex_to_segments(fb >> 4);
    s->seg_cache[1] = kim1_hex_to_segments(fb);
    s->seg_cache[2] = kim1_hex_to_segments(fa >> 4);
    s->seg_cache[3] = kim1_hex_to_segments(fa);
    s->seg_cache[4] = kim1_hex_to_segments(f9 >> 4);
    s->seg_cache[5] = kim1_hex_to_segments(f9);
    s->display_dirty = true;
}

/* The ROM page's reads ($1800-$1FFF in every 8K block) at the first bytes
 * of the monitor's routines, which run here instead: SCANDS and AK (the
 * display, a key down?), GETKEY, DUMPT and LOADT (the tape), and with a
 * serial terminal OUTCH and GETCH.  A trap sets PC and the CPU is handed a
 * NOP (the machine's kim1_rom_r8()); it goes on from PC, so that must be
 * the first byte of an instruction (the routine's RTS, mostly). */
bool kim1_rom_trap(Kim1State *s, uint16_t a) {
    if (a == 0x1F1Fu) {
        if (!s->kim_running_user)
            kim1_update_monitor_display(s);
        s->cpu->PC = 0x1F45u;   /* SCANDS's JMP AK */
        return true;
    }
    if (a == 0x1EFEu) {
        kim1_set_a_nz(s, s->kim_key_pending ? 0xFFu : 0x00u);
        s->cpu->PC = 0x1F18u;   /* AK's RTS */
        return true;
    }
    if (a == 0x1F6Au) {
        kim1_set_a_nz(s, s->kim_key_pending ? s->kim_key_number : 0x15u);
        s->kim_key_pending = false;
        s->cpu->PC = 0x1F90u;   /* GETKEY's RTS */
        return true;
    }
    /* DUMPT: CPU about to execute at $1800 - save memory block to tape */
    if (a == 0x1800u) {
        kim1_tape_save(s);
        s->cpu->PC = 0x1C4Fu;
        return true;
    }
    /* LOADT: CPU about to execute at $1873 - load tape into memory */
    if (a == 0x1873u) {
        kim1_tape_load(s);
        s->cpu->PC = 0x1C4Fu;
        return true;
    }
    /* OUTCH: CPU about to execute at $1EA0 - output char in A to serial terminal */
    if (s->serial && a == 0x1EA0u) {
        s->serial->write_byte(s->serial->ud, s->cpu->A);
        s->cpu->PC = 0x1ED3u;   /* skip to OUTCH's RTS */
        return true;
    }
    /* GETCH: CPU about to execute at $1E5A - read char from serial terminal (blocking) */
    if (s->serial && a == 0x1E5Au) {
        while (!s->serial->key_available(s->serial->ud)) {
            s->serial->poll(s->serial->ud);
            if (s->serial->should_quit(s->serial->ud)) break;
            if (s->display) {
                gemu_display_poll(s->display);
                if (gemu_display_should_quit(s->display)) break;
                kim1_present(s);
            }
            gemu_sleep_ms(1);
        }
        kim1_set_a_nz(s, s->serial->read_byte(s->serial->ud));
        s->cpu->PC = 0x1E87u;   /* skip to GETCH's RTS */
        return true;
    }
    return false;
}
