# Itanium machines emulated by GEMU

## CPUs

| Name | Full name | Status | Notes |
|------|-----------|--------|-------|
| `merced` | Intel Itanium (Merced) | working | Few IA-32 functions are not implemented yet, enough implemented for XP 2002 and 2003 to install and boot. |

## Machines
| Name | Full name | Status | Notes |
|------|-----------|--------|-------|
| `i2000` | HP i2000 (2001) | preliminary | HP i2000 guest with 460GX chipset. Capable of running Intel SDV and certain guest operating systems. |

## Operating Systems
### i2000
| Name | Status | Notes |
|-------------------|---------|-----|
| Windows XP (2002) | working |     |
| Windows XP (2003) | working |     |
| HelenOS | partially working* | needs to be patched to work on i2000. input does not work yet |