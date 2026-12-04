/* Save-state registration for the standard VGA card: see stdvga.h. */
#include "stdvga.h"
#include "gemu/dev/state.h"

#define M(member) (ok &= GEMU_STATE_MEMBER(d, prefix, s, member))
bool stdvga_state_add(GemuDevice *d, const char *prefix, StdVga *s) {
    /* Not registered: wiring, vga, rom (host pointers) and rom_len (set from
     * the machine's live image by stdvga_set_rom). */
    bool ok = true;
    M(cfg);
    M(vbe_index);
    M(vbe_latch);
    M(vbe);
    M(dac8);
    M(dac8_widx);
    M(dac8_wsub);
    M(dac8_ridx);
    M(dac8_rsub);
    return ok;
}
