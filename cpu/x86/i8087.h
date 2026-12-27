#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Intel 8087 numeric data processor: the coprocessor in the PC's socket
 * beside the 8088.  It watches the 8088's instruction stream for ESC
 * (D8-DF) instructions, takes their memory operand from the bus, and runs
 * them while the CPU carries on; the CPU's WAIT waits for it (its BUSY pin
 * on the 8088's TEST).  Unmasked exceptions raise its INT pin, which the PC
 * wires to the 8088's NMI.
 *
 * What the 8087 does that its successors don't: projective infinity (the
 * default: +inf and -inf are one unsigned infinity), the interrupt-enable
 * mask (IEM, CW bit 7) with FENI/FDISI, one kind of NaN, 20-bit physical
 * instruction and operand pointers in FSTENV, and its own instruction set
 * (no FSTSW AX, FUCOM, FPREM1, FSIN/FCOS/FSINCOS, FSETPM).
 *
 * Arithmetic is exact: every result is computed without loss in integers
 * and rounded once, as the chip does.  The transcendentals (FPTAN, FPATAN,
 * F2XM1, FYL2X, FYL2XP1) go through the host's long double, which on x86
 * hosts is the 8087's own 64-bit-significand format: their last bit can
 * differ from the chip's microcode. */

struct X86Cpu;

typedef struct I8087 {
    uint16_t cw;          /* control word */
    uint16_t sw;          /* status word, TOP in bits 11-13 */
    uint16_t tw;          /* tag word: 2 bits per physical register */
    uint64_t sig[8];      /* the physical registers: 64-bit significand */
    uint16_t se[8];       /*   and sign + 15-bit exponent */
    uint32_t ip;          /* last numeric instruction's 20-bit address */
    uint32_t dp;          /*   and its memory operand's */
    uint16_t opcode;      /*   and its 11 opcode bits */
    uint32_t busy;        /* clocks the instruction under way still takes */

    /* INT: an unmasked exception with interrupts enabled (IEM clear).
     * int_changed hears every change of it; optional. */
    bool     int_out;
    void   (*int_changed)(void *ud, bool level);
    void    *int_ud;
} I8087;

/* Power on / the RESET pin: as FINIT. */
void i8087_reset(I8087 *f);

/* One ESC instruction: op is D8-DF, modrm its ModRM byte; addr the 20-bit
 * address of its memory operand (mem), insn_addr that of the instruction
 * (prefixes included).  Reads and writes go through the CPU's bus.  Adds
 * the 8087's execution time to busy. */
void i8087_execute(I8087 *f, struct X86Cpu *cpu, uint8_t op, uint8_t modrm,
                   bool mem, uint32_t addr, uint32_t insn_addr);

/* The registers, for the monitor. */
void i8087_format_state(const I8087 *f, char *buf, size_t len);
