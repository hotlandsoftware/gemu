/* Save-state registration for the LSI53C895A and its targets: see
 * lsi53c895a.h. */
#include "storage/lsi53c895a.h"
#include "gemu/dev/state.h"

#include <stdio.h>

#define M(obj, member) (ok &= GEMU_STATE_MEMBER(d, prefix, obj, member))

static bool target_add(GemuDevice *d, const char *prefix, ScsiTarget *t) {
    /* Not registered: drive (host pointer), cdrom/debug/id (configuration). */
    bool ok = true;
    M(t, opcode); M(t, dir); M(t, status); M(t, media); M(t, discard);
    M(t, len); M(t, pos); M(t, offset); M(t, buf);
    M(t, sense_key); M(t, asc); M(t, ascq);
    return ok;
}

bool lsi53c895a_state_add(GemuDevice *d, const char *prefix, Lsi53c895a *s) {
    /* Not registered: wiring and targets (host pointers), debug. */
    bool ok = true;
    M(s, pci); M(s, irq_level);
    M(s, carry); M(s, status); M(s, msg_action); M(s, msg_len); M(s, msg);
    M(s, waiting); M(s, current_lun); M(s, select_tag); M(s, connected_cmd);
    M(s, dma_len);
    M(s, dsa); M(s, temp); M(s, dnad); M(s, dbc);
    M(s, istat0); M(s, istat1); M(s, dcmd); M(s, dstat); M(s, dien);
    M(s, sist0); M(s, sist1); M(s, sien0); M(s, sien1);
    M(s, mbox0); M(s, mbox1); M(s, dfifo); M(s, ctest2); M(s, ctest3);
    M(s, ctest4); M(s, ctest5); M(s, ccntl0); M(s, ccntl1);
    M(s, dsp); M(s, dsps);
    M(s, dmode); M(s, dcntl); M(s, scntl0); M(s, scntl1); M(s, scntl2);
    M(s, scntl3); M(s, sstat0); M(s, sstat1);
    M(s, scid); M(s, sxfer); M(s, socl); M(s, sdid); M(s, ssid); M(s, sfbr);
    M(s, sbcl); M(s, stest1); M(s, stest2); M(s, stest3);
    M(s, sidl); M(s, stime0); M(s, respid0); M(s, respid1); M(s, sbr);
    M(s, mmrs); M(s, mmws); M(s, sfs); M(s, drs); M(s, sbms); M(s, dbms);
    M(s, dnad64); M(s, pmjad1); M(s, pmjad2);
    M(s, rbc); M(s, ua); M(s, ia); M(s, sbc); M(s, csbc); M(s, adder);
    M(s, scratch);
    M(s, script_ram);
    for (unsigned i = 0; i < LSI_MAX_TARGETS; i++) {
        if (!s->targets[i]) continue;
        char p[64];
        snprintf(p, sizeof p, "%starget%u.", prefix, i);
        ok &= target_add(d, p, s->targets[i]);
    }
    return ok;
}
