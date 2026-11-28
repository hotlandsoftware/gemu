/* The IBM-compatible VGA's save state: see vga_ibm_state.h. */
#include "vga_ibm_state.h"
#include "gemu/dev/state.h"

#define M(member) (ok &= GEMU_STATE_MEMBER(d, prefix, v, member))

/* VgaIbm, in order: all of it (plain data). */
bool vga_ibm_state_add(GemuDevice *d, const char *prefix, VgaIbm *v) {
    bool ok = true;
    M(vram); M(seq_index); M(seq); M(crtc_index); M(crtc); M(gc_index); M(gc);
    M(attr_index); M(attr); M(attr_flipflop);
    M(dac); M(dac_read_index); M(dac_write_index); M(dac_read_sub); M(dac_write_sub); M(dac_mask);
    M(misc_output); M(latch); M(retrace_toggle);
    return ok;
}
