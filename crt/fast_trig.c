/* The cos/sin tables of fast_trig.h. */
#include "fast_trig.h"

float ntsc_trig_cos_lut[NTSC_TRIG_LUT_SIZE];
float ntsc_trig_sin_lut[NTSC_TRIG_LUT_SIZE];
static bool ready;

void ntsc_trig_lut_init(void) {
    if (ready) return;
    for (int i = 0; i < NTSC_TRIG_LUT_SIZE; i++) {
        double theta = 2.0 * M_PI * i / NTSC_TRIG_LUT_SIZE;
        ntsc_trig_cos_lut[i] = (float)cos(theta);
        ntsc_trig_sin_lut[i] = (float)sin(theta);
    }
    ready = true;
}
