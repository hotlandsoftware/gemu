/* The Apple I's built-in monitor - see apple1_mon.h. */
#include "apple1_mon.h"
#include "apple1_term.h"
#include <ctype.h>
#include <string.h>

bool apple1_romless_woz_trap(Apple1State *s) {
    if (!s || s->have_monitor_rom || s->cpu->PC != APPLE1_WOZ_ECHO)
        return false;

    apple1_write_display(s, s->cpu->A);
    s->cpu->SP++;
    uint8_t lo = apple1_read((uint16_t)(0x0100u | s->cpu->SP), s);
    s->cpu->SP++;
    uint8_t hi = apple1_read((uint16_t)(0x0100u | s->cpu->SP), s);
    s->cpu->PC = (uint16_t)(((uint16_t)hi << 8) | lo);
    s->cpu->PC++;
    s->cpu->cycle_count += APPLE1_ECHO_CYCLES;
    s->cpu->insn_count++;
    return true;
}

static void apple1_monitor_puts(Apple1State *s, const char *text) {
    while (*text)
        apple1_write_display(s, (uint8_t)*text++);
}

static void apple1_monitor_hex8(Apple1State *s, uint8_t v) {
    static const char hex[] = "0123456789ABCDEF";
    apple1_write_display(s, (uint8_t)hex[v >> 4]);
    apple1_write_display(s, (uint8_t)hex[v & 0x0F]);
}

static void apple1_monitor_hex16(Apple1State *s, uint16_t v) {
    apple1_monitor_hex8(s, (uint8_t)(v >> 8));
    apple1_monitor_hex8(s, (uint8_t)v);
}

void apple1_monitor_prompt(Apple1State *s) {
    apple1_monitor_puts(s, "\\\r");
}

static const char *apple1_monitor_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static int apple1_monitor_hex_digit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

static bool apple1_monitor_parse_hex(const char **pp, uint16_t *out) {
    const char *p = apple1_monitor_skip_ws(*pp);
    uint32_t v = 0;
    int n = 0;
    for (;;) {
        int d = apple1_monitor_hex_digit(*p);
        if (d < 0) break;
        v = ((v << 4) | (uint32_t)d) & 0xFFFFu;
        p++;
        n++;
    }
    if (!n) return false;
    *pp = p;
    *out = (uint16_t)v;
    return true;
}

static uint8_t apple1_peek_mem(const Apple1State *s, uint16_t addr) {
    return (s->rom_map[addr] || addr < s->ram_size) ? s->mem[addr] : 0x00u;
}

static void apple1_monitor_store(Apple1State *s, uint16_t addr, const char *p) {
    uint16_t value = 0;
    bool any = false;
    while (apple1_monitor_parse_hex(&p, &value)) {
        if (!s->rom_map[addr] && addr < s->ram_size)
            s->mem[addr] = (uint8_t)value;
        s->mon_last_addr = addr++;
        any = true;
        p = apple1_monitor_skip_ws(p);
    }
    if (!any)
        apple1_monitor_puts(s, "?\r");
}

static void apple1_monitor_dump(Apple1State *s, uint16_t start, uint16_t end) {
    uint16_t addr = start;
    bool first = true;
    for (;;) {
        if (!first)
            apple1_write_display(s, '\r');
        first = false;
        apple1_monitor_hex16(s, addr);
        apple1_monitor_puts(s, ": ");
        for (int i = 0; i < 8; i++) {
            apple1_monitor_hex8(s, apple1_peek_mem(s, addr));
            s->mon_last_addr = addr;
            if (addr == end) return;
            addr++;
            apple1_write_display(s, ' ');
        }
    }
}

static void apple1_monitor_execute(Apple1State *s, const char *line) {
    const char *p = apple1_monitor_skip_ws(line);
    uint16_t addr = s->mon_last_addr;
    bool have_addr = apple1_monitor_parse_hex(&p, &addr);
    p = apple1_monitor_skip_ws(p);

    if (!have_addr) {
        if (*p == '\0') return;
        if (toupper((unsigned char)*p) == 'R') {
            s->cpu->PC = s->mon_last_addr;
            s->native_monitor = false;
            return;
        }
        return;
    }

    s->mon_last_addr = addr;
    if (*p == ':') {
        apple1_monitor_store(s, addr, p + 1);
    } else if (*p == '.') {
        p++;
        uint16_t end = addr;
        if (!apple1_monitor_parse_hex(&p, &end)) {
            apple1_monitor_puts(s, "?\r");
            return;
        }
        apple1_monitor_dump(s, addr, end);
    } else if (toupper((unsigned char)*p) == 'R') {
        s->cpu->PC = addr;
        s->native_monitor = false;
    } else if (*p == '\0') {
        apple1_monitor_dump(s, addr, addr);
    } else {
        apple1_monitor_dump(s, addr, addr);
    }
}

static void apple1_monitor_key(Apple1State *s, uint8_t ch) {
    ch &= 0x7Fu;
    if (ch == '\n') ch = '\r';
    if (ch >= 'a' && ch <= 'z') ch = (uint8_t)toupper(ch);
    if (ch == 0x7F || ch == '\b') {
        if (s->mon_len > 0)
            s->mon_len--;
        return;
    }
    if (ch == '\r') {
        apple1_write_display(s, '\r');
        s->mon_line[s->mon_len] = '\0';
        apple1_monitor_execute(s, s->mon_line);
        s->mon_len = 0;
        if (s->native_monitor && !s->quit_requested)
            apple1_monitor_prompt(s);
        return;
    }
    if (ch < ' ' || ch > '_')
        return;
    if (s->mon_len < (int)sizeof(s->mon_line) - 1) {
        s->mon_line[s->mon_len++] = (char)ch;
        apple1_write_display(s, ch);
    }
}

void apple1_monitor_poll(Apple1State *s) {
    apple1_poll_input_devices(s);
    while (s->display && apple1_display_key_available(s->display))
        apple1_monitor_key(s, apple1_display_read_key(s->display));

    GemuSerial *ser = s->cfg->serial;
    while (ser && ser->key_available(ser->ud))
        apple1_monitor_key(s, ser->read_byte(ser->ud));
}

