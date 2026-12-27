/* The IBM 5150's DIP switches, SW1 and SW2: what the configuration makes
 * them, and the -M ibm5150 settings that override that. */
#include "ibm5150_board.h"
#include "gemu/dev/option.h"
#include <stdio.h>
#include <string.h>

/* DIP switches for the configured RAM.  SW1 bits 2-3 give the planar
 * (motherboard) RAM in 16K steps up to 64K; SW2 counts 32K expansion
 * blocks above that, which the 19OCT81 BIOS reads as a 4-bit count - so
 * 64K + 15 x 32K = 544K is the most it can use.  Bits 4-5 give the
 * display: 80x25 color (CGA), monochrome (MDA), or none - the EGA's
 * (and VGA's) setting: its own BIOS sets the display up.  Diskette drives (bit 0, count in bits 6-7) are
 * added by attach_floppies(); without them POST boots Cassette BASIC. */
uint32_t ibm5150_configure_switches(Ibm5150State *s, uint32_t ram) {
    uint32_t kb = ram >> 10;
    uint32_t planar = kb >= 64 ? 64 : (kb < 16 ? 16 : kb / 16 * 16);
    uint32_t blocks = kb > 64 ? (kb - 64) / 32 : 0;
    if (blocks > 15) blocks = 15;
    s->sw1 = (uint8_t)(((planar / 16 - 1) << 2) |
                       (x86_vga_ega_like(s->vga) ? 0x00 : x86_vga_mono(s->vga) ? 0x30 : 0x20));
    s->sw2 = (uint8_t)blocks;
    return (planar + blocks * 32) << 10;
}

static const char *const switch_onoff[] = { "auto", "on", "off", NULL };
static const char *const switch_display[] = { "auto", "none", "cga40", "cga80", "mono", NULL };
static const GemuOptionDef switch_opts[] = {
    { "floppy", "Diskette drives installed (SW1-1)", GEMU_OPT_CHOICE, "auto", 0, 0, switch_onoff },
    { "fpu", "8087 coprocessor fitted, auto = as -device 8087 (SW1-2)",
      GEMU_OPT_CHOICE, "auto", 0, 0, switch_onoff },
    { "floppies", "Number of diskette drives, 0 = as the drives given (SW1-7/8)",
      GEMU_OPT_INT, "0", 0, 4, NULL },
    { "display", "Display type (SW1-5/6)", GEMU_OPT_CHOICE, "auto", 0, 0, switch_display },
    { "ram-switch", "Memory the switches claim, 16K-544K, 0 = as fitted (SW1-3/4, SW2)",
      GEMU_OPT_SIZE, "0", 0, 544 * 1024, NULL },
    { NULL, NULL, 0, NULL, 0, 0, NULL },
};

/* The switch blocks as a part: their settings are the machine's -M ones. */
const GemuDeviceType ibm5150_switches_type = {
    .name = "ibm5150-switches", .desc = "IBM 5150 DIP switches SW1 and SW2",
    .stateless = true, .options = switch_opts,
};

static bool switches_from(GemuDevice *d, Ibm5150Switches *sw) {
    *sw = (Ibm5150Switches){ -1, -1, -1, -1, -1 };
    int f = gemu_opt_choice(d, "floppy");
    if (f) sw->floppy = f == 1;
    int fpu = gemu_opt_choice(d, "fpu");
    if (fpu) sw->fpu = fpu == 1;
    if (gemu_opt_int(d, "floppies")) sw->floppies = (int)gemu_opt_int(d, "floppies");
    int disp = gemu_opt_choice(d, "display");
    if (disp) sw->display = disp - 1;
    uint64_t ram = gemu_opt_size(d, "ram-switch");
    if (ram) {
        if (ram < 16 * 1024) {
            fprintf(stderr, "gemu: -M ibm5150: ram-switch=16K-544K (what the switches can say)\n");
            return false;
        }
        sw->ram_kb = (long)(ram >> 10);
    }
    return true;
}

/* The switches before the machine is built (the RAM's size follows them):
 * read through the same part on a machine of its own. */
bool ibm5150_parse_switches(const char *opts, Ibm5150Switches *sw) {
    static const GemuDeviceType *const types[] = { &ibm5150_switches_type };
    char set[1][GEMU_OPTS_ROUTE_LEN], why[512];
    if (!gemu_opts_route(opts, types, 1, set, why, sizeof why)) {
        fprintf(stderr, "gemu: -M ibm5150: %s\n", why);
        return false;
    }
    GemuMachine *m = gemu_machine_new("ibm5150-switches");
    GemuDevice *d = m ? gemu_device_add(m, &ibm5150_switches_type, "switches", NULL,
                                        set[0][0] ? set[0] : NULL) : NULL;
    bool ok = d && switches_from(d, sw);
    if (m && !d) fprintf(stderr, "gemu: -M ibm5150: %s\n", gemu_machine_error(m));
    gemu_machine_free(m);
    return ok;
}

/* The switches -M set, over the ones worked out (report: say what they are). */
void ibm5150_apply_switches(Ibm5150State *s, const Ibm5150Switches *sw, bool report) {
    /* SW1-2: as the socket is, unless fpu= says otherwise (on with none
     * fitted: software trusting the switch runs ESC instructions nothing
     * executes) */
    bool fpu = sw->fpu >= 0 ? sw->fpu : s->has_fpu;
    s->sw1 = (uint8_t)((s->sw1 & ~0x02) | (fpu ? 0x02 : 0));
    if (sw->floppy >= 0)   s->sw1 = (uint8_t)((s->sw1 & ~0x01) | sw->floppy);
    if (sw->floppies > 0)  s->sw1 = (uint8_t)((s->sw1 & ~0xC0) | (sw->floppies - 1) << 6);
    if (sw->display >= 0)  s->sw1 = (uint8_t)((s->sw1 & ~0x30) | sw->display << 4);
    if (report) {
        static const char *const disp[] = { "none", "CGA 40x25", "CGA 80x25", "monochrome" };
        printf("gemu: DIP switches: diskettes %s, %d drive(s), 8087 %s, display %s, %u K\n",
               s->sw1 & 1 ? "on" : "off", ((s->sw1 >> 6) & 3) + 1, s->sw1 & 2 ? "on" : "off",
               disp[(s->sw1 >> 4) & 3],
               (((s->sw1 >> 2) & 3) + 1) * 16 + (s->sw2 & 0x1F) * 32);
    }
}
