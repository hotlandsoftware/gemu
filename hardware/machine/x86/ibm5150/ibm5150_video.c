/* The IBM 5150's display adapters: the CGA, MDA, Hercules, EGA and VGA cards
 * (-vga, and -device for a second of the other kind), each on its own monitor,
 * and what the window shows.  The cards' memory as the CPU sees it is in
 * ibm5150_board.h. */
#include "ibm5150_board.h"
#include "pc_video_dev.h"
#include "cgafont8x8.h"
#include "mdafont8x14.h"
#include "gemu/screendump.h"
#include <stdio.h>
#include <string.h>

/* The cards from the configuration: -vga's, and a second of the other kind. */
void ibm5150_video_config(Ibm5150State *s, const X86Config *cfg) {
    s->vga = cfg->vga;
    s->n_heads = 1;
    s->head_card[0] = cfg->vga;
    if (cfg->has_vga2 && cfg->vga2 != cfg->vga) {
        s->head_card[1] = cfg->vga2;
        s->n_heads = 2;
    }
    for (int i = 0; i < s->n_heads; i++) {
        if (s->head_card[i] == X86_VGA_CGA) { s->has_cga = true; continue; }
        if (x86_vga_ega_like(s->head_card[i])) {
            s->has_ega = true;
            s->head_opts[i] = i == 0 ? cfg->vga_opts : cfg->vga2_opts;
            continue;
        }
        bool herc = s->head_card[i] == X86_VGA_HERCULES;
        if (herc) s->has_herc = true;
        else      s->has_mda = true;
        s->head_opts[i] = i == 0 ? cfg->vga_opts : cfg->vga2_opts;   /* checked by the device */
    }
}

/* The display adapters as devices in the slots, each with the monitor it
 * drives (a screen). */
bool ibm5150_video_add(Ibm5150State *s, GemuDevice *isa) {
    for (int i = 0; i < s->n_heads; i++) {
        X86VgaType t = s->head_card[i];
        const char *type = t == X86_VGA_CGA ? "cga" : t == X86_VGA_HERCULES ? "hercules"
                         : t == X86_VGA_EGA ? "ega" : t == X86_VGA_STD ? "vga" : "mda";
        GemuDevice **slot = t == X86_VGA_CGA ? &s->dev_cga : t == X86_VGA_HERCULES ? &s->dev_herc
                          : x86_vga_ega_like(t) ? &s->dev_ega : &s->dev_mda;
        if (!(*slot = ibm5150_add_dev(s, type, type, isa, t == X86_VGA_CGA ? NULL : s->head_opts[i])))
            return false;
    }
    return true;
}

/* The cards' state and screens, once the machine is up. */
void ibm5150_video_bind(Ibm5150State *s) {
    if (s->dev_cga)  s->cga = gemu_cga(s->dev_cga);
    if (s->dev_mda)  s->mda = gemu_mda(s->dev_mda);
    if (s->dev_herc) s->herc = gemu_hercules(s->dev_herc);
    if (s->dev_ega)  s->ega = gemu_ega(s->dev_ega);
    for (int i = 0; i < s->n_heads; i++)
        s->head_screen[i] = gemu_pc_video_screen(s->head_card[i] == X86_VGA_CGA ? s->dev_cga
                                                 : s->head_card[i] == X86_VGA_HERCULES ? s->dev_herc
                                                 : x86_vga_ega_like(s->head_card[i]) ? s->dev_ega
                                                                                  : s->dev_mda);
}

/* The window (-display): one monitor's screen, or both as heads. */
void ibm5150_video_open(Ibm5150State *s, const X86Config *cfg) {
    /* each monitor shows its card's screen, at the screen's size and shape
     * (the MDA's 720x350 filled a 4:3 monitor; CGA's 640x400 is drawn
     * with doubled scanlines and already has its shape) */
    const GemuBitmap *b0 = gemu_screen_render(s->head_screen[0]);
    int aw0, ah0;
    gemu_screen_get_aspect(s->head_screen[0], &aw0, &ah0);
    GemuDisplayConfig dc = {
        .fb_width = b0->width, .fb_height = b0->height,
        .monitor = s->monitor,
        .aspect_w = aw0, .aspect_h = ah0,
        .scale = cfg->display_scale > 0 ? cfg->display_scale : 1, /* 640x400 is big enough at 1x */
        .no_menu = true, /* full keyboard machine - no gamepad-style input menu */
        .capture_pointer = s->has_mouse,
    };
    s->display = gemu_display_create(cfg->display_type, &dc);
    if (s->display && gemu_display_can_render_indexed(s->display))   /* NULL: as ARGB */
        s->shown_px = malloc((size_t)IBM5150_CGA_FB_W * IBM5150_CGA_FB_H > (size_t)MDA_WIDTH * MDA_HEIGHT
                             ? (size_t)IBM5150_CGA_FB_W * IBM5150_CGA_FB_H : (size_t)MDA_WIDTH * MDA_HEIGHT);
    if (s->n_heads > 1) {
        GemuDisplayHead heads[2];
        for (int i = 0; i < 2; i++) {
            bool mda = x86_vga_mono(s->head_card[i]);
            static char names[2][32];
            snprintf(names[i], sizeof(names[i]), "Monitor %d (%s)", i + 1,
                     s->head_card[i] == X86_VGA_HERCULES ? "Hercules" : mda ? "MDA"
                     : s->head_card[i] == X86_VGA_EGA ? "EGA"
                     : s->head_card[i] == X86_VGA_STD ? "VGA" : "CGA");
            const GemuBitmap *b = gemu_screen_render(s->head_screen[i]);
            int aw, ah;
            gemu_screen_get_aspect(s->head_screen[i], &aw, &ah);
            heads[i] = (GemuDisplayHead){
                .name = names[i], .width = b->width, .height = b->height,
                .aspect_w = aw, .aspect_h = ah,
            };
        }
        gemu_display_set_heads(s->display, heads, 2);
    }
}

/* The screen on the monitor the window shows (View menu). */
static GemuScreen *shown_screen(const Ibm5150State *s) {
    int head = s->display ? gemu_display_head(s->display) : 0;
    return s->head_screen[head < s->n_heads ? head : 0];
}

/* The main window's card, as colour numbers: only when what it's drawn
 * from changed (text blinks every 8 frames).  False: not a card drawn so. */
static bool present_indexed(Ibm5150State *s, X86VgaType card) {
    uint8_t regs[sizeof s->shown_regs] = { (uint8_t)card };
    const uint8_t *vram, *crtc;
    size_t vram_size;
    bool text;
    if (card == X86_VGA_CGA) {
        const CgaDevice *c = s->cga;
        regs[1] = c->mode_ctrl, regs[2] = c->color_select;
        crtc = c->crtc, vram = c->vram, vram_size = sizeof c->vram;
        text = !(c->mode_ctrl & 0x02);
        regs[21] = text ? (uint8_t)(c->frame & 24) : 0;
    } else if (card == X86_VGA_MDA) {
        const MdaDevice *m = s->mda;
        regs[1] = m->mode_ctrl, regs[2] = (uint8_t)m->phosphor;
        crtc = m->crtc, vram = m->vram, vram_size = sizeof m->vram;
        regs[21] = (uint8_t)(m->frame & 24);
    } else if (card == X86_VGA_HERCULES) {
        const HerculesDevice *h = s->herc;
        uint8_t mode = (h->config & 0x01) ? h->mode_ctrl : (uint8_t)(h->mode_ctrl & ~0x82);
        regs[1] = mode, regs[2] = (uint8_t)h->phosphor;
        crtc = h->crtc, vram = h->vram + ((mode & 0x80) ? 0x8000 : 0), vram_size = 0x8000;
        regs[21] = (mode & 0x02) ? 0 : (uint8_t)(h->frame & 24);
    } else {
        return false;
    }
    memcpy(regs + 3, crtc, 18);
    if (s->shown && !memcmp(regs, s->shown_regs, sizeof regs) &&
        !memcmp(vram, s->shown_vram, vram_size))
        return true;
    memcpy(s->shown_regs, regs, sizeof regs);
    memcpy(s->shown_vram, vram, vram_size);
    s->shown = true;
    if (card == X86_VGA_CGA) {
        cga_render_px(s->cga, s->shown_px, IBM5150_CGA_FB_W, IBM5150_CGA_FB_H, cgafont8x8);
        gemu_display_render_indexed(s->display, s->shown_px, cga_palette, 0x0F,
                                    IBM5150_CGA_FB_W, IBM5150_CGA_FB_H);
        return true;
    }
    MdaPhosphor phosphor;
    if (card == X86_VGA_MDA) {
        mda_render_px(s->mda, s->shown_px, mdafont8x14);
        phosphor = s->mda->phosphor;
    } else {
        hercules_render_px(s->herc, s->shown_px, mdafont8x14);
        phosphor = s->herc->phosphor;
    }
    mda_palette(phosphor, s->mono_pal);
    s->mono_pal[3] = s->mono_pal[0];
    gemu_display_render_indexed(s->display, s->shown_px, s->mono_pal, 0x03, MDA_WIDTH, MDA_HEIGHT);
    return true;
}

/* Every monitor that's on screen: the main window's, and any detached into
 * a window of its own (View menu). */
void ibm5150_video_present(Ibm5150State *s) {
    int main_head = gemu_display_head(s->display);
    bool indexed = s->shown_px && gemu_display_can_render_indexed(s->display);
    for (int i = 0; i < s->n_heads; i++) {
        if (!gemu_display_head_shown(s->display, i)) continue;
        if (i == main_head) {
            if (indexed && present_indexed(s, s->head_card[i])) continue;
            s->shown = false;   /* the window shows something else */
        }
        const GemuBitmap *b = gemu_screen_render(s->head_screen[i]);
        if (i == main_head && x86_vga_ega_like(s->head_card[i]))
            gemu_display_set_size(s->display, b->width, b->height, 4, 3);   /* the mode's */
        gemu_display_render_head(s->display, i, b->pix, b->width, b->height);
    }
}

bool ibm5150_screendump(void *ud, const char *path) {
    Ibm5150State *s = ud;
    const GemuBitmap *b = gemu_screen_render(shown_screen(s));
    return gemu_screendump_argb(path, b->pix, b->width, b->height);
}

static const char *card_name(X86VgaType t) {
    return t == X86_VGA_MDA ? "MDA (monochrome)" : t == X86_VGA_HERCULES ? "Hercules (monochrome)"
         : t == X86_VGA_EGA ? "EGA" : t == X86_VGA_STD ? "VGA" : "CGA";
}

const char *ibm5150_video_desc(const Ibm5150State *s) {
    static char buf[128];
    if (s->n_heads > 1)
        snprintf(buf, sizeof(buf), "%s + %s, View menu switches monitors",
                 card_name(s->head_card[0]), card_name(s->head_card[1]));
    else
        snprintf(buf, sizeof(buf), "%s", card_name(s->vga));
    return buf;
}
