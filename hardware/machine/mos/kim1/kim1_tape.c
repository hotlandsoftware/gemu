/* The KIM-1's cassette, as the monitor's DUMPT and LOADT - see kim1_tape.h. */
#include "kim1_tape.h"
#include "kim1_board.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* ── Cassette tape I/O ───────────────────────────────────────────────────── *
 *
 * KIM-1 binary tape format (used by DUMPT $1800 / LOADT $1873 routines):
 *   2A  ID  SAL SAH  EAL EAH  <data bytes>  2F  CHKL CHKH  04 04
 *
 * Checksum = SAL+SAH+EAL+EAH + sum(data) masked to 16 bits.
 * Parameters are read/written from RRIOT RAM at $17F5–$17F9.
 * On success: ram[$FA]=$00, ram[$FB]=$00.  On error: $FF, $FF.
 * PC is redirected to $1C4F (MONITR entry) after either op.
 */

#define TAPE_SAL  (s->rriot_002->ram[0x35])   /* $17F5 */
#define TAPE_SAH  (s->rriot_002->ram[0x36])   /* $17F6 */
#define TAPE_EAL  (s->rriot_002->ram[0x37])   /* $17F7 */
#define TAPE_EAH  (s->rriot_002->ram[0x38])   /* $17F8 */
#define TAPE_ID   (s->rriot_002->ram[0x39])   /* $17F9 */

static void tape_ok(Kim1State *s) {
    s->ram[0xFA] = 0x00;
    s->ram[0xFB] = 0x00;
}
static void tape_fail(Kim1State *s, const char *msg) {
    fprintf(stderr, "gemu-kim1: tape: %s\n", msg);
    s->ram[0xFA] = 0xFF;
    s->ram[0xFB] = 0xFF;
}

/* ── WAV cassette encode / decode ──────────────────────────────────────────
 *
 * KIM-1 FSK timing recovered from 6530-003 ROM ($199E short, $19C4 long):
 *   Short burst : 9 cycles,  126 µs half-period  → ~3968 Hz
 *   Long  burst : 6 cycles,  195 µs half-period  → ~2564 Hz
 *   Bit 0 = SSL  |  Bit 1 = SLL  (LSB-first)
 *   Sync leader : 100 × 0x16  then start marker 0x2A
 * On tape a bit is two runs, not three bursts: its short tone (two thirds
 * of the bit for a 0, one third for a 1), then its long tone, the next
 * bit's short tone after.  So the decoder reads a bit as a short run and
 * a long run and compares their lengths, and syncs as the ROM does: bit
 * by bit to a SYN ($16), then characters to the '*' ($2A).
 */

/* ---- encode helpers ---- */
static void kwav_w16(FILE *f, uint16_t v) { fputc(v&0xFF,f); fputc(v>>8,f); }
static void kwav_w32(FILE *f, uint32_t v) { kwav_w16(f,v&0xFFFFu); kwav_w16(f,v>>16); }

#define KWAV_SRATE  44100
#define KWAV_AMP    28000
#define KWAV_HP_S   6       /* short half-period (samples at 44100) */
#define KWAV_HP_L   9       /* long  half-period */
#define KWAV_CY_S   9       /* short burst cycles */
#define KWAV_CY_L   6       /* long  burst cycles */

static void kwav_burst_enc(FILE *f, int ncyc, int hp, int *pol)
{
    for (int h = 0; h < ncyc*2; h++) {
        int16_t s = (int16_t)(*pol * KWAV_AMP);
        for (int i = 0; i < hp; i++) kwav_w16(f, (uint16_t)s);
        *pol = -(*pol);
    }
}
static void kwav_enc_byte(FILE *f, uint8_t byte, int *pol)
{
    for (int b = 0; b < 8; b++) {
        kwav_burst_enc(f, KWAV_CY_S, KWAV_HP_S, pol);
        if ((byte >> b) & 1) {
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
        } else {
            kwav_burst_enc(f, KWAV_CY_S, KWAV_HP_S, pol);
            kwav_burst_enc(f, KWAV_CY_L, KWAV_HP_L, pol);
        }
    }
}

static bool path_ends_wav(const char *p)
{
    size_t n = strlen(p);
    if (n < 4) return false;
    const char *e = p + n - 4;
    return e[0]=='.' &&
           (e[1]=='w'||e[1]=='W') &&
           (e[2]=='a'||e[2]=='A') &&
           (e[3]=='v'||e[3]=='V');
}

static bool kim1_tape_save_wav(Kim1State *s)
{
    FILE *fp = fopen(s->cfg->tape_path, "wb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot write '%s': %s",
                 s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg); return false;
    }
    uint16_t start = (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8));
    uint16_t end   = (uint16_t)(TAPE_EAL | ((uint16_t)TAPE_EAH << 8));
    uint8_t  id    = TAPE_ID;
    uint16_t cksum = (uint16_t)(TAPE_SAL + TAPE_SAH + TAPE_EAL + TAPE_EAH);

    fwrite("RIFF",1,4,fp); long riff_pos = ftell(fp); kwav_w32(fp,0);
    fwrite("WAVE",1,4,fp);
    fwrite("fmt ",1,4,fp); kwav_w32(fp,16);
    kwav_w16(fp,1); kwav_w16(fp,1);               /* PCM, mono */
    kwav_w32(fp,KWAV_SRATE); kwav_w32(fp,KWAV_SRATE*2);
    kwav_w16(fp,2); kwav_w16(fp,16);              /* block align, bps */
    fwrite("data",1,4,fp); long data_pos = ftell(fp); kwav_w32(fp,0);
    long data_start = ftell(fp);

    int pol = 1;
    for (int i = 0; i < 100; i++) kwav_enc_byte(fp, 0x16, &pol);
    kwav_enc_byte(fp, 0x2A,      &pol);
    kwav_enc_byte(fp, id,        &pol);
    kwav_enc_byte(fp, TAPE_SAL,  &pol);
    kwav_enc_byte(fp, TAPE_SAH,  &pol);
    kwav_enc_byte(fp, TAPE_EAL,  &pol);
    kwav_enc_byte(fp, TAPE_EAH,  &pol);
    if (end >= start) {
        for (uint32_t a = start; a <= (uint32_t)end; a++) {
            uint8_t b = kim1_mem_read((uint16_t)a, s);
            cksum = (uint16_t)(cksum + b);
            kwav_enc_byte(fp, b, &pol);
        }
    }
    kwav_enc_byte(fp, 0x2F,         &pol);
    kwav_enc_byte(fp, cksum & 0xFF, &pol);
    kwav_enc_byte(fp, cksum >> 8,   &pol);
    kwav_enc_byte(fp, 0x04, &pol);
    kwav_enc_byte(fp, 0x04, &pol);

    uint32_t dsz = (uint32_t)(ftell(fp) - data_start);
    fseek(fp, data_pos,  SEEK_SET); kwav_w32(fp, dsz);
    fseek(fp, riff_pos,  SEEK_SET); kwav_w32(fp, 36 + dsz);
    fclose(fp);

    printf("gemu-kim1: tape SAVE $%04X-$%04X -> %s (WAV, %.1fs)\n",
           start, end, s->cfg->tape_path, (double)dsz / (KWAV_SRATE*2));
    tape_ok(s);
    return true;
}

/* ---- decode helpers ---- */
typedef struct {
    FILE    *fp;
    uint32_t sr;
    int      ch, bps;
    float    thresh;         /* S/L half-cycle threshold (samples) */
    float    hp_x, hp_y;    /* IIR DC-removal state */
    int      zx_sign;
    int      zx_n;
    int      pend_n, pend_t; /* half-cycles that began the next run */
    long     pend_len;
} KWavDec;

static bool kwav_open(KWavDec *d, FILE *fp)
{
    memset(d, 0, sizeof(*d));
    d->fp = fp;
    char tag[4]; unsigned char sb[4];

    if (fread(tag,1,4,fp)!=4 || memcmp(tag,"RIFF",4)) return false;
    fread(sb,1,4,fp); /* skip RIFF size */
    if (fread(tag,1,4,fp)!=4 || memcmp(tag,"WAVE",4)) return false;

    bool got_fmt = false;
    for (;;) {
        if (fread(tag,1,4,fp)!=4 || fread(sb,1,4,fp)!=4) break;
        uint32_t csz = (uint32_t)sb[0] | ((uint32_t)sb[1]<<8) |
                       ((uint32_t)sb[2]<<16) | ((uint32_t)sb[3]<<24);
        long cend = ftell(fp) + (long)csz;

        if (memcmp(tag,"fmt ",4)==0) {
            unsigned char fb[16];
            if (fread(fb,1,16,fp)!=16) return false;
            if ((fb[0]|(fb[1]<<8)) != 1) return false; /* PCM only */
            d->ch  = fb[2] | (fb[3]<<8);
            d->sr  = (uint32_t)fb[4] | ((uint32_t)fb[5]<<8) |
                     ((uint32_t)fb[6]<<16) | ((uint32_t)fb[7]<<24);
            d->bps = fb[14] | (fb[15]<<8);
            /* between the tones' half-cycles, 138 and 207 us (and the
             * encoder's, 136 and 204) */
            d->thresh = (float)(172.0 * (double)d->sr * 1e-6);
            got_fmt = true;
            fseek(fp, cend, SEEK_SET);
        } else if (memcmp(tag,"data",4)==0) {
            break;   /* fp now at first PCM byte */
        } else {
            fseek(fp, cend, SEEK_SET);
        }
    }
    return got_fmt && d->sr >= 11000 && (d->bps == 8 || d->bps == 16);
}

static bool kwav_sample(KWavDec *d, float *out)
{
    float raw;
    if (d->bps == 16) {
        int lo = fgetc(d->fp), hi = fgetc(d->fp);
        if (lo == EOF || hi == EOF) return false;
        raw = (float)(int16_t)((unsigned)lo | ((unsigned)(uint8_t)hi << 8)) / 32768.0f;
        for (int c = 1; c < d->ch; c++) { fgetc(d->fp); fgetc(d->fp); }
    } else {
        int v = fgetc(d->fp);
        if (v == EOF) return false;
        raw = ((float)v - 128.0f) / 128.0f;
        for (int c = 1; c < d->ch; c++) fgetc(d->fp);
    }
    float y = 0.9999f * (d->hp_y + raw - d->hp_x);
    d->hp_x = raw; d->hp_y = y; *out = y;
    return true;
}

/* Length of next half-cycle in samples, or -1 for EOF.  A little
 * hysteresis: noise about zero isn't a crossing.  (The sample that crosses
 * begins the next half-cycle.) */
static int kwav_half(KWavDec *d)
{
    float s;
    for (;;) {
        if (!kwav_sample(d, &s)) return -1;
        int sign = s > 0.02f ? 1 : s < -0.02f ? -1 : d->zx_sign;
        if (!sign) continue;
        if (!d->zx_sign) d->zx_sign = sign;
        if (sign != d->zx_sign) {
            int len = d->zx_n;
            d->zx_n = 1; d->zx_sign = sign;
            return len;
        }
        d->zx_n++;
    }
}

/* The next run of half-cycles of one kind: 'S' (short, ~3700 Hz) or 'L'
 * (long, ~2400 Hz), its length in samples in *len; 0 at EOF.  One or two
 * half-cycles of the other kind are noise, counted in the run; a third
 * ends it, and they begin the next. */
static int kwav_run(KWavDec *d, long *len)
{
    int cur = d->pend_n ? d->pend_t : 0, odd = 0;
    long n = d->pend_len, odd_len = 0;
    d->pend_n = 0;
    d->pend_len = 0;
    for (;;) {
        int hlen = kwav_half(d);
        if (hlen < 0) { *len = n + odd_len; return cur; }
        int t = ((float)hlen < d->thresh) ? 'S' : 'L';
        if (!cur) { cur = t; n = hlen; }
        else if (t == cur) { n += odd_len + hlen; odd = 0; odd_len = 0; }
        else {
            odd_len += hlen;
            if (++odd >= 3) {
                d->pend_n = odd; d->pend_t = t; d->pend_len = odd_len;
                *len = n;
                return cur;
            }
        }
    }
}

/* One bit: a short run, then a long one; 1 if the short is the shorter.
 * -1 at EOF. */
static int kwav_read_bit(KWavDec *d)
{
    long ls, ll;
    int t;
    do {
        t = kwav_run(d, &ls);
        if (!t) return -1;
    } while (t != 'S');
    if (!kwav_run(d, &ll)) return -1;
    return ls < ll;
}

/* Decode one byte (LSB first). Returns 0-255 or -1 for EOF. */
static int kwav_read_byte(KWavDec *d)
{
    int val = 0;
    for (int b = 0; b < 8; b++) {
        int bit = kwav_read_bit(d);
        if (bit < 0) return -1;
        val |= bit << b;
    }
    return val;
}

static bool kim1_tape_load_wav(Kim1State *s, FILE *fp)
{
    KWavDec d;
    if (!kwav_open(&d, fp)) {
        tape_fail(s, "WAV: not PCM or unsupported format");
        return false;
    }
    /* Sync as the ROM does: bits until the last eight are a SYN ($16),
     * then characters: SYNs, the start marker '*' ($2A); anything else,
     * sync again. */
    for (;;) {
        unsigned sr = 0;
        int nbits = 0, b;
        for (;;) {
            int bit = kwav_read_bit(&d);
            if (bit < 0) { tape_fail(s, "WAV: start marker not found"); return false; }
            sr = (sr >> 1) | ((unsigned)bit << 7);
            if (++nbits >= 8 && sr == 0x16) break;
        }
        do b = kwav_read_byte(&d); while (b == 0x16);
        if (b < 0) { tape_fail(s, "WAV: start marker not found"); return false; }
        if (b == 0x2A) break;
    }

    int r_id = kwav_read_byte(&d); if (r_id < 0) goto trunc;
    int r_sal= kwav_read_byte(&d); if (r_sal< 0) goto trunc;
    int r_sah= kwav_read_byte(&d); if (r_sah< 0) goto trunc;
    int r_eal= kwav_read_byte(&d); if (r_eal< 0) goto trunc;
    int r_eah= kwav_read_byte(&d); if (r_eah< 0) goto trunc;

    {
        uint8_t req_id = TAPE_ID;
        if (req_id!=0x00 && req_id!=0xFF && (uint8_t)r_id!=req_id) {
            tape_fail(s,"WAV: ID mismatch"); return false;
        }
        uint16_t fstart = (uint16_t)(r_sal | (r_sah<<8));
        uint16_t fend   = (uint16_t)(r_eal | (r_eah<<8));
        uint16_t load_at = (req_id==0xFF)
            ? (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH<<8)) : fstart;
        if (fend < fstart) { tape_fail(s,"WAV: bad address range"); return false; }

        uint16_t cksum = (uint16_t)(r_sal + r_sah + r_eal + r_eah);
        uint16_t size  = (uint16_t)(fend - fstart + 1);
        for (uint16_t i = 0; i < size; i++) {
            int b = kwav_read_byte(&d); if (b<0) goto trunc;
            cksum = (uint16_t)(cksum + b);
            kim1_mem_write((uint16_t)(load_at + i), (uint8_t)b, s);
        }
        int em = kwav_read_byte(&d);
        if (em != 0x2F) { tape_fail(s,"WAV: bad end marker"); return false; }
        int cl = kwav_read_byte(&d); if (cl<0) goto trunc;
        int ch = kwav_read_byte(&d); if (ch<0) goto trunc;
        if (cksum != (uint16_t)(cl|(ch<<8))) { tape_fail(s,"WAV: checksum mismatch"); return false; }

        printf("gemu-kim1: tape LOAD $%04X-$%04X ID=$%02X <- %s (WAV)\n",
               fstart, fend, (uint8_t)r_id, s->cfg->tape_path);
        tape_ok(s);
        return true;
    }
trunc:
    tape_fail(s,"WAV: file truncated"); return false;
}

void kim1_tape_save(Kim1State *s) {
    if (!s->cfg->tape_path) {
        tape_fail(s, "no -tape FILE specified");
        return;
    }
    if (path_ends_wav(s->cfg->tape_path)) {
        (void)kim1_tape_save_wav(s);
        return;
    }

    uint16_t start = (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8));
    uint16_t end   = (uint16_t)(TAPE_EAL | ((uint16_t)TAPE_EAH << 8));
    uint8_t  id    = TAPE_ID;

    if (end < start) {
        tape_fail(s, "end address < start address");
        return;
    }

    FILE *fp = fopen(s->cfg->tape_path, "wb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot write '%s': %s", s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg);
        return;
    }

    uint16_t cksum = (uint16_t)(TAPE_SAL + TAPE_SAH + TAPE_EAL + TAPE_EAH);

    fputc(0x2A, fp);
    fputc(id,   fp);
    fputc(TAPE_SAL, fp);
    fputc(TAPE_SAH, fp);
    fputc(TAPE_EAL, fp);
    fputc(TAPE_EAH, fp);

    for (uint32_t a = start; a <= (uint32_t)end; a++) {
        uint8_t b = kim1_mem_read((uint16_t)a, s);
        fputc(b, fp);
        cksum = (uint16_t)(cksum + b);
    }

    fputc(0x2F,           fp);
    fputc(cksum & 0xFF,   fp);
    fputc(cksum >> 8,     fp);
    fputc(0x04, fp);
    fputc(0x04, fp);
    fclose(fp);

    printf("gemu-kim1: tape SAVE $%04X-$%04X ID=$%02X -> %s\n",
           start, end, id, s->cfg->tape_path);
    tape_ok(s);
}

void kim1_tape_load(Kim1State *s) {
    if (!s->cfg->tape_path) {
        tape_fail(s, "no -tape FILE specified");
        return;
    }

    FILE *fp = fopen(s->cfg->tape_path, "rb");
    if (!fp) {
        char msg[256];
        snprintf(msg, sizeof(msg), "cannot read '%s': %s", s->cfg->tape_path, strerror(errno));
        tape_fail(s, msg);
        return;
    }
    /* auto-detect WAV by RIFF magic */
    {
        unsigned char mg[4];
        bool is_wav = fread(mg,1,4,fp)==4 && memcmp(mg,"RIFF",4)==0;
        rewind(fp);
        if (is_wav) { (void)kim1_tape_load_wav(s, fp); fclose(fp); return; }
    }

    int b;
    if ((b = fgetc(fp)) != 0x2A) { tape_fail(s, "bad start marker"); fclose(fp); return; }

    uint8_t file_id  = (uint8_t)fgetc(fp);
    uint8_t sal      = (uint8_t)fgetc(fp);
    uint8_t sah      = (uint8_t)fgetc(fp);
    uint8_t eal      = (uint8_t)fgetc(fp);
    uint8_t eah      = (uint8_t)fgetc(fp);
    if (feof(fp)) { tape_fail(s, "truncated header"); fclose(fp); return; }

    uint8_t req_id = TAPE_ID;
    if (req_id != 0x00 && req_id != 0xFF && req_id != file_id) {
        tape_fail(s, "ID mismatch");
        fclose(fp);
        return;
    }

    uint16_t file_start = (uint16_t)(sal | ((uint16_t)sah << 8));
    uint16_t file_end   = (uint16_t)(eal | ((uint16_t)eah << 8));
    /* ID=$FF: load at stored start address rather than file's */
    uint16_t load_at = (req_id == 0xFF)
        ? (uint16_t)(TAPE_SAL | ((uint16_t)TAPE_SAH << 8))
        : file_start;

    if (file_end < file_start) { tape_fail(s, "bad address range"); fclose(fp); return; }

    uint16_t cksum = (uint16_t)(sal + sah + eal + eah);
    uint16_t size  = (uint16_t)(file_end - file_start + 1);

    for (uint16_t i = 0; i < size; i++) {
        if ((b = fgetc(fp)) == EOF) { tape_fail(s, "truncated data"); fclose(fp); return; }
        uint8_t byte = (uint8_t)b;
        cksum = (uint16_t)(cksum + byte);
        kim1_mem_write((uint16_t)(load_at + i), byte, s);
    }

    if ((b = fgetc(fp)) != 0x2F) { tape_fail(s, "bad end marker"); fclose(fp); return; }

    uint8_t  chkl     = (uint8_t)fgetc(fp);
    uint8_t  chkh     = (uint8_t)fgetc(fp);
    uint16_t file_chk = (uint16_t)(chkl | ((uint16_t)chkh << 8));
    fclose(fp);

    if (cksum != file_chk) { tape_fail(s, "checksum mismatch"); return; }

    printf("gemu-kim1: tape LOAD $%04X-$%04X ID=$%02X <- %s\n",
           file_start, file_end, file_id, s->cfg->tape_path);
    tape_ok(s);
}

#undef TAPE_SAL
#undef TAPE_SAH
#undef TAPE_EAL
#undef TAPE_EAH
#undef TAPE_ID
