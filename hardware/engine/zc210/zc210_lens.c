/*
 * Zelda Classic 2.10: the Lens of Truth (zc_sys.cpp's draw_lens_under and
 * draw_lens_over, and maps.cpp's showbombeddoor), from
 * reference/zc210-libretro.
 *
 * draw_lens_under was a switch on each combo's flag, a case a flag, nearly
 * all of them alike: the secret combo it hides, and with qr_LENSHINTS a
 * picture of what finds it, blinking on lensclk.  Here that is a table by
 * flag (lens[]) and one hint drawer (lens_hint), which mfSTRIKE's hint,
 * cycling through strike_hint_table, uses too.  What wasn't alike is kept
 * as it was: the push blocks, mfARROW (its combo drawn only with the
 * hints), the armos/dive item, flags 16-31, the default.
 *
 * ZC's globals lens_hint_item, lens_hint_weapon (aclk, aframe, dir, x, y)
 * and strike_hint* are G's: putitem2 and putweapon keep the pictures'
 * animation in them.
 */
#include "zc210_int.h"
#include <string.h>

#define BLACK 253                       /* zdefs.h */
#define WHITE 254

#define LENS_HINT_ITEM   G.lens_hint_item
#define LENS_HINT_WEAPON G.lens_hint_weapon

/* What a flag shows */
enum {
    L_NONE,         /* not one of the table's (the switch's own cases, or the default) */
    L_SECRET,       /* its secret combo, no hint (mfARMOS_SECRET) */
    L_ITEM,         /* an item, blinking */
    L_BOMB,         /* a bomb, blinking, at lens_hint_weapon[][4] */
    L_WANDFIRE,     /* the wand, and fire when the wand blinks off */
    L_WANDMAGIC,    /* the wand, and magic rising when the wand blinks off */
    L_REFMAGIC,     /* the mirror shield, and magic bobbing when it blinks off */
    L_REFFIREBALL,  /* the mirror shield and a fireball arcing over it */
    L_STRIKE,       /* what strike_hint is, in turn */
};

typedef struct {
    uint8_t kind;
    bool    combo;          /* draws tmpscr->secretcombo[secret] */
    uint8_t secret;
    uint8_t id;             /* the item or weapon */
    uint8_t flash;          /* putitem2's flash */
} LensFlag;

static const LensFlag lens[mfPUSHED + 1] = {
    [mfWHISTLE]      = { L_ITEM,        false, 0,            iWhistle,     0 },
    [mfFAIRY]        = { L_ITEM,        false, 0,            iFairyMoving, 0 },
    [mfBCANDLE]      = { L_ITEM,        true,  sBCANDLE,     iBCandle,     0 },
    [mfRCANDLE]      = { L_ITEM,        true,  sRCANDLE,     iRCandle,     0 },
    [mfWANDFIRE]     = { L_WANDFIRE,    true,  sWANDFIRE,    iWand,        0 },
    [mfDINSFIRE]     = { L_ITEM,        true,  sDINSFIRE,    iDinsFire,    0 },
    [mfARROW]        = { L_ITEM,        true,  sARROW,       iArrow,       0 },
    [mfSARROW]       = { L_ITEM,        true,  sSARROW,      iSArrow,      0 },
    [mfGARROW]       = { L_ITEM,        true,  sGARROW,      iGArrow,      0 },
    [mfBOMB]         = { L_BOMB,        true,  sBOMB,        wBomb,        0 },
    [mfSBOMB]        = { L_BOMB,        true,  sSBOMB,       wSBomb,       0 },
    [mfARMOS_SECRET] = { L_SECRET,      true,  sSTAIRS,      0,            0 },
    [mfBRANG]        = { L_ITEM,        true,  sBRANG,       iBrang,       0 },
    [mfMBRANG]       = { L_ITEM,        true,  sMBRANG,      iMBrang,      0 },
    [mfFBRANG]       = { L_ITEM,        true,  sFBRANG,      iFBrang,      0 },
    [mfWANDMAGIC]    = { L_WANDMAGIC,   true,  sWANDMAGIC,   iWand,        0 },
    [mfREFMAGIC]     = { L_REFMAGIC,    true,  sREFMAGIC,    iMShield,     0 },
    [mfREFFIREBALL]  = { L_REFFIREBALL, true,  sREFFIREBALL, iMShield,     0 },
    [mfSWORD]        = { L_ITEM,        true,  sSWORD,       iSword,       0 },
    [mfWSWORD]       = { L_ITEM,        true,  sWSWORD,      iWSword,      0 },
    [mfMSWORD]       = { L_ITEM,        true,  sMSWORD,      iMSword,      0 },
    [mfXSWORD]       = { L_ITEM,        true,  sXSWORD,      iXSword,      0 },
    [mfSWORDBEAM]    = { L_ITEM,        true,  sSWORDBEAM,   iSword,       1 },
    [mfWSWORDBEAM]   = { L_ITEM,        true,  sWSWORDBEAM,  iWSword,      2 },
    [mfMSWORDBEAM]   = { L_ITEM,        true,  sMSWORDBEAM,  iMSword,      3 },
    [mfXSWORDBEAM]   = { L_ITEM,        true,  sXSWORDBEAM,  iXSword,      4 },
    [mfHOOKSHOT]     = { L_ITEM,        true,  sHOOKSHOT,    iHookshot,    0 },
    [mfWAND]         = { L_ITEM,        true,  sWAND,        iWand,        0 },
    [mfHAMMER]       = { L_ITEM,        true,  sHAMMER,      iHammer,      0 },
    [mfSTRIKE]       = { L_STRIKE,      true,  sSTRIKE,      0,            0 },
};

static const int strike_hint_table[11] = {
    mfARROW, mfBOMB, mfBRANG, mfWANDMAGIC,
    mfSWORD, mfREFMAGIC, mfHOOKSHOT,
    mfREFFIREBALL, mfHAMMER, mfSWORDBEAM, mfWAND
};

static void hint_item(int x, int y, int item, int flash)
{
    putitem2(&fb_bmp, x, y, item, &LENS_HINT_ITEM[item][0], &LENS_HINT_ITEM[item][1], flash);
}

static void hint_weapon(int x, int y, int weapon, int dir)
{
    putweapon(&fb_bmp, x, y, weapon, 0, dir, &LENS_HINT_WEAPON[weapon][0],
              &LENS_HINT_WEAPON[weapon][1]);
}

/* A flag's hint at x, y (the body of its case's if (get_bit(quest_rules,
 * qr_LENSHINTS))): what isn't blinking on is drawn at -16, -16, off the
 * playfield, so that its animation goes on */
static void lens_hint(int flag, int x, int y)
{
    const int blink_rate = 1;
    const LensFlag *f = &lens[flag];
    int tempitemx = -16, tempitemy = -16;
    int tempweaponx = -16, tempweapony = -16;
    int32_t *w;

    switch (f->kind) {
    case L_ITEM:
        if (G.lensclk & blink_rate) {
            tempitemx = x;
            tempitemy = y;
        }
        hint_item(tempitemx, tempitemy, f->id, f->flash);
        break;

    case L_BOMB:
        if (G.lensclk & blink_rate) {
            tempweaponx = x;
            tempweapony = y;
        }
        hint_weapon(tempweaponx, tempweapony + LENS_HINT_WEAPON[f->id][4], f->id, UP);
        break;

    case L_WANDFIRE:            /* tempitem = iWand, tempweapon = wFire */
        if (G.lensclk & blink_rate) {
            tempitemx = x;
            tempitemy = y;
        } else {
            tempweaponx = x;
            tempweapony = y;
        }
        hint_weapon(tempweaponx, tempweapony, wFire, UP);
        hint_item(tempitemx, tempitemy, iWand, 0);
        break;

    case L_WANDMAGIC:           /* tempitem = iWand, tempweapon = wMagic */
        w = LENS_HINT_WEAPON[wMagic];
        if (G.lensclk & blink_rate) {
            tempitemx = x;
            tempitemy = y;
        } else {
            tempweaponx = x;
            tempweapony = y;
            --w[4];
            if (w[4] < -8)
                w[4] = 8;
        }
        hint_weapon(tempweaponx, tempweapony + w[4], wMagic, UP);
        hint_item(tempitemx, tempitemy, iWand, 0);
        break;

    case L_REFMAGIC:            /* tempitem = iMShield, tempweapon = ewMagic */
        w = LENS_HINT_WEAPON[ewMagic];
        if (G.lensclk & blink_rate) {
            tempitemx = x;
            tempitemy = y;
        } else {
            tempweaponx = x;
            tempweapony = y;
            if (w[2] == UP)
                --w[4];
            else
                ++w[4];
            if (w[4] > 8)
                w[2] = UP;
            if (w[4] <= 0)
                w[2] = DOWN;
        }
        hint_item(tempitemx, tempitemy, iMShield, 0);
        hint_weapon(tempweaponx, tempweapony + w[4], ewMagic, w[2]);
        break;

    case L_REFFIREBALL:         /* tempitem = iMShield, tempweapon = ewFireball */
        w = LENS_HINT_WEAPON[ewFireball];
        if (G.lensclk & blink_rate) {
            tempitemx = x;
            tempitemy = y;
            tempweaponx = x;
            tempweapony = y;
            ++w[3];
            if (w[3] > 8) {
                w[3] = -8;
                w[4] = 8;
            }
            if (w[3] > 0)
                ++w[4];
            else
                --w[4];
        }
        hint_item(tempitemx, tempitemy, iMShield, 0);
        hint_weapon(tempweaponx + w[3], tempweapony + w[4], ewFireball, UP);
        break;

    case L_STRIKE:              /* switch (strike_hint): its cases are the flags' own */
        if (G.strike_hint >= 0 && G.strike_hint <= mfPUSHED && lens[G.strike_hint].kind != L_STRIKE)
            lens_hint(G.strike_hint, x, y);
        break;
    }
}

/* maps.cpp's showbombeddoor: a bombable door, as if bombed */
static void showbombeddoor(int side)
{
    static const uint8_t door_pos[4][6] = {
        { 7, 8, 23, 24 }, { 151, 152, 167, 168 },
        { 64, 65, 80, 81, 96, 97 }, { 78, 79, 94, 95, 110, 111 } };
    static const uint8_t rubble_pos[4][3] = {
        { 39, 40 }, { 135, 136 }, { 66, 82, 98 }, { 77, 93, 109 } };
    int d = tmpscr->door_combo_set;
    const ZcDoorSet *ds = &Q->doorsets[d < ZC_MAXDOORSETS ? d : 0];
    const uint16_t *c, *r;
    const uint8_t *cs, *rs;
    int n;

    switch (side) {
    case UP:
        c = ds->combo_u[ZC_DT_BOMB]; cs = ds->cset_u[ZC_DT_BOMB];
        r = ds->bomb_u; rs = ds->bombcset_u; n = 2;
        break;
    case DOWN:
        c = ds->combo_d[ZC_DT_BOMB]; cs = ds->cset_d[ZC_DT_BOMB];
        r = ds->bomb_d; rs = ds->bombcset_d; n = 2;
        break;
    case LEFT:
        c = ds->combo_l[ZC_DT_BOMB]; cs = ds->cset_l[ZC_DT_BOMB];
        r = ds->bomb_l; rs = ds->bombcset_l; n = 3;
        break;
    default:
        c = ds->combo_r[ZC_DT_BOMB]; cs = ds->cset_r[ZC_DT_BOMB];
        r = ds->bomb_r; rs = ds->bombcset_r; n = 3;
        break;
    }
    for (int k = 0; k < n * 2; k++) {
        int p = door_pos[side][k];
        putcombo(&fb_bmp, (p & 15) << 4, (p & 0xF0) + 56, c[k], cs[k]);
    }
    for (int k = 0; k < n; k++) {
        int p = rubble_pos[side][k];
        overcombo(&fb_bmp, (p & 15) << 4, (p & 0xF0) + 56, r[k], rs[k]);
    }
}

void draw_lens_under(void)
{
    const int blink_rate = 1;
    bool hints = zc_rule(Q, qr_LENSHINTS);

    G.strike_hint = strike_hint_table[G.strike_hint_counter];
    if (G.strike_hint_timer > 32) {
        G.strike_hint_timer = 0;
        G.strike_hint_counter = (G.strike_hint_counter + 1) % 11;
    }
    ++G.strike_hint_timer;

    for (int i = 0; i < 176; i++) {
        int x = (i & 15) << 4;
        int y = (i & 0xF0) + 56;
        int flag = tmpscr->sflag[i];

        switch (flag) {
        case 0:
        case mfZELDA:
        case mfPUSHED:
        case mfENEMY0: case mfENEMY1: case mfENEMY2: case mfENEMY3: case mfENEMY4:
        case mfENEMY5: case mfENEMY6: case mfENEMY7: case mfENEMY8: case mfENEMY9:
            break;

        case mfPUSHUD: case mfPUSHLR: case mfPUSH4:
        case mfPUSHU: case mfPUSHD: case mfPUSHL: case mfPUSHR:
        case mfPUSHUDNS: case mfPUSHLRNS: case mfPUSH4NS:
        case mfPUSHUNS: case mfPUSHDNS: case mfPUSHLNS: case mfPUSHRNS:
        case mfPUSHUDINS: case mfPUSHLRINS: case mfPUSH4INS:
        case mfPUSHUINS: case mfPUSHDINS: case mfPUSHLINS: case mfPUSHRINS:
            if (G.lensclk & 16)
                putcombo(&fb_bmp, x, y, tmpscr->undercombo, tmpscr->undercset);
            if ((G.lensclk & blink_rate) && hints) {
                /* (drawn only when blinking on: no -16, -16 here) */
                switch (Q->combos[tmpscr->data[i]].type) {
                case cPUSH_HEAVY:
                case cPUSH_HW:
                    hint_item(x, y, iBracelet, 0);
                    break;
                case cPUSH_HEAVY2:
                case cPUSH_HW2:
                    hint_item(x, y, iL2Bracelet, 0);
                    break;
                }
            }
            break;

        case mfARROW:               /* (its combo, too, only with the hints) */
            if (hints) {
                putcombo(&fb_bmp, x, y, tmpscr->secretcombo[sARROW], tmpscr->secretcset[sARROW]);
                lens_hint(flag, x, y);
            }
            break;

        case mfARMOS_ITEM:
        case mfDIVE_ITEM:
            /* (ZC indexed lens_hint_item with catchall unchecked) */
            if (!getmapflag0() && tmpscr->catchall < ZC_MAXITEMS)
                hint_item(x, y, tmpscr->catchall, 0);
            break;

        case mfSECRETS01: case mfSECRETS02: case mfSECRETS03: case mfSECRETS04:
        case mfSECRETS05: case mfSECRETS06: case mfSECRETS07: case mfSECRETS08:
        case mfSECRETS09: case mfSECRETS10: case mfSECRETS11: case mfSECRETS12:
        case mfSECRETS13: case mfSECRETS14: case mfSECRETS15: case mfSECRETS16:
            putcombo(&fb_bmp, x, y, tmpscr->secretcombo[flag - 16 + 4],
                     tmpscr->secretcset[flag - 16 + 4]);
            break;

        default:
            if (flag <= mfPUSHED && lens[flag].kind != L_NONE) {
                const LensFlag *f = &lens[flag];
                if (f->combo)
                    putcombo(&fb_bmp, x, y, tmpscr->secretcombo[f->secret],
                             tmpscr->secretcset[f->secret]);
                if (hints)
                    lens_hint(flag, x, y);
            } else if (G.lensclk & 1) {
                rectfill(&fb_bmp, x, y, x + 15, y + 15, WHITE);
            }
            break;
        }
    }

    if (tmpscr->door[0] == dWALK)
        rectfill(&fb_bmp, 120, 16 + 56, 135, 31 + 56, WHITE);
    if (tmpscr->door[1] == dWALK)
        rectfill(&fb_bmp, 120, 144 + 56, 135, 159 + 56, WHITE);
    if (tmpscr->door[2] == dWALK)
        rectfill(&fb_bmp, 16, 80 + 56, 31, 95 + 56, WHITE);
    if (tmpscr->door[3] == dWALK)
        rectfill(&fb_bmp, 224, 80 + 56, 239, 95 + 56, WHITE);

    for (int d = 0; d < 4; d++)
        if (tmpscr->door[d] == dBOMB)
            showbombeddoor(d);

    if (tmpscr->stairx + tmpscr->stairy) {
        putcombo(&fb_bmp, tmpscr->stairx, tmpscr->stairy + 56,
                 tmpscr->secretcombo[sSTAIRS], tmpscr->secretcset[sSTAIRS]);
        if (hints && (tmpscr->flags & fWHISTLE)) {
            int tempitemx = -16, tempitemy = -16;
            /* (blink_rate / 4 is 0: the whistle is never drawn on the
             * stairs, only animated off the playfield) */
            if (G.lensclk & (blink_rate / 4)) {
                tempitemx = tmpscr->stairx;
                tempitemy = tmpscr->stairy + 56;
            }
            hint_item(tempitemx, tempitemy, iWhistle, 0);
        }
    }
}

/* ── draw_lens_over: all but a circle round Link goes dark ─────────────── */

/* tempbuf (256x224): BLACK, with the circles in colour 0 */
static uint8_t lens_mask[ZC210_W * ZC210_H];

static void mask_putpixel(int x, int y, int c)
{
    if (x >= 0 && y >= 0 && x < ZC210_W && y < ZC210_H)
        lens_mask[y * ZC210_W + x] = (uint8_t)c;
}

static void mask_hline(int x1, int y, int x2, int c)
{
    if (x1 > x2) {
        int t = x1;
        x1 = x2;
        x2 = t;
    }
    for (int x = x1; x <= x2; x++)
        mask_putpixel(x, y, c);
}

/* Allegro's circle (do_circle with putpixel) */
static void circle(int x, int y, int radius, int c)
{
    int cx = 0, cy = radius;
    int df = 1 - radius, d_e = 3, d_se = -2 * radius + 5;

    do {
        mask_putpixel(x + cx, y + cy, c);
        if (cx)
            mask_putpixel(x - cx, y + cy, c);
        if (cy)
            mask_putpixel(x + cx, y - cy, c);
        if (cx && cy)
            mask_putpixel(x - cx, y - cy, c);
        if (cx != cy) {
            mask_putpixel(x + cy, y + cx, c);
            if (cx)
                mask_putpixel(x + cy, y - cx, c);
            if (cy)
                mask_putpixel(x - cy, y + cx, c);
            if (cx && cy)
                mask_putpixel(x - cy, y - cx, c);
        }
        if (df < 0) {
            df += d_e;
            d_e += 2;
            d_se += 2;
        } else {
            df += d_se;
            d_e += 2;
            d_se += 4;
            cy--;
        }
        cx++;
    } while (cx <= cy);
}

/* Allegro's circlefill */
static void circlefill(int x, int y, int radius, int c)
{
    int cx = 0, cy = radius;
    int df = 1 - radius, d_e = 3, d_se = -2 * radius + 5;

    do {
        mask_hline(x - cy, y - cx, x + cy, c);
        if (cx)
            mask_hline(x - cy, y + cx, x + cy, c);
        if (df < 0) {
            df += d_e;
            d_e += 2;
            d_se += 2;
        } else {
            if (cx != cy) {
                mask_hline(x - cx, y - cy, x + cx, c);
                if (cy)
                    mask_hline(x - cx, y + cy, x + cx, c);
            }
            df += d_se;
            d_e += 2;
            d_se += 4;
            cy--;
        }
        cx++;
    } while (cx <= cy);
}

void draw_lens_over(void)
{
    int lx = fx_toi(LinkX()) + 8, ly = fx_toi(LinkY()) + 8 + 56;

    memset(lens_mask, BLACK, sizeof lens_mask);         /* clear_to_color(tempbuf, BLACK) */
    circlefill(lx, ly, 60, 0);
    circle(lx, ly, 62, 0);
    circle(lx, ly, 65, 0);
    /* masked_blit(tempbuf, framebuf, 0, 56, 0, 56, 256, 168) */
    for (int i = 56 * ZC210_W; i < ZC210_W * ZC210_H; i++)
        if (lens_mask[i])
            framebuf[i] = lens_mask[i];
}
