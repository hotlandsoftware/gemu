#pragma once
/* -monitor vc under -display win32: the monitor's window
 * (monitor_vc_win32.c).  All on the thread that pumps the machine's window. */
#include <windows.h>

/* Open it (or bring it to the front), owned by the machine's window. */
void gemu_monitor_vc_win32_show(HWND owner);
/* Each poll: the monitor's new output into it; it opens for what the
 * monitor says between commands. */
void gemu_monitor_vc_win32_poll(HWND owner);
void gemu_monitor_vc_win32_close(void);
