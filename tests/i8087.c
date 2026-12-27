/* The 8087 (cpu/x86/i8087.c) under the 8088: machine code run on a bare
 * CPU with the coprocessor in its socket, results checked by their bits. */
#include "i8086.h"
#include "i8087.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint8_t mem[1 << 20];
static int int_edges;
static uint8_t rd(uint32_t a, void *ud) { (void)ud; return mem[a & 0xFFFFF]; }
static void wr(uint32_t a, uint8_t v, void *ud) { (void)ud; mem[a & 0xFFFFF] = v; }
static uint8_t in(uint16_t p, void *ud) { (void)p; (void)ud; return 0xFF; }
static void out(uint16_t p, uint8_t v, void *ud) { (void)p; (void)v; (void)ud; }
static void int_changed(void *ud, bool level) { (void)ud; if (level) int_edges++; }

static X86Cpu cpu;
static I8087 fpu;
static uint64_t clocks;

#define DATA 0x1000u   /* operands at 0000:1000 on */

/* Runs code (ending in HLT) from 0000:0100 with the 8087 freshly reset. */
static void run(const uint8_t *code, size_t n) {
    memset(&cpu, 0, sizeof cpu);
    memset(&fpu, 0, sizeof fpu);
    cpu.type = X86_CPU_8088;
    cpu.mem_read8 = rd; cpu.mem_write8 = wr; cpu.io_read8 = in; cpu.io_write8 = out;
    cpu.fpu = &fpu;
    fpu.int_changed = int_changed;
    i8087_reset(&fpu);
    int_edges = 0;
    memcpy(mem + 0x100, code, n);
    mem[0x100 + n] = 0xF4;
    cpu.ip = 0x100;
    cpu.flags = 0xF002;
    clocks = 0;
    for (int i = 0; i < 10000 && !cpu.halted; i++) clocks += x86_step(&cpu);
    CHECK(cpu.halted);
}
#define RUN(...) do { static const uint8_t c_[] = { __VA_ARGS__ }; run(c_, sizeof c_); } while (0)

static uint64_t m64(uint32_t a) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | mem[a + i]; return v; }
static uint16_t m16(uint32_t a) { return (uint16_t)(mem[a] | mem[a + 1] << 8); }
static void put16(uint32_t a, uint16_t v) { mem[a] = (uint8_t)v; mem[a + 1] = (uint8_t)(v >> 8); }
static void put64(uint32_t a, uint64_t v) { for (int i = 0; i < 8; i++, v >>= 8) mem[a + i] = (uint8_t)v; }

/* [disp16] operands: modrm = reg << 3 | 6 */
#define AT(r, a) (uint8_t)((r) << 3 | 6), (uint8_t)(a), (uint8_t)((a) >> 8)

int main(void) {
    /* FNINIT; FNSTCW; FNSTSW: the 8087's reset state */
    RUN(0xDB, 0xE3, 0xD9, AT(7, DATA), 0xDD, AT(7, DATA + 2));
    CHECK(m16(DATA) == 0x03FF && m16(DATA + 2) == 0x0000 && fpu.tw == 0xFFFF);

    /* 1 + 1, stored as a double */
    RUN(0xD9, 0xE8, 0xD9, 0xE8, 0xDE, 0xC1, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x4000000000000000) && fpu.tw == 0xFFFF);

    /* pi to a double: rounded to nearest */
    RUN(0xD9, 0xEB, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x400921FB54442D18));

    /* 7 / 3 (FILD m16, FDIVP) correctly rounded to double */
    put16(DATA + 8, 7); put16(DATA + 10, 3);
    RUN(0xDF, AT(0, DATA + 8), 0xDF, AT(0, DATA + 10), 0xDE, 0xF9, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x4002AAAAAAAAAAAB));

    /* sqrt(2) */
    put16(DATA + 8, 2);
    RUN(0xDF, AT(0, DATA + 8), 0xD9, 0xFA, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x3FF6A09E667F3BCD));

    /* 0.1 (a double) times 3, rounded at 64 bits then to a double */
    put64(DATA + 8, UINT64_C(0x3FB999999999999A)); put16(DATA + 16, 3);
    RUN(0xDD, AT(0, DATA + 8), 0xDE, AT(1, DATA + 16), 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x3FD3333333333334));

    /* FISTP: 2.5 to nearest even is 2; chopped (RC=11), -2.5 is -2 */
    put64(DATA + 8, UINT64_C(0x4004000000000000));
    RUN(0xDD, AT(0, DATA + 8), 0xDF, AT(3, DATA));
    CHECK(m16(DATA) == 2 && (fpu.sw & 0x20));
    put64(DATA + 8, UINT64_C(0xC004000000000000)); put16(DATA + 16, 0x0FFF);
    RUN(0xD9, AT(5, DATA + 16), 0xDD, AT(0, DATA + 8), 0xDF, AT(3, DATA));
    CHECK(m16(DATA) == 0xFFFE);

    /* Projective (the default): +inf == -inf.  1/0 masked: +inf and ZE */
    RUN(0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9,             /* 1 / 0 */
        0xD9, 0xC0, 0xD9, 0xE0, 0xDE, 0xD9,             /* FLD ST, FCHS, FCOMPP */
        0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4500) == 0x4000 && (m16(DATA) & 0x04) && !(m16(DATA) & 0x01));
    /* ... affine (IC=1): -inf < +inf */
    put16(DATA + 16, 0x13FF);
    RUN(0xD9, AT(5, DATA + 16), 0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9,
        0xD9, 0xC0, 0xD9, 0xE0, 0xDE, 0xD9, 0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4500) == 0x0100);
    /* projective: inf against a finite number is invalid and unordered */
    RUN(0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9, 0xD9, 0xE8, 0xDE, 0xD9, 0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4500) == 0x4500 && (m16(DATA) & 0x01));
    /* projective: inf + inf is invalid (affine: inf) */
    RUN(0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9, 0xD9, 0xC0, 0xDE, 0xC1, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0xFFF8000000000000) && (fpu.sw & 0x01));

    /* 0/0: IE, the indefinite */
    RUN(0xD9, 0xEE, 0xD9, 0xEE, 0xDE, 0xF9, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0xFFF8000000000000) && (fpu.sw & 0x01));

    /* FPREM: 10 mod 3 = 1, quotient 3 (C3 = Q1, C1 = Q0, C0 = Q2) */
    put16(DATA + 8, 10); put16(DATA + 10, 3);
    RUN(0xDF, AT(0, DATA + 10), 0xDF, AT(0, DATA + 8), 0xD9, 0xF8,
        0xDD, AT(7, DATA + 2), 0xDF, AT(3, DATA));
    CHECK(m16(DATA) == 1 && (m16(DATA + 2) & 0x4700) == 0x4200);
    /* a quotient past 2^64: partial, C2 set, and a remainder to go on from */
    put64(DATA + 16, UINT64_C(0x4415AF1D78B58C40));  /* 1e20 */
    put64(DATA + 24, UINT64_C(0x3FF8000000000000));  /* 1.5 */
    RUN(0xDD, AT(0, DATA + 24), 0xDD, AT(0, DATA + 16), 0xD9, 0xF8, 0xDD, AT(7, DATA));
    CHECK(m16(DATA) & 0x0400);

    /* FXAM: empty (C3 C0), +normal (C2), -0 (C3, C1) */
    RUN(0xD9, 0xE5, 0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4700) == 0x4100);
    RUN(0xD9, 0xE8, 0xD9, 0xE5, 0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4700) == 0x0400);
    RUN(0xD9, 0xEE, 0xD9, 0xE0, 0xD9, 0xE5, 0xDD, AT(7, DATA));
    CHECK((m16(DATA) & 0x4700) == 0x4200);

    /* nine pushes: stack overflow, IE, the indefinite on top */
    RUN(0xD9, 0xE8, 0xD9, 0xE8, 0xD9, 0xE8, 0xD9, 0xE8, 0xD9, 0xE8, 0xD9, 0xE8,
        0xD9, 0xE8, 0xD9, 0xE8, 0xD9, 0xEE, 0xDD, AT(3, DATA));
    CHECK((fpu.sw & 0x01) && m64(DATA) == UINT64_C(0xFFF8000000000000));

    /* FBSTP -12345 */
    memset(mem + DATA, 0xEE, 10);
    put16(DATA + 16, (uint16_t)-12345);
    RUN(0xDF, AT(0, DATA + 16), 0xDF, AT(6, DATA));
    CHECK(mem[DATA] == 0x45 && mem[DATA + 1] == 0x23 && mem[DATA + 2] == 0x01 &&
          mem[DATA + 3] == 0 && mem[DATA + 8] == 0 && mem[DATA + 9] == 0x80);
    /* ... and FBLD it back */
    RUN(0xDF, AT(4, DATA), 0xDF, AT(3, DATA + 20));
    CHECK(m16(DATA + 20) == (uint16_t)-12345);

    /* FYL2X: 1 * log2(8) = 3; F2XM1(0.5) = sqrt(2) - 1 */
    put16(DATA + 8, 8);
    RUN(0xD9, 0xE8, 0xDF, AT(0, DATA + 8), 0xD9, 0xF1, 0xDF, AT(3, DATA));
    CHECK(m16(DATA) == 3 && ((fpu.sw >> 11) & 7) == 0);
    put64(DATA + 8, UINT64_C(0x3FE0000000000000));
    RUN(0xDD, AT(0, DATA + 8), 0xD9, 0xF0, 0xDD, AT(3, DATA));
    CHECK(m64(DATA) == UINT64_C(0x3FDA827999FCEF32));
    /* FPTAN 0: y = 0, x = 1 */
    RUN(0xD9, 0xEE, 0xD9, 0xF2, 0xDF, AT(3, DATA), 0xDF, AT(3, DATA + 2));
    CHECK(m16(DATA) == 1 && m16(DATA + 2) == 0);

    /* FSTENV: 20-bit pointers of the last numeric instruction (CS 1234) */
    {
        static const uint8_t code[] = {
            0xEA, 0x00, 0x00, 0x34, 0x12,               /* JMP 1234:0000 (12340h) */
        };
        static const uint8_t far[] = {
            0x2E, 0xDF, AT(0, 0x8000),                  /* FILD CS:[8000] (1A340h) */
            0xD9, AT(6, DATA),                          /* FSTENV [1000] (DS 0) */
            0xF4,
        };
        memcpy(mem + 0x12340, far, sizeof far);
        run(code, sizeof code);
        CHECK(m16(DATA + 6) == 0x2340 && (m16(DATA + 8) >> 12) == 1 &&
              (m16(DATA + 8) & 0x7FF) == 0x706 &&
              m16(DATA + 10) == 0xA340 && (m16(DATA + 12) >> 12) == 1);
        CHECK(fpu.cw == 0x03FF);                         /* masked anyway */
    }

    /* Unmasked zero divide with interrupts on (FENI): INT, no result */
    put16(DATA + 16, 0x037B);                            /* ZE unmasked, IEM clear */
    RUN(0xD9, AT(5, DATA + 16), 0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9);
    CHECK(fpu.int_out && int_edges == 1 && (fpu.sw & 0x84) == 0x84 && ((fpu.sw >> 11) & 7) == 6);
    /* FDISI masks the pin; FCLEX clears the request */
    RUN(0xD9, AT(5, DATA + 16), 0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9, 0xDB, 0xE1);
    CHECK(!fpu.int_out && (fpu.sw & 0x80));
    RUN(0xD9, AT(5, DATA + 16), 0xD9, 0xE8, 0xD9, 0xEE, 0xDE, 0xF9, 0xDB, 0xE2);
    CHECK(!fpu.int_out && !(fpu.sw & 0xFF));

    /* WAIT after FDIV waits out the 8087's ~200 clocks */
    RUN(0xD9, 0xE8, 0xD9, 0xE8, 0xDE, 0xF9);
    uint64_t no_wait = clocks;
    RUN(0xD9, 0xE8, 0xD9, 0xE8, 0xDE, 0xF9, 0x9B);
    CHECK(clocks > no_wait + 150 && fpu.busy == 0);

    /* No 8087: ESC is skipped (its operand bytes too), WAIT is a 3-clock op */
    memset(&cpu, 0, sizeof cpu);
    cpu.type = X86_CPU_8088;
    cpu.mem_read8 = rd; cpu.mem_write8 = wr; cpu.io_read8 = in; cpu.io_write8 = out;
    static const uint8_t bare[] = { 0xD9, AT(7, DATA), 0x9B, 0xF4 };
    memcpy(mem + 0x100, bare, sizeof bare);
    put16(DATA, 0x5A5A);
    cpu.ip = 0x100;
    for (int i = 0; i < 10 && !cpu.halted; i++) x86_step(&cpu);
    CHECK(cpu.halted && cpu.ip == 0x100 + sizeof bare && m16(DATA) == 0x5A5A);

    /* NMI: taken at the next boundary, IF clear or not */
    memset(&cpu, 0, sizeof cpu);
    cpu.type = X86_CPU_8088;
    cpu.mem_read8 = rd; cpu.mem_write8 = wr; cpu.io_read8 = in; cpu.io_write8 = out;
    put16(8, 0x0200); put16(10, 0x0000);                 /* INT 2 -> 0000:0200 */
    mem[0x200] = 0xF4;
    mem[0x100] = 0x90;
    cpu.ip = 0x100; cpu.sp = 0x400; cpu.flags = 0xF002;
    cpu.nmi_pending = true;
    x86_step(&cpu);
    CHECK(cpu.ip == 0x200 && !cpu.nmi_pending && m16(0x3FA) == 0x100);

    printf("i8087: %d of %d checks passed\n", checks - failures, checks);
    return failures != 0;
}
