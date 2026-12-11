#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include "um6578.h"
#include "gemu/dev/space_cache.h"
#include "mos6502_dev.h"
#include "apu2a03_state.h"
#include "ppu_sh6578_state.h"
#include "gemu/dev/device.h"
#include "gemu/dev/line.h"
#include "gemu/dev/option.h"
#include "gemu/dev/scheduler.h"
#include "gemu/dev/screen.h"
#include "gemu/dev/space.h"
#include "gemu/dev/state.h"
#include "gemu/dev/stream.h"
#include "gemu/screendump.h"
#include "gemu/util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ── Input action table ─────────────────────────────────────────────────── */

/* Names/keys match nes_actions[] in machine_nes.c exactly (same physical
 * device, same gemu.ini [nes-controller] section - see .ini_section below). */
static const GemuActionDef um6578_actions[UM6578_NUM_ACTIONS] = {
    { "A",      GEMU_ACTION(UM6578_ACT_A),      "z"           },
    { "B",      GEMU_ACTION(UM6578_ACT_B),      "x"           },
    { "Select", GEMU_ACTION(UM6578_ACT_SELECT), "Right Shift" },
    { "Start",  GEMU_ACTION(UM6578_ACT_START),  "Return"      },
    { "Up",     GEMU_ACTION(UM6578_ACT_UP),     "Up"          },
    { "Down",   GEMU_ACTION(UM6578_ACT_DOWN),   "Down"        },
    { "Left",   GEMU_ACTION(UM6578_ACT_LEFT),   "Left"        },
    { "Right",  GEMU_ACTION(UM6578_ACT_RIGHT),  "Right"       },
};

/* MAME's nes_sh6578 INPUT_PORTS: bit0=Button2(B), bit1=Button1(A), bit2=Select,
 * bit3=Start, bit4=Up, bit5=Down, bit6=Left, bit7=Right - all IP_ACTIVE_HIGH
 * (1 = pressed, shifted out directly, no inversion). */
static uint8_t um6578_joypad_byte(uint32_t held) {
    uint8_t v = 0;
    if (held & GEMU_ACTION(UM6578_ACT_B))      v |= 0x01u;
    if (held & GEMU_ACTION(UM6578_ACT_A))      v |= 0x02u;
    if (held & GEMU_ACTION(UM6578_ACT_SELECT)) v |= 0x04u;
    if (held & GEMU_ACTION(UM6578_ACT_START))  v |= 0x08u;
    if (held & GEMU_ACTION(UM6578_ACT_UP))     v |= 0x10u;
    if (held & GEMU_ACTION(UM6578_ACT_DOWN))   v |= 0x20u;
    if (held & GEMU_ACTION(UM6578_ACT_LEFT))   v |= 0x40u;
    if (held & GEMU_ACTION(UM6578_ACT_RIGHT))  v |= 0x80u;
    return v;
}

static GemuPointerState um6578_pointer_state(Um6578State *s) {
    if (s->mouse_synth_active) {
        return (GemuPointerState){
            .x = s->mouse_synth_x,
            .y = s->mouse_synth_y,
            .button = s->mouse_synth_left,
            .right_button = s->mouse_synth_right,
        };
    }
    if (!s->display) return (GemuPointerState){ .x = -1, .y = -1 };
    return gemu_display_get_pointer(s->display);
}

static void um6578_queue_ps2_mouse_packet(Um6578State *s, int dx, int dy,
                                          bool left, bool right);

/* Legacy Subor-style $4016 mouse reply. Connie-chan uses the PS/2 stream
 * below after reset, so this path idles once streaming is enabled. */
static uint32_t um6578_subor_mouse_word(Um6578State *s) {
    uint32_t v = (1u << 21);                    /* E: some real units keep this always set */
    if (s->mouse_stream_enabled)
        return v;

    GemuPointerState ptr = um6578_pointer_state(s);

    int dx = ptr.rel_x;
    int dy = ptr.rel_y;
    if (dx == 0 && dy == 0) {
        if (ptr.x < 0 || ptr.y < 0) return v;
        dx = s->mouse_legacy_have_pos ? ptr.x - s->mouse_legacy_px : 0;
        dy = s->mouse_legacy_have_pos ? ptr.y - s->mouse_legacy_py : 0;
    }
    if (ptr.x >= 0 && ptr.y >= 0) {
        s->mouse_legacy_px = ptr.x;
        s->mouse_legacy_py = ptr.y;
        s->mouse_legacy_have_pos = true;
    }
    bool left = ptr.button || ptr.pressed;
    bool right = ptr.right_button || ptr.right_pressed;
    if (s->trace_io && (dx != 0 || dy != 0 || left || right))
        fprintf(stderr,
                "um6578: mouse sample (legacy $4016) x=%d y=%d rel=%d,%d dx=%d dy=%d left=%d right=%d pc=%04X\n",
                ptr.x, ptr.y, ptr.rel_x, ptr.rel_y, dx, dy,
                left ? 1 : 0, right ? 1 : 0, s->cpu->PC);

    int ax = dx < 0 ? -dx : dx;
    int ay = dy < 0 ? -dy : dy;
    if (ax > 127) ax = 127;
    if (ay > 127) ay = 127;

    if (left)               v |= (1u << 23); /* left button */
    if (right)              v |= (1u << 22); /* right button */
    if (dy < 0) v |= (1u << 19);              /* up */
    if (dy > 0) v |= (1u << 18);              /* down */
    if (dx < 0) v |= (1u << 17);              /* left */
    if (dx > 0) v |= (1u << 16);              /* right */
    v |= ((uint32_t)ax & 0x7Fu) << 8;         /* X magnitude, bits 14-8 */
    v |= ((uint32_t)ay & 0x7Fu);              /* Y magnitude, bits 6-0 */
    return v;
}

/* ── IRQ mux ($4032/4033) ────────────────────────────────────────────────── */

#define UM6578_IRQ_TIMER    0x80u
#define UM6578_IRQ_MOUSE    0x40u
#define UM6578_IRQ_KEYBOARD 0x20u

static void um6578_irq_line(Um6578State *s, bool level);
static void um6578_nmi_line(Um6578State *s);
static void um6578_banks_moved(Um6578State *s);

static void irq_recompute(Um6578State *s) {
    um6578_irq_line(s, (s->irq_pending & (uint8_t)~s->irq_mask) != 0);
}

static void irq_raise(Um6578State *s, uint8_t bit) {
    s->irq_pending |= bit;
    irq_recompute(s);
}

static bool mouse_queue_empty(const Um6578State *s) {
    return s->mouse_qhead == s->mouse_qtail;
}

static void mouse_queue_push(Um6578State *s, uint8_t v) {
    uint8_t next = (uint8_t)((s->mouse_qtail + 1u) & 0x0Fu);
    if (next == s->mouse_qhead)
        s->mouse_qhead = (uint8_t)((s->mouse_qhead + 1u) & 0x0Fu);
    s->mouse_queue[s->mouse_qtail] = v;
    s->mouse_qtail = next;
}

static uint8_t mouse_queue_pop(Um6578State *s) {
    if (mouse_queue_empty(s)) return 0xFFu;
    uint8_t v = s->mouse_queue[s->mouse_qhead];
    s->mouse_qhead = (uint8_t)((s->mouse_qhead + 1u) & 0x0Fu);
    if (mouse_queue_empty(s)) {
        s->irq_pending &= (uint8_t)~UM6578_IRQ_KEYBOARD;
        irq_recompute(s);
    } else {
        irq_raise(s, UM6578_IRQ_KEYBOARD);
    }
    return v;
}

static void mouse_queue_byte(Um6578State *s, uint8_t v) {
    mouse_queue_push(s, v);
    irq_raise(s, UM6578_IRQ_KEYBOARD);
}

static void mouse_set_command_response(Um6578State *s, const uint8_t *bytes, uint8_t len) {
    if (len > sizeof(s->mouse_cmd_resp))
        len = (uint8_t)sizeof(s->mouse_cmd_resp);
    memcpy(s->mouse_cmd_resp, bytes, len);
    s->mouse_cmd_resp_len = len;
    s->mouse_cmd_resp_pos = 0;
}

static void mouse_maybe_queue_command_response(Um6578State *s) {
    if (s->mouse_cmd_resp_pos >= s->mouse_cmd_resp_len || !mouse_queue_empty(s))
        return;
    mouse_queue_byte(s, s->mouse_cmd_resp[s->mouse_cmd_resp_pos++]);
}

static int clamp_ps2_delta(int v) {
    if (v < -127) return -127;
    if (v > 127) return 127;
    return v;
}

static void um6578_queue_ps2_mouse_packet(Um6578State *s, int dx, int dy,
                                          bool left, bool right) {
    if (dx == 0 && dy == 0 &&
        left == s->mouse_prev_left && right == s->mouse_prev_right)
        return;

    int ps2_dx = clamp_ps2_delta(dx);
    int ps2_dy = clamp_ps2_delta(-dy); /* host Y grows downward; PS/2 Y grows upward */
    uint8_t flags = 0x08u;
    if (left) flags |= 0x01u;
    if (right) flags |= 0x02u;
    if (ps2_dx < 0) flags |= 0x10u;
    if (ps2_dy < 0) flags |= 0x20u;
    if (dx < -127 || dx > 127) flags |= 0x40u;
    if (-dy < -127 || -dy > 127) flags |= 0x80u;

    mouse_queue_push(s, flags);
    mouse_queue_push(s, (uint8_t)ps2_dx);
    mouse_queue_push(s, (uint8_t)ps2_dy);
    if (s->trace_io)
        fprintf(stderr, "um6578: queue mouse ps2 %02X %02X %02X dx=%d dy=%d pc=%04X\n",
                flags, (uint8_t)ps2_dx, (uint8_t)ps2_dy, dx, dy, s->cpu->PC);
    s->mouse_prev_left = left;
    s->mouse_prev_right = right;
    /* Connie-chan services PS/2 bytes through the keyboard byte IRQ. */
    irq_raise(s, UM6578_IRQ_KEYBOARD);
}

static void um6578_mouse_device_command(Um6578State *s, uint8_t val) {
    if (s->trace_io)
        fprintf(stderr, "um6578: mouse cmd %02X pc=%04X\n", val, s->cpu->PC);

    if (s->mouse_param_cmd) {
        static const uint8_t ack[] = { 0xFAu };
        mouse_set_command_response(s, ack, (uint8_t)sizeof(ack));
        s->mouse_param_cmd = 0;
        return;
    }

    switch (val) {
    case 0xFF: /* Reset */
    {
        static const uint8_t reset_resp[] = { 0xFAu, 0xAAu, 0x00u };
        s->mouse_stream_enabled = true;
        s->mouse_prev_left = false;
        s->mouse_prev_right = false;
        s->mouse_have_pos = false;
        s->mouse_legacy_have_pos = false;
        s->mouse_qhead = s->mouse_qtail = 0;
        s->irq_pending &= (uint8_t)~UM6578_IRQ_KEYBOARD;
        irq_recompute(s);
        mouse_set_command_response(s, reset_resp, (uint8_t)sizeof(reset_resp));
        break;
    }
    case 0xF4: /* Enable data reporting */
    {
        static const uint8_t ack[] = { 0xFAu };
        s->mouse_stream_enabled = true;
        mouse_set_command_response(s, ack, (uint8_t)sizeof(ack));
        break;
    }
    case 0xF5: /* Disable data reporting */
    {
        static const uint8_t ack[] = { 0xFAu };
        s->mouse_stream_enabled = false;
        mouse_set_command_response(s, ack, (uint8_t)sizeof(ack));
        break;
    }
    case 0xF3: /* Set sample rate, parameter follows */
    case 0xE8: /* Set resolution, parameter follows */
    {
        static const uint8_t ack[] = { 0xFAu };
        s->mouse_param_cmd = val;
        mouse_set_command_response(s, ack, (uint8_t)sizeof(ack));
        break;
    }
    case 0xF2: /* Read device type */
    {
        static const uint8_t type_resp[] = { 0xFAu, 0x00u };
        mouse_set_command_response(s, type_resp, (uint8_t)sizeof(type_resp));
        break;
    }
    default:
    {
        static const uint8_t ack[] = { 0xFAu };
        mouse_set_command_response(s, ack, (uint8_t)sizeof(ack));
        break;
    }
    }
}

/* Sample the display pointer (local mouse or VNC) once per frame and queue
 * PS/2 packets when Connie-chan's byte parser is ready for a new movement packet. */
static void um6578_mouse_frame_tick(Um6578State *s) {
    if (!s->mouse_stream_enabled)
        return;
    if (s->ram_lo[0x36] != 0 || s->ram_lo[0x37] != 1 || !mouse_queue_empty(s))
        return;

    GemuPointerState ptr = um6578_pointer_state(s);

    int dx = ptr.rel_x;
    int dy = ptr.rel_y;
    if (dx == 0 && dy == 0) {
        if (!s->mouse_synth_active)
            return;
        dx = s->mouse_have_pos ? ptr.x - s->mouse_px : 0;
        dy = s->mouse_have_pos ? ptr.y - s->mouse_py : 0;
    }
    if (ptr.x >= 0 && ptr.y >= 0) {
        s->mouse_px = ptr.x;
        s->mouse_py = ptr.y;
        s->mouse_have_pos = true;
    }
    bool left = ptr.button || ptr.pressed;
    bool right = ptr.right_button || ptr.right_pressed;
    if (dx == 0 && dy == 0 && left == s->mouse_prev_left && right == s->mouse_prev_right)
        return;
    if (s->trace_io && (dx != 0 || dy != 0 || left || right))
        fprintf(stderr,
                "um6578: mouse port sample x=%d y=%d rel=%d,%d dx=%d dy=%d left=%d right=%d\n",
                ptr.x, ptr.y, ptr.rel_x, ptr.rel_y, dx, dy,
                left ? 1 : 0, right ? 1 : 0);
    um6578_queue_ps2_mouse_packet(s, dx, dy, left, right);
}

/* ── Timer ($4034/4035/4036) ─────────────────────────────────────────────── */

static void timer_tick(Um6578State *s) {
    if (!(s->timer_ctrl & 0x80)) return; /* E: not enabled */
    uint8_t prescale = s->timer_ctrl & 0x07;
    s->timer_prescale_acc++;
    if (s->timer_prescale_acc < (1u << prescale)) return;
    s->timer_prescale_acc = 0;

    if (s->timer_count == 0) {
        irq_raise(s, UM6578_IRQ_TIMER);
        if (s->timer_ctrl & 0x40) /* R: repeat */
            s->timer_count = s->timer_preset;
        else
            s->timer_ctrl &= (uint8_t)~0x80; /* one-shot: clear E on underflow */
    } else {
        s->timer_count--;
    }
}

static void timer_maybe_tick(Um6578State *s, bool is_scanline_edge) {
    bool source_is_scanline = (s->timer_ctrl & 0x20) != 0; /* S bit */
    if (source_is_scanline == is_scanline_edge)
        timer_tick(s);
}

/* ── CPU bus ─────────────────────────────────────────────────────────────── */

static uint8_t um6578_read(uint16_t addr, void *ud);
static void    um6578_write(uint16_t addr, uint8_t val, void *ud);
static uint8_t um6578_decode_read(uint16_t addr, void *ud);
static void    um6578_decode_write(uint16_t addr, uint8_t val, void *ud);

static bool um6578_mouse_ram_addr(uint16_t addr) {
    switch (addr) {
    case 0x06: case 0x07: case 0x08: case 0x09:
    case 0x28: case 0x29: case 0x2a: case 0x2b:
    case 0x2c: case 0x2d: case 0x2e: case 0x2f:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x38:
    case 0x60: case 0x67:
    case 0x68: case 0x69: case 0x6a: case 0x6b:
    case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        return true;
    default:
        return false;
    }
}

static uint8_t bank_read(Um6578State *s, int bank, uint16_t offset) {
    uint32_t address = (offset & 0x0FFFu) | ((uint32_t)s->bankswitch[bank] << 12);
    return address < s->rom_size ? s->rom[address] : 0xFFu;
}

static void bank_write(Um6578State *s, int bank, uint16_t offset, uint8_t val) {
    uint32_t address = (offset & 0x0FFFu) | ((uint32_t)s->bankswitch[bank] << 12);
    if (address < s->rom_size) s->rom[address] = val;
}

static void do_dma(Um6578State *s) {
    if (!(s->dma_control & 0x80)) return;

    uint16_t source = (uint16_t)(s->dma_source[0] | (s->dma_source[1] << 8));
    uint16_t dest   = (uint16_t)(s->dma_dest[0]   | (s->dma_dest[1]   << 8));
    uint16_t length = (uint16_t)(s->dma_length[0] | (s->dma_length[1] << 8));

    for (int i = 0; i <= (int)length; i++) {
        uint8_t data;
        if (source & 0x8000) {
            uint32_t trueaddr = (uint32_t)(source & 0x7FFFu) | ((uint32_t)(s->dma_bank & 0x1F) * 0x8000u);
            data = trueaddr < s->rom_size ? s->rom[trueaddr] : 0xFFu;
        } else {
            data = um6578_read((uint16_t)(source & 0x7FFFu), s);
        }

        if (s->dma_control & 0x20)
            um6578_write((uint16_t)dest, data, s);
        else
            s->ppu.vram[dest] = data;

        source++;
        dest++;
    }
}

static uint8_t um6578_decode_read(uint16_t addr, void *ud) {
    Um6578State *s = ud;

    if (addr < 0x2000) return s->ram_lo[addr];
    if (addr >= 0x2000 && addr <= 0x2007) return ppu_sh6578_read(&s->ppu, (uint8_t)addr);
    if (addr == 0x2008) return ppu_sh6578_read_ext(&s->ppu);
    if (addr >= 0x2040 && addr <= 0x207F) return ppu_sh6578_palette_read(&s->ppu, (uint8_t)(addr - 0x2040));

    if (addr == 0x4015) return apu2a03_read(&s->apu, addr);
    if (addr == 0x4016) {
        uint8_t v;
        if (s->io_mouse_active) {
            v = (uint8_t)((s->iolatch >> 23) & 1u); /* mouse: MSB (bit23) first */
            s->iolatch <<= 1;
        } else {
            v = (uint8_t)(s->iolatch & 1u);         /* standard pad: LSB first */
            s->iolatch >>= 1;
        }
        if (s->trace_4016)
            fprintf(stderr, "um6578: read  $4016 -> %02X pc=%04X mouse=%d latch=%06X\n",
                    v, s->cpu->PC, s->io_mouse_active ? 1 : 0,
                    (unsigned)(s->iolatch & 0xFFFFFFu));
        return v;
    }
    if (addr == 0x4017) return 0; /* IN1: unused on every title we support */
    if (addr == 0x4020) {
        uint8_t v = mouse_queue_pop(s);
        if (s->trace_io)
            fprintf(stderr, "um6578: read  $4020 -> %02X pc=%04X\n", v, s->cpu->PC);
        return v; /* keyboard/mouse byte queue; empty reads as 0xFF */
    }
    if (addr == 0x4026) {
        uint8_t v = 0xFFu; /* EXT/status lines idle high; mouse buttons arrive in PS/2 packets */
        if (s->trace_io)
            fprintf(stderr, "um6578: read  $4026 -> %02X pc=%04X\n", v, s->cpu->PC);
        return v;
    }
    if (addr == 0x4033) {
        if (s->trace_io && s->irq_pending &&
            (s->trace_timer || (s->irq_pending & (UM6578_IRQ_MOUSE | UM6578_IRQ_KEYBOARD)) != 0))
            fprintf(stderr, "um6578: read  $4033 -> %02X pc=%04X\n", s->irq_pending, s->cpu->PC);
        return s->irq_pending;
    }
    if (addr == 0x4036) return s->timer_count;

    if (addr >= 0x4040 && addr <= 0x4047) return s->bankswitch[addr - 0x4040];
    if (addr >= 0x4048 && addr <= 0x404F) {
        switch (addr - 0x4048) {
        case 0: return s->dma_control & 0x7Fu;
        case 1: return s->dma_bank;
        case 2: return s->dma_source[0];
        case 3: return s->dma_source[1];
        case 4: return s->dma_dest[0];
        case 5: return s->dma_dest[1];
        case 6: return s->dma_length[0];
        case 7: return s->dma_length[1];
        }
    }

    if (addr >= 0x5000 && addr <= 0x7FFF) return s->ram_hi[addr - 0x5000];
    if (addr >= 0x8000) return bank_read(s, (addr - 0x8000) >> 12, addr);

    return 0xFF;
}

static void um6578_decode_write(uint16_t addr, uint8_t val, void *ud) {
    Um6578State *s = ud;

    if (addr < 0x2000) {
        if (s->trace_mouse_state && um6578_mouse_ram_addr(addr) && s->ram_lo[addr] != val)
            fprintf(stderr, "um6578: z%02X <- %02X pc=%04X\n", addr, val, s->cpu->PC);
        s->ram_lo[addr] = val;
        return;
    }
    if (addr >= 0x2000 && addr <= 0x2007) { ppu_sh6578_write(&s->ppu, (uint8_t)addr, val); return; }
    if (addr == 0x2008) { ppu_sh6578_write_ext(&s->ppu, val); return; }
    if (addr >= 0x2040 && addr <= 0x207F) { ppu_sh6578_palette_write(&s->ppu, (uint8_t)(addr - 0x2040), val); return; }

    if (addr == 0x4014) {
        uint8_t page[256];
        uint16_t base = (uint16_t)(val << 8);
        for (int i = 0; i < 256; i++) page[i] = um6578_read((uint16_t)(base + i), s);
        ppu_sh6578_oam_dma(&s->ppu, page);
        return;
    }
    if (addr == 0x4016) {
        bool has_pad   = s->cfg->n_ports > 0 && s->cfg->ports[0] == NES_DEVICE_CONTROLLER;
        bool has_mouse = s->cfg->n_ports > 0 && s->cfg->ports[0] == NES_DEVICE_MOUSE;
        if ((s->prev_io & 1) && !(val & 1)) {
            if (has_mouse) {
                s->io_mouse_active = true;
                s->iolatch = um6578_subor_mouse_word(s);
            } else {
                s->io_mouse_active = false;
                s->iolatch = has_pad ? um6578_joypad_byte(s->held_actions) : 0;
            }
            if (s->trace_4016)
                fprintf(stderr, "um6578: latch $4016 pc=%04X mouse=%d value=%06X\n",
                        s->cpu->PC, s->io_mouse_active ? 1 : 0,
                        (unsigned)(s->iolatch & 0xFFFFFFu));
        }
        if (s->trace_4016)
            fprintf(stderr, "um6578: write $4016 <- %02X pc=%04X\n", val, s->cpu->PC);
        s->prev_io = val;
        return;
    }
    if (addr >= 0x4000 && addr <= 0x4017) { apu2a03_write(&s->apu, addr, val); return; }

    if (addr == 0x4020) {
        if (s->trace_io)
            fprintf(stderr, "um6578: write $4020 <- %02X pc=%04X\n", val, s->cpu->PC);
        return; /* keyboard-related write, unmodelled */
    }
    if (addr == 0x4021) {
        if (s->cfg->n_ports > 0 && s->cfg->ports[0] == NES_DEVICE_MOUSE) {
            um6578_mouse_device_command(s, val);
        } else if (s->trace_io) {
            fprintf(stderr, "um6578: write $4021 <- %02X pc=%04X\n", val, s->cpu->PC);
        }
        return;
    }
    if (addr == 0x4022) {
        if (s->trace_io)
            fprintf(stderr, "um6578: write $4022 <- %02X pc=%04X\n", val, s->cpu->PC);
        if (val == 0x80 && s->cfg->n_ports > 0 && s->cfg->ports[0] == NES_DEVICE_MOUSE &&
            !(s->cpu->PC >= 0xDCF1 && s->cpu->PC <= 0xDD50))
            mouse_maybe_queue_command_response(s);
        return;
    }
    if (addr == 0x4026) {
        if (s->trace_io)
            fprintf(stderr, "um6578: write $4026 <- %02X pc=%04X\n", val, s->cpu->PC);
        return; /* EXT write: stub */
    }
    if (addr == 0x4027) return; /* DAC data register: unmodelled */
    if (addr == 0x4031) return; /* startup protection sequence: logging-only upstream too */
    if (addr == 0x4032) {
        if (s->trace_io &&
            (s->trace_timer || (s->irq_pending & (UM6578_IRQ_MOUSE | UM6578_IRQ_KEYBOARD)) != 0))
            fprintf(stderr, "um6578: write $4032 <- %02X pc=%04X pending=%02X\n",
                    val, s->cpu->PC, s->irq_pending);
        s->irq_mask = val;
        s->irq_pending &= (uint8_t)~val; /* a 1 bit acknowledges (clears) that pending line */
        irq_recompute(s);
        if (!mouse_queue_empty(s))
            irq_raise(s, UM6578_IRQ_KEYBOARD);
        return;
    }
    if (addr == 0x4034) {
        if (s->trace_io)
            fprintf(stderr, "um6578: write $4034 <- %02X pc=%04X\n", val, s->cpu->PC);
        s->timer_ctrl = val;
        s->timer_prescale_acc = 0;
        return;
    }
    if (addr == 0x4035) {
        if (s->trace_io)
            fprintf(stderr, "um6578: write $4035 <- %02X pc=%04X\n", val, s->cpu->PC);
        s->timer_preset = val;
        s->timer_count = val; /* writing the preset also resets the live count */
        return;
    }

    if (addr >= 0x4040 && addr <= 0x4047) {
        s->bankswitch[addr - 0x4040] = val;
        um6578_banks_moved(s);
        return;
    }
    if (addr >= 0x4048 && addr <= 0x404F) {
        switch (addr - 0x4048) {
        case 0: s->dma_control = val; do_dma(s); break;
        case 1: s->dma_bank = val; break;
        case 2: s->dma_source[0] = val; break;
        case 3: s->dma_source[1] = val; break;
        case 4: s->dma_dest[0] = val; break;
        case 5: s->dma_dest[1] = val; break;
        case 6: s->dma_length[0] = val; break;
        case 7: s->dma_length[1] = val; break;
        }
        return;
    }

    if (addr >= 0x5000 && addr <= 0x7FFF) { s->ram_hi[addr - 0x5000] = val; return; }
    if (addr >= 0x8000) { bank_write(s, (addr - 0x8000) >> 12, addr, val); return; }
}

static uint8_t um6578_apu_mem_read(uint16_t addr, void *ud) {
    return um6578_read(addr, ud);
}

/* ── Input: local display actions (VNC input is merged in by the display) ── */

static void um6578_handle_keys(Um6578State *s, uint32_t held) {
    if (s->display) {
        s->held_actions = held;
    } else {
        s->held_actions = 0;
    }

    if (s->input_inject_frames > 0) {
        s->held_actions |= s->input_inject_mask;
        s->input_inject_frames--;
    } else {
        s->input_inject_mask = 0;
    }
}

/* ── Screendump ──────────────────────────────────────────────────────────── */

static bool um6578_screendump(void *ud, const char *path) {
    Um6578State *s = ud;
    return gemu_screendump_argb(path, s->ppu.pixels_argb,
                                SH6578_WIDTH, SH6578_HEIGHT);
}

static bool parse_int_token(const char **p, int *out) {
    while (**p == ' ' || **p == '\t') (*p)++;
    if (!**p) return false;

    char *end = NULL;
    long v = strtol(*p, &end, 0);
    if (end == *p) return false;
    *out = (int)v;
    *p = end;
    return true;
}

static bool parse_button_token(const char **p, const char *name) {
    size_t n = strlen(name);
    while (**p == ' ' || **p == '\t') (*p)++;
    if (strncasecmp(*p, name, n) != 0)
        return false;
    char c = (*p)[n];
    if (c && c != ' ' && c != '\t')
        return false;
    *p += n;
    return true;
}

static GemuMonCmd um6578_cmd_mouseclear(GemuMonitor *mon, const char *args, void *ud) {
    Um6578State *s = ud;
    if (*args) {
        gemu_monitor_printf(mon, "usage: mouseclear\n");
        return GEMU_MON_NONE;
    }
    s->mouse_synth_active = false;
    s->mouse_have_pos = false;
    s->mouse_legacy_have_pos = false;
    gemu_monitor_printf(mon, "mouse: using host pointer\n");
    return GEMU_MON_NONE;
}

/* mouse <x> <y> [left] [right] [none]  /  mousemove <dx> <dy> [left] [right] [none] */
static void um6578_mouse_command(GemuMonitor *mon, Um6578State *s, const char *args,
                                 bool relative) {
    const char *p = args;
    const char *usage = relative ? "usage: mousemove <dx> <dy> [left] [right] [none]\n"
                                 : "usage: mouse <x> <y> [left] [right] [none]\n";
    int x = 0, y = 0;
    if (!parse_int_token(&p, &x) || !parse_int_token(&p, &y)) {
        gemu_monitor_printf(mon, "%s", usage);
        return;
    }

    bool left = s->mouse_synth_left;
    bool right = s->mouse_synth_right;
    while (true) {
        if (parse_button_token(&p, "left")) {
            left = true;
        } else if (parse_button_token(&p, "right")) {
            right = true;
        } else if (parse_button_token(&p, "none")) {
            left = right = false;
        } else {
            break;
        }
    }
    while (*p == ' ' || *p == '\t') p++;
    if (*p) {
        gemu_monitor_printf(mon, "%s", usage);
        return;
    }

    bool was_synthetic = s->mouse_synth_active;
    if (relative && was_synthetic) {
        x += s->mouse_synth_x;
        y += s->mouse_synth_y;
    }
    if (!was_synthetic) {
        s->mouse_px = x;
        s->mouse_py = y;
        s->mouse_have_pos = true;
        s->mouse_legacy_px = x;
        s->mouse_legacy_py = y;
        s->mouse_legacy_have_pos = true;
    }
    s->mouse_synth_active = true;
    s->mouse_synth_x = x;
    s->mouse_synth_y = y;
    s->mouse_synth_left = left;
    s->mouse_synth_right = right;
    gemu_monitor_printf(mon, "mouse: x=%d y=%d left=%d right=%d\n",
                        x, y, left ? 1 : 0, right ? 1 : 0);
}

static GemuMonCmd um6578_cmd_mouse(GemuMonitor *mon, const char *args, void *ud) {
    um6578_mouse_command(mon, ud, args, false);
    return GEMU_MON_NONE;
}

static GemuMonCmd um6578_cmd_mousemove(GemuMonitor *mon, const char *args, void *ud) {
    um6578_mouse_command(mon, ud, args, true);
    return GEMU_MON_NONE;
}

static GemuMonCmd um6578_cmd_mousestate(GemuMonitor *mon, const char *args, void *ud) {
    Um6578State *s = ud;
    if (*args) {
        gemu_monitor_printf(mon, "usage: mousestate\n");
        return GEMU_MON_NONE;
    }

    gemu_monitor_printf(mon, "mouse-state: host=%s x=%d y=%d left=%d right=%d stream=%d q=%u/%u\n",
           s->mouse_synth_active ? "synthetic" : "display",
           s->mouse_synth_x, s->mouse_synth_y,
           s->mouse_synth_left ? 1 : 0, s->mouse_synth_right ? 1 : 0,
           s->mouse_stream_enabled ? 1 : 0,
           (unsigned)s->mouse_qhead, (unsigned)s->mouse_qtail);
    gemu_monitor_printf(mon, "mouse-state: z20=%02X z21=%02X bounds x=%02X..%02X y=%02X..%02X pos=%02X,%02X parsed=%02X/%02X/%02X last=%02X/%02X changed=%02X hist=%02X idx=%02X raw=%02X stage=%02X busy=%02X flag=%02X\n",
           s->ram_lo[0x20], s->ram_lo[0x21],
           s->ram_lo[0x28], s->ram_lo[0x2a],
           s->ram_lo[0x29], s->ram_lo[0x2b],
           s->ram_lo[0x2c], s->ram_lo[0x2d],
           s->ram_lo[0x31], s->ram_lo[0x32], s->ram_lo[0x33],
           s->ram_lo[0x2f], s->ram_lo[0x60],
           s->ram_lo[0x2e], s->ram_lo[0x68], s->ram_lo[0x67],
           s->ram_lo[0x35], s->ram_lo[0x37], s->ram_lo[0x36], s->ram_lo[0x30]);
    return GEMU_MON_NONE;
}

static GemuMonCmd um6578_cmd_sendkey(GemuMonitor *mon, const char *args, void *ud) {
    Um6578State *s = ud;
    const char *p = args;

    uint32_t btn = 0;
    if      (strncasecmp(p, "a",      1) == 0 && (p[1] < 'a' || p[1] > 'z')) btn = GEMU_ACTION(UM6578_ACT_A);
    else if (strncasecmp(p, "b",      1) == 0 && (p[1] < 'a' || p[1] > 'z')) btn = GEMU_ACTION(UM6578_ACT_B);
    else if (strncasecmp(p, "start",  5) == 0) btn = GEMU_ACTION(UM6578_ACT_START);
    else if (strncasecmp(p, "select", 6) == 0) btn = GEMU_ACTION(UM6578_ACT_SELECT);
    else if (strncasecmp(p, "up",     2) == 0) btn = GEMU_ACTION(UM6578_ACT_UP);
    else if (strncasecmp(p, "down",   4) == 0) btn = GEMU_ACTION(UM6578_ACT_DOWN);
    else if (strncasecmp(p, "left",   4) == 0) btn = GEMU_ACTION(UM6578_ACT_LEFT);
    else if (strncasecmp(p, "right",  5) == 0) btn = GEMU_ACTION(UM6578_ACT_RIGHT);
    if (!btn) {
        gemu_monitor_printf(mon, "sendkey: unknown button (a b start select up down left right)\n");
        return GEMU_MON_NONE;
    }

    while (*p && *p != ' ' && *p != '\t') p++;
    while (*p == ' ' || *p == '\t') p++;
    int frames = (*p >= '1' && *p <= '9') ? (int)strtol(p, NULL, 10) : 5;
    s->input_inject_mask = btn;
    s->input_inject_frames = frames;
    gemu_monitor_printf(mon, "sendkey: holding 0x%08X for %d frame(s)\n", btn, frames);
    return GEMU_MON_NONE;
}

/* Monitor memory view: work RAM, banked ROM and the bank/DMA registers.
 * PPU, APU, controller, mouse-queue and IRQ/timer I/O return false. */
static bool um6578_mon_read(void *ud, uint64_t addr, uint8_t *val) {
    Um6578State *s = ud;
    if (addr > 0xFFFF) return false;
    if (addr < 0x2000) { *val = s->ram_lo[addr]; return true; }
    if (addr >= 0x4040 && addr <= 0x4047) { *val = s->bankswitch[addr - 0x4040]; return true; }
    if (addr >= 0x4048 && addr <= 0x404F) {
        switch (addr - 0x4048) {
        case 0: *val = s->dma_control & 0x7Fu; break;
        case 1: *val = s->dma_bank;      break;
        case 2: *val = s->dma_source[0]; break;
        case 3: *val = s->dma_source[1]; break;
        case 4: *val = s->dma_dest[0];   break;
        case 5: *val = s->dma_dest[1];   break;
        case 6: *val = s->dma_length[0]; break;
        default: *val = s->dma_length[1]; break;
        }
        return true;
    }
    if (addr >= 0x5000 && addr <= 0x7FFF) { *val = s->ram_hi[addr - 0x5000]; return true; }
    if (addr >= 0x8000) { *val = bank_read(s, (int)((addr - 0x8000) >> 12), (uint16_t)addr); return true; }
    return false;
}

/* Writes go to work RAM only. */
static bool um6578_mon_write(void *ud, uint64_t addr, uint8_t val) {
    Um6578State *s = ud;
    if (addr < 0x2000) { s->ram_lo[addr] = val; return true; }
    if (addr >= 0x5000 && addr <= 0x7FFF) { s->ram_hi[addr - 0x5000] = val; return true; }
    return false;
}

static void um6578_mon_cpu_state(void *ud, char *buf, size_t len) {
    const Um6578State *s = ud;
    mos6502_format_state(s->cpu, buf, len);
}

/* ── PPU/CPU cycle sync ──────────────────────────────────────────────────── */

static void um6578_sync_ppu(Um6578State *s, uint64_t cpu_cycle) {
    while (s->ppu_synced_cpu_cycle < cpu_cycle) {
        s->ppu_synced_cpu_cycle++;

        timer_maybe_tick(s, false); /* Timer source = CPU M2 */

        ppu_sh6578_tick(&s->ppu);
        if (s->ppu.nmi_pending) {
            um6578_nmi_line(s);
            s->ppu.nmi_pending = false;
        }
        if (s->ppu.scanline_tick) {
            s->ppu.scanline_tick = false;
            timer_maybe_tick(s, true); /* Timer source = Scanline */
        }
        if (s->ppu.dirty)
            return;
    }
}

/* ── Create / destroy ────────────────────────────────────────────────────── */

/* ── The core machine (stage M7) ─────────────────────────────────────────────
 * board (um6578-board): RAM, the bank registers, DMA, the IRQ mux, the
 * timer, the controller port and the mouse's protocol; cpu (mos6502): the
 * machine's executor at 1,789,773 Hz, the APU and PPU brought up to each
 * instruction (um6578_step_insn); ppu (sh6578-ppu); apu (um6578-apu, the
 * 2A03's); cart (um6578-cart): the ROM image, which the banks can write.
 * Lines: the board's "irq" (the IRQ mux) to the CPU's irq; the PPU's
 * "nmi" (VBlank) to its nmi.
 * The bus, "program": RAM at $0000 and $5000; the PPU's page ($2000-$207F)
 * and the I/O page ($4000-$404F) through the board's decoder; the eight 4K
 * banks at $8000 as memory windows on the image (read and write, as the
 * banks allow), re-pointed when a bank register changes, over the decoder
 * for a bank past the image's end.  Anything else reads $FF.
 * The PPU's frame ends a run (the executor's done hook); the PPU's ARGB
 * frame is its screen; the APU's samples its stream, through the mixer. */
typedef struct Um6578Core {
    GemuMachine *machine;
    GemuDevice  *board, *cpu, *ppu, *apu, *cart;
    GemuSpace   *bus;
    GemuSpaceCache       cache;
    GemuMapping *bank_map[8];
    uint8_t     *bank_ptr[8];
    GemuLine    *irq, *nmi;
    GemuScreen  *screen;
    GemuStream  *sound;
} Um6578Core;

#define UM6578_EXEC_HZ 1789773u

static void um6578_irq_line(Um6578State *s, bool level) {
    if (s->core) gemu_line_set(s->core->irq, level);
}
static void um6578_nmi_line(Um6578State *s) {
    gemu_line_pulse(s->core->nmi);
}

static uint8_t um6578_read(uint16_t addr, void *ud) {
    Um6578State *s = ud;
    return gemu_space_cache_read8(&s->core->cache, addr);
}
static void um6578_write(uint16_t addr, uint8_t val, void *ud) {
    Um6578State *s = ud;
    gemu_space_cache_write8(&s->core->cache, addr, val);
}

static uint8_t page_r(void *ud, uint64_t off) {          /* $2000 and $4000 pages */
    return um6578_decode_read((uint16_t)off, ud);
}
static void page_w(void *ud, uint64_t off, uint8_t v) {
    um6578_decode_write((uint16_t)off, v, ud);
}
static uint8_t ppu_r(void *ud, uint64_t off) { return page_r(ud, 0x2000u + off); }
static void ppu_w(void *ud, uint64_t off, uint8_t v) { page_w(ud, 0x2000u + off, v); }
static uint8_t io_r(void *ud, uint64_t off) { return page_r(ud, 0x4000u + off); }
static void io_w(void *ud, uint64_t off, uint8_t v) { page_w(ud, 0x4000u + off, v); }
static uint8_t banks_r(void *ud, uint64_t off) { return page_r(ud, 0x8000u + off); }
static void banks_w(void *ud, uint64_t off, uint8_t v) { page_w(ud, 0x8000u + off, v); }
static const GemuHandlers ppu_handlers   = { .r8 = ppu_r, .w8 = ppu_w };
static const GemuHandlers io_handlers    = { .r8 = io_r, .w8 = io_w };
static const GemuHandlers banks_handlers = { .r8 = banks_r, .w8 = banks_w };

/* The eight 4K windows: where each bank register points, if its whole page
 * is in the image. */
static void um6578_banks_moved(Um6578State *s) {
    Um6578Core *c = s->core;
    if (!c || !c->bus) return;
    for (int i = 0; i < 8; i++) {
        uint32_t at = (uint32_t)s->bankswitch[i] << 12;
        uint8_t *p = at + 0x1000u <= s->rom_size ? s->rom + at : NULL;
        if (p == c->bank_ptr[i]) continue;
        if (!c->bank_map[i] && p) {
            c->bank_map[i] = gemu_space_map_ram(c->bus, 0x8000u + 0x1000u * (unsigned)i, 0x1000, p, 0, 1);
            if (c->bank_map[i]) gemu_mapping_set_name(c->bank_map[i], "ROM bank");
        } else if (c->bank_map[i]) {
            if (p) gemu_mapping_set_ptr(c->bank_map[i], p);
            gemu_mapping_enable(c->bank_map[i], p != NULL);
        }
        c->bank_ptr[i] = p;
    }
}

static bool um6578_bus_build(Um6578State *s) {
    Um6578Core *c = s->core;
    GemuSpace *b = c->bus = gemu_space_new(c->machine, "program", 16, 8, GEMU_LITTLE_ENDIAN);
    if (!b) return false;
    c->cache.space = b;
    bool ok = gemu_space_map_ram(b, 0x0000, 0x2000, s->ram_lo, 0, 0) &&
              gemu_space_map(b, 0x2000, 0x80, &ppu_handlers, s, 0, 0) &&
              gemu_space_map(b, 0x4000, 0x50, &io_handlers, s, 0, 0) &&
              gemu_space_map_ram(b, 0x5000, 0x3000, s->ram_hi, 0, 0) &&
              gemu_space_map(b, 0x8000, 0x8000, &banks_handlers, s, 0, 0);
    if (ok) um6578_banks_moved(s);
    return ok;
}

static void um6578_board_describe(GemuDevice *d, char *buf, size_t len) {
    const Um6578State *s = *(Um6578State **)d->priv;
    snprintf(buf, len, "frame %llu; banks %02X %02X %02X %02X %02X %02X %02X %02X\n"
             "IRQ mux: pending %02X, mask %02X; timer %02X (preset %02X, control %02X)",
             (unsigned long long)s->frame, s->bankswitch[0], s->bankswitch[1], s->bankswitch[2],
             s->bankswitch[3], s->bankswitch[4], s->bankswitch[5], s->bankswitch[6], s->bankswitch[7],
             s->irq_pending, s->irq_mask, s->timer_count, s->timer_preset, s->timer_ctrl);
}
static void um6578_ppu_describe(GemuDevice *d, char *buf, size_t len) {
    const Sh6578Ppu *p = &(*(Um6578State **)d->priv)->ppu;
    snprintf(buf, len, "frame %llu, scanline %d\nCTRL %02X  MASK %02X  STATUS %02X  ext %02X  v %04X",
             (unsigned long long)p->frame, p->scanline, p->ppuctrl, p->ppumask, p->ppustatus,
             p->colsel_pntstart, p->v);
}
static void um6578_apu_describe(GemuDevice *d, char *buf, size_t len) {
    const Apu2a03 *a = &(*(Um6578State **)d->priv)->apu;
    snprintf(buf, len, "%s; channels %s%s%s%s%s", a->audio_dev ? "sound on" : "silent",
             a->ch_en[0] ? "P1 " : "", a->ch_en[1] ? "P2 " : "", a->ch_en[2] ? "T " : "",
             a->ch_en[3] ? "N " : "", a->ch_en[4] ? "DMC" : "");
}
static void um6578_cart_describe(GemuDevice *d, char *buf, size_t len) {
    const Um6578State *s = *(Um6578State **)d->priv;
    snprintf(buf, len, "%u KB image", (unsigned)(s->rom_size / 1024u));
}

static void um6578_board_post_load(GemuDevice *d);
#define UM_TYPE(var, tname, tdesc, describe_fn) \
    static const GemuDeviceType var = { .name = tname, .desc = tdesc, \
        .size = sizeof(Um6578State *), .describe = describe_fn }
static const GemuDeviceType um6578_board_type = {
    .name = "um6578-board", .desc = "UMC UM6578 system (RAM, banks, DMA, IRQs, timer, ports)",
    .size = sizeof(Um6578State *), .describe = um6578_board_describe, .post_load = um6578_board_post_load,
};
UM_TYPE(um6578_ppu_type, "sh6578-ppu", "SH6578 PPU", um6578_ppu_describe);
UM_TYPE(um6578_apu_type, "um6578-apu", "2A03-compatible APU (UM6578's)", um6578_apu_describe);
UM_TYPE(um6578_cart_type, "um6578-cart", "UM6578 cartridge image", um6578_cart_describe);

/* "info": the image's size.  A state for another is refused. */
static void cart_info_save(void *ud, GemuStateWriter *w) {
    gemu_state_write_u32(w, ((Um6578State *)ud)->rom_size);
}
static bool cart_info_check(void *ud, GemuStateReader *r) {
    uint32_t size;
    if (gemu_state_left(r) != 4 || !gemu_state_read_u32(r, &size)) {
        gemu_state_refuse(r, "um6578 cartridge: bad info item");
        return false;
    }
    if (size != ((Um6578State *)ud)->rom_size) {
        gemu_state_refuse(r, "um6578 cartridge: the state is for a %u KB image; this one is %u KB",
                          size / 1024u, ((Um6578State *)ud)->rom_size / 1024u);
        return false;
    }
    return true;
}
static bool cart_info_load(void *ud, GemuStateReader *r) { return cart_info_check(ud, r); }

#define B(field) ok &= GEMU_STATE_MEMBER(d, "", s, field)
/* The board's state.  Not saved: the host's input (held_actions, the
 * pointer's positions, injection), the trace switches, the configuration. */
static bool um6578_board_state(Um6578State *s, GemuDevice *d) {
    bool ok = true;
    B(ram_lo); B(ram_hi); B(bankswitch);
    B(dma_control); B(dma_bank); B(dma_source); B(dma_dest); B(dma_length);
    B(irq_mask); B(irq_pending);
    B(timer_ctrl); B(timer_preset); B(timer_count); B(timer_prescale_acc);
    B(mouse_synth_active); B(mouse_synth_x); B(mouse_synth_y); B(mouse_synth_left);
    B(mouse_synth_right); B(mouse_prev_left); B(mouse_prev_right); B(mouse_stream_enabled);
    B(mouse_param_cmd); B(mouse_cmd_resp); B(mouse_cmd_resp_len); B(mouse_cmd_resp_pos);
    B(mouse_queue); B(mouse_qhead); B(mouse_qtail);
    B(prev_io); B(iolatch); B(io_mouse_active); B(ppu_synced_cpu_cycle); B(frame);
    return ok;
}
#undef B

/* After a load: the bank windows; unsent samples dropped. */
static void um6578_board_post_load(GemuDevice *d) {
    Um6578State *s = *(Um6578State **)d->priv;
    um6578_banks_moved(s);
    s->apu.frame_n = 0;
}

static void um6578_step_insn(Um6578State *s);
static bool um6578_stop_before(void *ud) {
    Um6578State *s = ud;
    return gemu_monitor_check_exec(s->monitor, s->cpu->PC);
}
static void um6578_insn(void *ud) { um6578_step_insn(ud); }
static bool um6578_stop_after(void *ud) {
    return gemu_monitor_is_paused(((Um6578State *)ud)->monitor);
}
static bool um6578_done(void *ud) { return ((Um6578State *)ud)->ppu.dirty; }

static void um6578_screen_update(void *ud, GemuBitmap *bmp, const GemuRect *clip) {
    const Um6578State *s = ud;
    for (int y = clip->y0; y < clip->y1; y++)
        memcpy(bmp->pix + (size_t)y * (size_t)bmp->stride, s->ppu.pixels_argb + (size_t)y * SH6578_WIDTH,
               SH6578_WIDTH * sizeof(uint32_t));
}

/* The APU's samples as the mixer asks (as the NES's stream). */
static void um6578_sound_update(void *ud, float *const *out, unsigned n) {
    Um6578State *s = ud;
    Apu2a03 *a = &s->apu;
    unsigned have = (unsigned)a->frame_n, take = n < have ? n : have;
    memcpy(out[0], a->frame_buf, take * sizeof(float));
    float last = take ? out[0][take - 1] : (have ? a->frame_buf[0] : 0.0f);
    for (unsigned i = take; i < n; i++) out[0][i] = last;
    if (take < have) memmove(a->frame_buf, a->frame_buf + take, (have - take) * sizeof(float));
    a->frame_n = (int)(have - take);
}
static void um6578_sound_out(void *ud, const float *samples, size_t frames) {
    gemu_audio_queue(ud, samples, frames);
}

static GemuDevice *um6578_part(Um6578State *s, const GemuDeviceType *t, const char *name, const char *opts) {
    GemuDevice *d = gemu_device_add(s->core->machine, t, name, NULL, opts);
    if (d && t != &gemu_mos6502_type)
        *(Um6578State **)d->priv = s;
    return d;
}

static bool um6578_core_build(Um6578State *s) {
    Um6578Core *c = s->core = calloc(1, sizeof *c);
    if (!c || !(c->machine = gemu_machine_new("um6578")))
        return false;
    /* -M settings: to the parts the XML marks settings="yes" (stage H2) */
    if (!gemu_machine_set_settings(c->machine, s->cfg->machine_opts))
        return false;
    static const char *const variant[] = { "6502", "2a03", "2a07", "6501", "6507" };
    char cpu_opts[32];
    snprintf(cpu_opts, sizeof cpu_opts, "variant=%s", variant[s->cfg->cpu]);
    bool ok = (c->board = um6578_part(s, &um6578_board_type, "board", NULL)) &&
              (c->cpu = um6578_part(s, &gemu_mos6502_type, "cpu", cpu_opts)) &&
              (c->ppu = um6578_part(s, &um6578_ppu_type, "ppu", NULL)) &&
              (c->apu = um6578_part(s, &um6578_apu_type, "apu", NULL)) &&
              (c->cart = um6578_part(s, &um6578_cart_type, "cart", NULL)) &&
              um6578_board_state(s, c->board) && ppu_sh6578_state_add(c->ppu, "", &s->ppu) &&
              apu2a03_state_add(c->apu, "", &s->apu) &&
              gemu_state_add_custom(c->cart, "info", cart_info_save, cart_info_check, cart_info_load, s) &&
              gemu_state_add(c->cart, "image", s->rom, 1, s->rom_size);
    if (!ok) {
        fprintf(stderr, "um6578: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    bool inited = gemu_machine_init(c->machine);
    if (inited) {
        s->cpu = gemu_mos6502(c->cpu);
        s->cpu->mem_read  = um6578_read;
        s->cpu->mem_write = um6578_write;
        s->cpu->mem_ud    = s;
    }
    GemuMos6502Hooks h = { .stop_before = um6578_stop_before, .insn = um6578_insn,
                           .stop_after = um6578_stop_after, .done = um6578_done, .ud = s };
    ok = inited && um6578_bus_build(s) && gemu_mos6502_exec(c->cpu, UM6578_EXEC_HZ, &h) &&
         (c->irq = gemu_line_out(c->board, "irq")) && gemu_line_connect(c->irq, c->cpu, "irq", 0) &&
         (c->nmi = gemu_line_out(c->ppu, "nmi")) && gemu_line_connect(c->nmi, c->cpu, "nmi", 0) &&
         (c->screen = gemu_screen_new(c->ppu, "screen")) &&
         gemu_screen_set_size(c->screen, SH6578_WIDTH, SH6578_HEIGHT) &&
         (c->sound = gemu_stream_new(c->apu, "sound", 1, APU2A03_SAMPLE_RATE, um6578_sound_update, s));
    if (ok) {
        gemu_screen_set_update(c->screen, um6578_screen_update, s);
        gemu_mixer_set_output(c->machine, APU2A03_SAMPLE_RATE, 1,
                              s->apu.audio_dev ? um6578_sound_out : NULL, s->apu.audio_dev);
    }
    if (!ok || !gemu_machine_start(c->machine)) {
        fprintf(stderr, "um6578: core machine: %s\n", gemu_machine_error(c->machine)[0]
                ? gemu_machine_error(c->machine) : "a device couldn't be added");
        return false;
    }
    gemu_monitor_attach_machine(s->monitor, c->machine, "program");
    return true;
}

static void um6578_core_free(Um6578State *s) {
    if (!s->core) return;
    gemu_machine_free(s->core->machine);
    free(s->core);
    s->core = NULL;
}

/* One frame: the machine run until the PPU finishes one (or something
 * stops it), a frame's cycles at a time; the frame's sound out through the
 * mixer. */
static void um6578_frame(Um6578State *s) {
    Um6578Core *c = s->core;
    s->ppu.dirty = false;
    uint64_t cycles = (uint64_t)UM6578_LINES_TOTAL * 114u + 1u;
    do {
        gemu_machine_run_until(c->machine, gemu_machine_time(c->machine) +
                               gemu_clocks(UM6578_EXEC_HZ, cycles));
    } while (!s->ppu.dirty && gemu_mos6502_ended(c->cpu) != GEMU_MOS6502_STOPPED);
    gemu_mixer_run(c->machine);
    if (s->ppu.dirty) {
        gemu_screen_frame_begin(c->screen);
        s->frame++;
    }
}

/* ── The controller port: device_add / device_del and Input > Port ───────
 * A pad or the Subor mouse on $4016 (the machine reads cfg->ports[0] as it
 * goes). */

/* The window's input for what's plugged in.  The pad is the NES's standard
 * controller: it shares its gemu.ini section (and the "nes-controller"
 * heading of the binding screen) rather than having a machine-specific one;
 * the mouse captures the host pointer. */
static void um6578_input_cfg(const MosConfig *cfg, GemuDisplayConfig *in) {
    bool has_pad   = cfg->n_ports > 0 && cfg->ports[0] == NES_DEVICE_CONTROLLER;
    bool has_mouse = cfg->n_ports > 0 && cfg->ports[0] == NES_DEVICE_MOUSE;
    in->actions         = um6578_actions;
    in->n_actions       = UM6578_NUM_ACTIONS;
    in->ini_section     = has_pad ? "nes-controller" : "um6578";
    in->capture_pointer = has_mouse;
}

static const char *const um6578_port_devs[] = { "nes-controller", "subor-mouse", NULL };

static bool um6578_port_plug(void *ud, int port, const char *driver, char *err, size_t err_len) {
    (void)port; (void)err; (void)err_len;
    Um6578State *s = ud;
    MosConfig *cfg = (MosConfig *)s->cfg;   /* the setup's, not a constant */
    cfg->ports[0] = !driver ? NES_DEVICE_NONE
                  : strcmp(driver, "nes-controller") == 0 ? NES_DEVICE_CONTROLLER
                  : NES_DEVICE_MOUSE;
    if (cfg->n_ports < 1) cfg->n_ports = 1;
    /* a mouse plugged in starts as one just powered on */
    s->mouse_qhead = s->mouse_qtail = 0;
    s->mouse_stream_enabled = false;
    s->mouse_have_pos = s->mouse_legacy_have_pos = false;
    s->mouse_cmd_resp_len = s->mouse_cmd_resp_pos = 0;
    s->mouse_param_cmd = 0;
    if (s->display) {
        GemuDisplayConfig in = { 0 };
        um6578_input_cfg(cfg, &in);
        gemu_display_set_input(s->display, &in);
    }
    return true;
}

static void um6578_port_register(Um6578State *s) {
    const MosConfig *cfg = s->cfg;
    NesDeviceType t = cfg->n_ports > 0 ? cfg->ports[0] : NES_DEVICE_NONE;
    GemuInputPort port = {
        .name = "port1", .label = "Port", .drivers = um6578_port_devs,
        .ud = s, .plug = um6578_port_plug,
    };
    snprintf(port.driver, sizeof port.driver, "%s",
             t == NES_DEVICE_CONTROLLER ? "nes-controller"
             : t == NES_DEVICE_MOUSE    ? "subor-mouse" : "");
    gemu_monitor_register_input_port(s->monitor, &port);
}

Um6578State *um6578_create(const MosConfig *cfg) {
    Um6578State *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->cfg = cfg;
    const char *trace_io = getenv("GEMU_UM6578_TRACE_IO");
    s->trace_io = trace_io != NULL;
    s->trace_4016 = trace_io && (strcmp(trace_io, "4016") == 0 || strcmp(trace_io, "all") == 0);
    s->trace_timer = trace_io && strcmp(trace_io, "all") == 0;
    s->trace_mouse_state = getenv("GEMU_UM6578_TRACE_MOUSE") != NULL;

    const char *rom_path = NULL;
    for (int i = 0; i < cfg->n_roms; i++) {
        if (cfg->roms[i].region && !strcmp(cfg->roms[i].region, "maincpu")) {
            rom_path = cfg->roms[i].path;
            break;
        }
    }
    if (!rom_path) {
        fprintf(stderr, "um6578: missing ROM - use -rom roms/um6578\n");
        free(s);
        return NULL;
    }

    FILE *f = fopen(rom_path, "rb");
    if (!f) {
        fprintf(stderr, "um6578: cannot open '%s'\n", rom_path);
        free(s);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz <= 0 || (uint32_t)sz > UM6578_ROM_MAX) {
        fprintf(stderr, "um6578: '%s' has invalid size %ld\n", rom_path, sz);
        fclose(f);
        free(s);
        return NULL;
    }
    s->rom = malloc((size_t)sz);
    if (!s->rom || fread(s->rom, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "um6578: read error on '%s'\n", rom_path);
        fclose(f);
        free(s->rom);
        free(s);
        return NULL;
    }
    fclose(f);
    s->rom_size = (uint32_t)sz;

    ppu_sh6578_init(&s->ppu, UM6578_CPU_HZ, UM6578_REFRESH_HZ, UM6578_LINES_TOTAL, UM6578_VBLANK_LINE);

    s->monitor = gemu_monitor_create();
    if (!s->monitor) { free(s->rom); free(s); return NULL; }
    gemu_monitor_set_screendump_cb(s->monitor, um6578_screendump, s);
    gemu_monitor_bind(s->monitor, "mouse", um6578_cmd_mouse, s);
    gemu_monitor_bind(s->monitor, "mousemove", um6578_cmd_mousemove, s);
    gemu_monitor_bind(s->monitor, "mouseclear", um6578_cmd_mouseclear, s);
    gemu_monitor_bind(s->monitor, "mousestate", um6578_cmd_mousestate, s);
    gemu_monitor_bind(s->monitor, "sendkey", um6578_cmd_sendkey, s);
    gemu_monitor_set_memory(s->monitor, &(GemuMonMemory){
        .read = um6578_mon_read, .write = um6578_mon_write, .ud = s,
        .addr_bits = 16, .big_endian = false });
    gemu_monitor_set_cpu_state_cb(s->monitor, um6578_mon_cpu_state, s);

    if (cfg->sound == MOS_SOUND_2A03) {
        if (!apu2a03_init(&s->apu, (uint32_t)(UM6578_CPU_HZ + 0.5)))
            fprintf(stderr, "um6578: APU audio init failed (continuing silently)\n");
        s->apu.mem_read = um6578_apu_mem_read;
        s->apu.mem_ud   = s;
    }

    for (int i = 0; i < 8; i++) s->bankswitch[i] = (uint8_t)i;
    if (!um6578_core_build(s)) {
        um6578_destroy(s);
        return NULL;
    }

    if (gemu_display_wanted(cfg->display_type)) {
        GemuDisplayConfig in = { 0 };
        um6578_input_cfg(cfg, &in);
        s->display = gemu_display_create(cfg->display_type, &(GemuDisplayConfig){
            .fb_width    = SH6578_WIDTH,
            .monitor     = s->monitor,
            .fb_height   = SH6578_HEIGHT,
            .scale       = cfg->display_scale,
            .renderer    = cfg->display_renderer,
            .actions     = in.actions,
            .n_actions   = in.n_actions,
            .ini_section = in.ini_section,
            .capture_pointer = in.capture_pointer,
        });
    }
    um6578_port_register(s);

    mos6502_reset(s->cpu);
    return s;
}

void um6578_destroy(Um6578State *s) {
    if (!s) return;
    um6578_core_free(s);
    apu2a03_destroy(&s->apu);
    gemu_monitor_destroy(s->monitor);
    gemu_display_destroy(s->display);
    free(s->rom);
    free(s);
}

/* ── Run loop ────────────────────────────────────────────────────────────── */

/* Execute one CPU instruction and bring the APU and PPU up to its cycle. */
static void um6578_step_insn(Um6578State *s) {
    uint64_t prev = s->cpu->cycle_count;
    mos6502_step(s->cpu);
    uint64_t delta = s->cpu->cycle_count - prev;
    for (uint64_t i = 0; i < delta; i++)
        if (s->apu.audio_dev) apu2a03_tick(&s->apu);
    um6578_sync_ppu(s, s->cpu->cycle_count);
}

void um6578_run(Um6578State *s, const MosConfig *cfg) {
    gemu_monitor_start(s->monitor);

    bool quit = false;
    while (!quit) {
        uint32_t held = 0;
        if (s->display) {
            held = gemu_display_poll(s->display);
            if (gemu_display_should_quit(s->display)) break;
            if (gemu_display_reset_requested(s->display)) {
                gemu_display_clear_flags(s->display);
                for (int i = 0; i < 8; i++) s->bankswitch[i] = (uint8_t)i;
                um6578_banks_moved(s);
                mos6502_reset(s->cpu);
            }
        }

        GemuMonCmd cmd;
        while ((cmd = gemu_monitor_poll(s->monitor)) != GEMU_MON_NONE) {
            if (cmd == GEMU_MON_QUIT) {
                if (cfg->no_shutdown) gemu_monitor_shutdown_or_pause(s->monitor, true);
                else { quit = true; break; }
            } else if (cmd == GEMU_MON_RESET) {
                for (int i = 0; i < 8; i++) s->bankswitch[i] = (uint8_t)i;
                um6578_banks_moved(s);
                mos6502_reset(s->cpu);
            } else if (cmd == GEMU_MON_STEP) {
                for (uint32_t n = gemu_monitor_step_count(s->monitor); n; n--)
                    um6578_step_insn(s);
            }
        }
        if (quit) break;
        if (s->display) gemu_display_set_paused(s->display, gemu_monitor_is_paused(s->monitor));

        um6578_handle_keys(s, held);
        um6578_mouse_frame_tick(s);

        bool paused = gemu_monitor_is_paused(s->monitor);
        if (!paused) um6578_frame(s);

        if (s->display) {
            const GemuBitmap *b = gemu_screen_render(s->core->screen);
            gemu_display_render(s->display, b->pix, b->width, b->height);
        }

        /* Pace to the machine's time; paused, a frame's delay. */
        if (!paused) {
            gemu_machine_pace(s->core->machine, 0);
        } else {
            gemu_machine_pace_reset(s->core->machine);
            gemu_sleep_ms(1000u / 60u);
        }
    }

    gemu_monitor_stop(s->monitor);
    printf("um6578: %llu frames, %llu cpu cycles\n",
           (unsigned long long)s->frame, (unsigned long long)s->cpu->cycle_count);
}
