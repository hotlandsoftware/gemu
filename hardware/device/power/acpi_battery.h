/*
 * A laptop's battery and AC adapter as an ACPI OS sees them: the registers
 * behind a Control Method Battery (PNP0C0A) and an AC adapter (ACPI0003),
 * which the firmware's AML reads for _STA, _BIF, _BST and _PSR, and an
 * event register for the machine's general-purpose event (GPE) handler.
 *
 * Its charge is set (-device battery,percent=N; monitor battery_set) and,
 * with drain=/charge= minutes, runs down on battery and fills up on AC in
 * guest time.  Each change the OS should see - a whole percent, AC plugged
 * or unplugged, the battery taken out or put back - sets an event bit and
 * calls the machine's notify(), which raises the GPE.  Run down to nothing
 * with no AC, the machine loses power (power_lost()); an OS that hibernates
 * at the critical level (the critical flag, at the low level) is gone by then.
 *
 * Registers: 32-bit, little-endian, at ACPI_BATTERY_* offsets in a block
 * of ACPI_BATTERY_SIZE bytes.  All read-only but EVENTS (write 1s to clear).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct GemuDevice GemuDevice;

enum {
    ACPI_BATTERY_STA      = 0x00,   /* _STA: 0x1F present, 0x0F an empty bay */
    ACPI_BATTERY_STATE    = 0x04,   /* _BST state: 1 discharging, 2 charging, 4 critical */
    ACPI_BATTERY_RATE     = 0x08,   /* mW, 0xFFFFFFFF unknown */
    ACPI_BATTERY_REMAIN   = 0x0C,   /* mWh */
    ACPI_BATTERY_VOLTAGE  = 0x10,   /* mV */
    ACPI_BATTERY_DESIGN   = 0x14,   /* mWh: _BIF design capacity */
    ACPI_BATTERY_FULL     = 0x18,   /*      last full charge capacity */
    ACPI_BATTERY_WARNING  = 0x1C,   /*      design capacity of warning */
    ACPI_BATTERY_LOW      = 0x20,   /*      design capacity of low */
    ACPI_BATTERY_PSR      = 0x24,   /* _PSR: 1 on AC */
    ACPI_BATTERY_EVENTS   = 0x28,   /* ACPI_BATTERY_EV_* pending; write 1s to clear */
    ACPI_BATTERY_SIZE     = 0x2C,
};

enum {
    ACPI_BATTERY_EV_STATUS = 1,     /* Notify (BAT0, 0x80): _BST changed */
    ACPI_BATTERY_EV_INFO   = 2,     /* Notify (BAT0, 0x81): inserted or removed */
    ACPI_BATTERY_EV_AC     = 4,     /* Notify (ADP0, 0x80): _PSR changed */
};

typedef struct AcpiBattery {
    /* The machine's, set after gemu_device_add(). */
    void     *host;
    void    (*notify)(void *host);                      /* events pending: raise the GPE */
    void    (*power_lost)(void *host, const char *why); /* nothing powers the machine */
    uint64_t (*now_ns)(void *host);                     /* guest time */

    /* From the options. */
    uint32_t design_mwh, voltage_mv;

    /* Saved. */
    uint8_t  present, ac, inhibit;  /* battery in; AC plugged in; charging held off */
    uint8_t  events;                /* ACPI_BATTERY_EV_* the OS hasn't taken */
    uint8_t  last_pct;              /* the percent last reported */
    uint8_t  dead;                  /* power_lost() called; until AC or a charge */
    uint32_t drain_min, charge_min; /* full to empty on battery, empty to full on AC; 0 = held */
    uint64_t remain_uwh;            /* charge, in microwatt-hours */
    uint64_t frac;                  /* the remainder of the last step */
    uint64_t last_ns;               /* guest time of the last step */
} AcpiBattery;

/* The device's battery (its type's priv). */
AcpiBattery *acpi_battery_of(GemuDevice *d);

uint32_t acpi_battery_read(AcpiBattery *b, unsigned off);
void     acpi_battery_write(AcpiBattery *b, unsigned off, uint32_t v);

/* Run the simulation up to now: call often (each frame). */
void     acpi_battery_poll(AcpiBattery *b);

unsigned acpi_battery_percent(const AcpiBattery *b);
