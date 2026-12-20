#include "cdp1861.h"
#include <string.h>

void cdp1861_init(Cdp1861 *vdc, Cdp1861PixelsFn pixels, void *pixels_ud) {
    memset(vdc, 0, sizeof(*vdc));
    vdc->lines_total = CDP1861_LINES_TOTAL; /* default: NTSC */
    vdc->pixels      = pixels;
    vdc->pixels_ud   = pixels_ud;
}

void cdp1861_dma_out(uint8_t *byte, void *ud) {
    Cdp1861 *vdc = ud;
    if (vdc->pixels)
        vdc->pixels(vdc->pixels_ud, vdc->display_addr / CDP1861_BYTES_PER_LINE,
                    vdc->display_addr % CDP1861_BYTES_PER_LINE, *byte);
    if (++vdc->display_addr >= CDP1861_DISPLAY_W * CDP1861_DISPLAY_H / 8)
        vdc->display_addr = 0;
}

void cdp1861_reset(Cdp1861 *vdc) {
    vdc->line_counter = 0;
    vdc->mcycle       = 0;
    vdc->display_addr = 0;
    vdc->display_on   = false;
    vdc->int_fired    = false;
}

void cdp1861_sync(Cdp1861 *vdc, Cdp1802 *cpu) {
    uint16_t lc = vdc->line_counter;
    uint8_t  mc = vdc->mcycle;

    /*
     * EF1 (EFX pin, active-low): driven LOW (EF=0) during the blanking
     * windows near frame boundaries; HIGH (EF=1) during active display.
     * This is updated every machine cycle.
     */
    {
        bool blanking = (lc >= 60 && lc <= 63) || (lc >= 188 && lc <= 191);
        cpu->EF[0] = !blanking;   /* EF1 = 1 active, 0 blanking */
    }

    /*
     * Interrupt fires at machine cycle 2 of line 62 regardless of the DISP
     * (display_on) state.  Gating it on display_on causes a deadlock
     * on machines (e.g. Pecom 32) where the ISR is the only code that
     * calls INP to assert DISP.  The real chip does hold it back while the
     * display is off, and the VIP's monitor ROM counts on that: it points R1
     * at its interrupt routine just before it turns the display on.
     */
    if (lc == 62 && mc == 2 && (vdc->display_on || !vdc->int_with_display)) {
        cdp1802_request_irq(cpu);
        vdc->int_fired = true;
    }

    /*
     * DMA-out at machine cycle 4 of each active line, but ONLY after the
     * frame interrupt has fired and display is enabled.  This mirrors
     * Emma02's vidInt_ gate - without it the first DMA fires with an
     * uninitialised R[0].
     *
     * The line's place in the frame is fixed here: the CPU finishes its
     * instruction first, so the last bytes can arrive when line_counter has
     * moved on.  (Taken from line_counter as they arrived, a byte after the
     * last line was dropped and the picture moved 8 dots to the left, every
     * other frame.)
     */
    if (vdc->display_on && vdc->int_fired &&
        lc >= CDP1861_FIRST_LINE && lc <= CDP1861_LAST_LINE && mc == 4) {
        vdc->display_addr = (uint16_t)((lc - CDP1861_FIRST_LINE) * CDP1861_BYTES_PER_LINE);
        cdp1802_request_dma_out(cpu, 8, cdp1861_dma_out, vdc);
    }

    if (++vdc->mcycle == CDP1861_MCYCLES_PER_LINE) {
        vdc->mcycle = 0;
        if (++vdc->line_counter == vdc->lines_total)
            vdc->line_counter = 0;
    }
}
