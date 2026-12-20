#pragma once
/*
 * The UM6578's mouse port: a PS/2 mouse (-device mouse) whose command
 * replies and movement packets reach the CPU one byte at a time through
 * $4020's queue on the Keyboard IRQ bit, commands through $4021 and the
 * queue's strobe through $4022; and the legacy Subor-style 24-bit reply on
 * $4016.  See um6578.h for the protocol.
 *
 * What a particular program needs beyond the hardware lives in its title
 * profile (Um6578Title, chosen by the ROM image's SHA-256), not here: the
 * console's code doesn't know any game's RAM or code addresses.  Without a
 * profile the port behaves as plain hardware.
 */
#include "um6578.h"

/* IRQ mux ($4032/4033) sources */
#define UM6578_IRQ_TIMER    0x80u
#define UM6578_IRQ_MOUSE    0x40u
#define UM6578_IRQ_KEYBOARD 0x20u

/* What one program needs of the mouse port that the hardware model doesn't
 * (yet) explain.  Each field is a workaround standing in for real timing or
 * protocol behaviour; a field left 0 / NULL is plain hardware. */
typedef struct Um6578Title {
    const char *name;
    const char *sha256;            /* the program image's */
    /* After a reset command (FF) the mouse streams at once, without the
     * F4 (enable data reporting) the program never sends. */
    bool stream_on_reset;
    /* A movement packet is queued only when this says the program's parser
     * is ready for one; NULL: whenever the queue is empty. */
    bool (*mouse_ready)(const Um6578State *s);
    /* $4022 strobes from code in [no_reply_lo, no_reply_hi] don't fetch a
     * pending command reply; both 0: every strobe does. */
    uint16_t no_reply_lo, no_reply_hi;
    /* GEMU_UM6578_TRACE_MOUSE: the RAM bytes worth reporting writes to. */
    bool (*traced_ram)(uint16_t addr);
    /* mousestate: a line on the program's own mouse variables. */
    void (*describe)(GemuMonitor *mon, const Um6578State *s);
} Um6578Title;

/* The profile for the program in rom, or NULL for none. */
const Um6578Title *um6578_title_of(const uint8_t *rom, uint32_t size);

/* The machine's IRQ mux (machine_um6578.c), for the mouse port. */
void     um6578_irq_raise(Um6578State *s, uint8_t bit);
void     um6578_irq_clear(Um6578State *s, uint8_t bit);

/* $4016 strobed in mouse mode: the 24-bit Subor-style reply. */
uint32_t um6578_subor_mouse_word(Um6578State *s);
/* $4020 read: the queue's next byte ($FF when empty). */
uint8_t  um6578_mouse_read_queue(Um6578State *s);
bool     um6578_mouse_queue_empty(const Um6578State *s);
/* $4021 write: a command to the mouse. */
void     um6578_mouse_command(Um6578State *s, uint8_t val);
/* $4022 write of $80: the queue strobed - a pending command reply moves in. */
void     um6578_mouse_strobe(Um6578State *s);
/* A mouse plugged in starts as one just powered on. */
void     um6578_mouse_reset(Um6578State *s);
/* Once a frame: the host pointer sampled, a movement packet queued. */
void     um6578_mouse_frame_tick(Um6578State *s);
/* GEMU_UM6578_TRACE_MOUSE: whether a write to RAM at addr is reported. */
bool     um6578_mouse_traced_ram(const Um6578State *s, uint16_t addr);
/* The monitor's mouse, mousemove, mouseclear and mousestate. */
void     um6578_mouse_bind(Um6578State *s);
