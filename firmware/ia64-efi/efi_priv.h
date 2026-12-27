#pragma once
/* GEMU EFI's internals, shared by its files (not for machines). */
#include "gemu_efi.h"
#include <stdarg.h>

#define EFI_VERSION "0.3"

#define EFI_COLS (GEMU_EFI_SCREEN_W / 8)        /* the 8x16 font: 100 x 37 */
#define EFI_ROWS (GEMU_EFI_SCREEN_H / 16)
#define EFI_LINE_MAX 120
#define EFI_MAX_DEVICES 16

/* Colours, as EFI's text attributes: foreground | background << 4. */
enum {
    EFI_BLACK, EFI_BLUE, EFI_GREEN, EFI_CYAN, EFI_RED, EFI_MAGENTA, EFI_BROWN,
    EFI_LIGHTGRAY, EFI_DARKGRAY, EFI_LIGHTBLUE, EFI_LIGHTGREEN, EFI_LIGHTCYAN,
    EFI_LIGHTRED, EFI_LIGHTMAGENTA, EFI_YELLOW, EFI_WHITE,
};
#define EFI_ATTR(fg, bg) ((uint8_t)((fg) | (bg) << 4))
#define EFI_NORMAL    EFI_ATTR(EFI_LIGHTGRAY, EFI_BLACK)
#define EFI_BRIGHT    EFI_ATTR(EFI_WHITE, EFI_BLACK)
#define EFI_TITLE     EFI_ATTR(EFI_WHITE, EFI_BLUE)
#define EFI_HIGHLIGHT EFI_ATTR(EFI_BLACK, EFI_LIGHTGRAY)
#define EFI_DIM       EFI_ATTR(EFI_DARKGRAY, EFI_BLACK)

/* Keys, as the firmware sees them. */
enum {
    EFI_KEY_NONE = 0,
    EFI_KEY_ENTER = 0x100, EFI_KEY_ESC, EFI_KEY_BACKSPACE, EFI_KEY_TAB,
    EFI_KEY_UP, EFI_KEY_DOWN, EFI_KEY_LEFT, EFI_KEY_RIGHT,
    EFI_KEY_HOME, EFI_KEY_END, EFI_KEY_PGUP, EFI_KEY_PGDN, EFI_KEY_DELETE,
    EFI_KEY_F1,                                 /* F1-F12 in order */
};

typedef enum {
    EFI_PHASE_MENU,         /* the boot manager */
    EFI_PHASE_MESSAGE,      /* boot messages: a key returns to the menu */
    EFI_PHASE_SHELL,
    EFI_PHASE_IMAGE,        /* an image runs on the processor */
} EfiPhase;

typedef enum {
    EFI_MENU_MAIN,
    EFI_MENU_BOOT_FROM,
} EfiMenu;

typedef enum {
    EFI_TIMER_NONE,
    EFI_TIMER_AUTOBOOT,     /* the menu's countdown */
    EFI_TIMER_REBOOT,       /* -boot reboot-timeout after a failed boot */
} EfiTimer;

/* ── Booting (efi_boot.h's world): what runs while an image does ─────── */

#define EFI_PAGE        4096u
#define EFI_MAX_MAP     256
#define EFI_MAX_HANDLES 128
#define EFI_MAX_PROTOS  384
#define EFI_MAX_EVENTS  64      /* notify_left is a bit mask of them */
#define EFI_MAX_IMAGES  16
#define EFI_MAX_BLK     32
#define EFI_MAX_FILES   48
#define EFI_MAX_CONFIG  16
#define EFI_MAX_VMAP    16      /* runtime regions SetVirtualAddressMap maps */
#define EFI_MAX_STARTS  8
#define EFI_VAR_STORE   32768
#define EFI_KEY_QUEUE   32

typedef struct {
    uint32_t type, pad;
    uint64_t start, pages, attr;
} EfiMapEntry;

typedef struct {                /* one protocol on one handle */
    uint64_t handle, iface;
    uint8_t  guid[16];
} EfiProto;

typedef struct {
    uint8_t  live, signaled, timer, kind;   /* timer: 0 off, 1 periodic, 2 relative */
    uint32_t type, tpl, pad;
    uint64_t notify, ctx, trigger_ns, period_ns;
} EfiEvent;
enum { EFI_EVENT_PLAIN, EFI_EVENT_KEY };

typedef struct {
    uint8_t  live, started, pad[2];
    uint32_t subsystem;
    uint64_t handle, base, pages, entry, loaded;
    uint32_t rel_rva, rel_len;  /* its base relocations: for a runtime driver's
                                 * move to SetVirtualAddressMap's addresses */
} EfiImage;

/* A block device or a partition of one, and its FAT if it has one. */
typedef struct {
    uint8_t  live, dev, kind, fat;          /* dev: index in GemuEfi.dev[] */
    uint8_t  sig_type, mbr_type, pad[2];
    uint32_t part_no, block_size, media_id;
    uint64_t start, blocks;                 /* in the device's blocks */
    uint8_t  sig[16];
    uint64_t handle, blockio, diskio, sfs, dp;  /* guest addresses */
    /* FAT (fat = 12, 16 or 32): offsets in bytes from the partition's start */
    uint32_t fat_sec, fat_clus, root_entries, root_clus, clusters;
    uint64_t fat_off, root_off, data_off;
} EfiBlk;
enum { EFI_BLK_WHOLE, EFI_BLK_MBR, EFI_BLK_GPT, EFI_BLK_ELTORITO };

typedef struct {
    uint8_t  live, dir, blk, pad;
    uint32_t first_clus, attr;
    uint64_t size, pos;
    uint16_t date, time;
    uint32_t cur_clus, cur_idx;             /* where pos's cluster was last found */
    uint64_t addr;                          /* its EFI_FILE_PROTOCOL */
    char     path[256];                     /* from the volume's root: "\\EFI\\BOOT" */
} EfiFile;

typedef struct {                /* a StartImage the image hasn't returned from */
    uint8_t  image, ok, pad[6];
} EfiStart;

typedef struct {
    uint8_t  active;            /* the runtime below is set up */
    uint8_t  exited;            /* ExitBootServices was called */
    uint16_t n_map;
    uint8_t  n_starts, pad0;
    uint32_t map_key, tpl;
    uint16_t n_protos, n_config;
    uint16_t key_head, key_n;
    uint16_t keys[EFI_KEY_QUEUE][2];        /* scan code, character */
    uint64_t monotonic, stall_until;
    uint64_t launch_image;      /* the boot manager's image */
    uint32_t var_used;
    uint16_t boot_current;
    uint8_t  con_mode, con_visible;
    /* The firmware's guest memory */
    uint64_t code, desc, systab, bs, rt, conin, conout, con_mode_addr, config;
    uint64_t handles, events, files, blks, vendor, launch, start_image, ret_stub, ivt;
    uint64_t stack_top, bsp, pool, pool_left, pool_type, sal_table;
    uint64_t conin_handle, conout_handle;
    uint64_t fpswa;             /* the FPSWA interface; 0: none */
    EfiMapEntry map[EFI_MAX_MAP];
    uint8_t  handle_live[EFI_MAX_HANDLES];
    EfiProto protos[EFI_MAX_PROTOS];
    EfiEvent ev[EFI_MAX_EVENTS];
    EfiImage images[EFI_MAX_IMAGES];
    EfiBlk   blk[EFI_MAX_BLK];
    EfiFile  file[EFI_MAX_FILES];
    EfiStart starts[EFI_MAX_STARTS];
    /* SetVirtualAddressMap: where the OS put the runtime regions */
    uint8_t  virtual_mode;      /* it was called (once only) */
    uint8_t  n_vmap;
    /* ExitBootServices / SetVirtualAddressMap calling notify functions:
     * the service (0: none), the events still to notify (bit i: ev[i]) */
    uint16_t notifying;
    uint8_t  pad_vmap[4];
    uint64_t notify_left;
    struct { uint64_t pa, va, size; } vmap[EFI_MAX_VMAP];
    uint8_t  vars[EFI_VAR_STORE];
} EfiRun;

/* Everything that is state (saved with the machine): plain data only. */
typedef struct {
    uint32_t magic;             /* EFI_STATE_MAGIC: the layout's version */
    uint8_t  phase, menu, sel, timer;
    uint8_t  once_used;         /* -boot once= has had its power-on */
    uint8_t  cursor_on;         /* the shell's cursor is drawn */
    uint8_t  attr;
    uint8_t  n_seq;
    uint8_t  seq[3];            /* the boot order: GemuEfiMedia, best first */
    uint8_t  pad[3];
    uint16_t row, col;          /* the console's cursor */
    uint16_t line_len;
    uint64_t clock_ns;          /* the firmware's time: advances while polled */
    uint64_t timer_ns;          /* when the timer fires, on clock_ns */
    uint64_t timer_shown;       /* the seconds left last shown */
    char     line[EFI_LINE_MAX + 1];
    uint16_t cells[EFI_ROWS][EFI_COLS];         /* character | attribute << 8 */
    uint16_t cols, rows;                        /* the console's size: ConOut's mode */
    uint8_t  from_shell;                        /* the running image was the shell's */
    uint8_t  shift;                             /* Shift keys held (bit 0 left, 1 right) */
    uint8_t  pad2[2];
    /* A boot under way (efi_boot): what to boot after the Driver####
     * entries, the next of those, and whether one is running now. */
    uint8_t  boot_seq[3], boot_n, boot_auto;
    uint8_t  driver_at, driver_running;         /* 1 running, 2 returned */
    uint8_t  pad3;
    uint16_t boot_pick;                         /* the menu's Boot####, + 1: 0 none */
    uint8_t  con_asked;                         /* the boot asked the console's mode */
    uint8_t  gfx_mode;                          /* the screen's mode + 1: 0 the default */
    uint16_t gfx_stride;                        /* its pixels a row; 0: as the platform said */
    uint8_t  pad4[2];
    EfiRun   run;
} EfiState;
#define EFI_STATE_MAGIC 0x34494645u             /* "EFI4" */

struct GemuEfi {
    GemuEfiPlatform    p;
    GemuEfiBootOptions boot;
    EfiState           st;
    /* Host side, not state: */
    uint32_t *fb;
    unsigned  stride;
    uint64_t  last_ns;          /* the clock at the last poll; 0 = not yet */
    uint8_t   nv[EFI_VAR_STORE];        /* the non-volatile variables: */
    uint32_t  nv_used;                  /* what each reset starts with */
    bool      xlate;            /* in a runtime call from the OS: guest
                                 * pointers are virtual (p.translate) */
    uint64_t  untranslated;     /* in it: the first guest address that had no
                                 * translation (0: none) */
    uint64_t  touched;          /* the address the touch routine last loaded
                                 * from, for the call that is running again */
    unsigned  n_dev;
    GemuEfiDevice dev[EFI_MAX_DEVICES];
    unsigned  dev_index[EFI_MAX_DEVICES];   /* the platform's number for each */
};

/* efi_console.c: a text console on the framebuffer. */
void efi_con_init(GemuEfi *e);
void efi_con_redraw(GemuEfi *e);
void efi_con_clear(GemuEfi *e);
void efi_con_attr(GemuEfi *e, uint8_t attr);
void efi_con_goto(GemuEfi *e, unsigned row, unsigned col);
void efi_con_putc(GemuEfi *e, char c);
void efi_con_puts(GemuEfi *e, const char *s);
void efi_con_printf(GemuEfi *e, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
/* Row `row` from column `col` to the end: blanks in `attr`, then `text`. */
void efi_con_line(GemuEfi *e, unsigned row, unsigned col, uint8_t attr, const char *text);
void efi_con_cursor(GemuEfi *e, bool on);
unsigned efi_con_cols(const GemuEfi *e);
unsigned efi_con_rows(const GemuEfi *e);
void efi_con_putc16(GemuEfi *e, uint16_t ch);       /* a CHAR16, as ConOut gets it */
/* The screen's modes (the Graphics Output Protocol's, 32 bits a pixel):
 * 640x480, 800x600 (the firmware's own, EFI_GFX_DEFAULT), 1024x768,
 * 1280x1024.  The console's cells are drawn from the top left, as many as
 * the mode holds. */
#define EFI_GFX_MODES   4u
#define EFI_GFX_DEFAULT 1u
unsigned efi_gfx_mode(const GemuEfi *e);
void     efi_gfx_size(unsigned mode, unsigned *w, unsigned *h);
/* Switch the screen to `mode` (cleared): false if there's no screen.  With
 * redraw the console is drawn again on it. */
bool     efi_gfx_set(GemuEfi *e, unsigned mode, bool redraw);
/* The screen's pixels and their row length, for drawing into (NULL: none). */
uint32_t *efi_gfx_pixels(GemuEfi *e, unsigned *stride);

/* efi_bootmgr.c */
void efi_scan_devices(GemuEfi *e);
const char *efi_media_name(GemuEfiMedia m);
void efi_enter_menu(GemuEfi *e, bool countdown);
/* The image the boot manager started returned (status) or failed: its
 * messages, then a key for the menu. */
void efi_import_options(GemuEfi *e);

/* efi_acpi.c: the ACPI tables (their RSDP) and SMBIOS (its entry point),
 * from the platform's hardware; 0 if there's none or no room. */
uint64_t efi_acpi_build(GemuEfi *e);
uint64_t efi_smbios_build(GemuEfi *e);
void efi_boot_ended(GemuEfi *e, const char *why);
/* A Driver#### image returned `status`: the boot goes on. */
void efi_boot_driver_done(GemuEfi *e, uint64_t status);
/* Start the image at `path` on blk k with these load options: true if the
 * processor now runs it. */
bool efi_start_file(GemuEfi *e, int k, const char *path, const uint8_t *options,
                    uint32_t options_len, int boot_number);

/* ── Booting ───────────────────────────────────────────────────────────── */

#define EFI_ERR(n)               ((UINT64_C(1) << 63) | (n))
#define EFI_SUCCESS              UINT64_C(0)
#define EFI_LOAD_ERROR           EFI_ERR(1)
#define EFI_INVALID_PARAMETER    EFI_ERR(2)
#define EFI_UNSUPPORTED          EFI_ERR(3)
#define EFI_BAD_BUFFER_SIZE      EFI_ERR(4)
#define EFI_BUFFER_TOO_SMALL     EFI_ERR(5)
#define EFI_NOT_READY            EFI_ERR(6)
#define EFI_DEVICE_ERROR         EFI_ERR(7)
#define EFI_WRITE_PROTECTED      EFI_ERR(8)
#define EFI_OUT_OF_RESOURCES     EFI_ERR(9)
#define EFI_VOLUME_CORRUPTED     EFI_ERR(10)
#define EFI_NO_MEDIA             EFI_ERR(12)
#define EFI_NOT_FOUND            EFI_ERR(14)
#define EFI_ACCESS_DENIED        EFI_ERR(15)
#define EFI_ALREADY_STARTED      EFI_ERR(20)
#define EFI_ABORTED              EFI_ERR(21)

/* Memory types */
enum {
    EfiReservedMemoryType, EfiLoaderCode, EfiLoaderData, EfiBootServicesCode,
    EfiBootServicesData, EfiRuntimeServicesCode, EfiRuntimeServicesData,
    EfiConventionalMemory, EfiUnusableMemory, EfiACPIReclaimMemory,
    EfiACPIMemoryNVS, EfiMemoryMappedIO, EfiMemoryMappedIOPortSpace, EfiPalCode,
    EfiMaxMemoryType
};

/* The services: each a guest stub (efi_ia64.c) that gets here with its
 * number in r2.  X(name, handler) */
#define EFI_SERVICES(X) \
    X(RaiseTPL, bs_raise_tpl) X(RestoreTPL, bs_restore_tpl) \
    X(AllocatePages, bs_allocate_pages) X(FreePages, bs_free_pages) \
    X(GetMemoryMap, bs_get_memory_map) X(AllocatePool, bs_allocate_pool) \
    X(FreePool, bs_free_pool) X(CreateEvent, bs_create_event) \
    X(SetTimer, bs_set_timer) X(WaitForEvent, bs_wait_for_event) \
    X(SignalEvent, bs_signal_event) X(CloseEvent, bs_close_event) \
    X(CheckEvent, bs_check_event) \
    X(InstallProtocolInterface, bs_install_protocol) \
    X(ReinstallProtocolInterface, bs_reinstall_protocol) \
    X(UninstallProtocolInterface, bs_uninstall_protocol) \
    X(HandleProtocol, bs_handle_protocol) X(Reserved, bs_unsupported) \
    X(RegisterProtocolNotify, bs_unsupported) X(LocateHandle, bs_locate_handle) \
    X(LocateDevicePath, bs_locate_device_path) \
    X(InstallConfigurationTable, bs_install_config_table) \
    X(LoadImage, bs_load_image) X(StartImage, bs_unsupported) X(Exit, bs_exit) \
    X(UnloadImage, bs_unload_image) X(ExitBootServices, bs_exit_boot_services) \
    X(GetNextMonotonicCount, bs_next_monotonic) X(Stall, bs_stall) \
    X(SetWatchdogTimer, bs_success) X(ConnectController, bs_success) \
    X(DisconnectController, bs_success) X(OpenProtocol, bs_open_protocol) \
    X(CloseProtocol, bs_success) X(OpenProtocolInformation, bs_unsupported) \
    X(ProtocolsPerHandle, bs_protocols_per_handle) \
    X(LocateHandleBuffer, bs_locate_handle_buffer) X(LocateProtocol, bs_locate_protocol) \
    X(InstallMultipleProtocolInterfaces, bs_install_multiple) \
    X(UninstallMultipleProtocolInterfaces, bs_uninstall_multiple) \
    X(CalculateCrc32, bs_calculate_crc32) X(CopyMem, bs_copy_mem) X(SetMem, bs_set_mem) \
    /* runtime services */ \
    X(GetTime, rt_get_time) X(SetTime, rt_unsupported) X(GetWakeupTime, rt_unsupported) \
    X(SetWakeupTime, rt_unsupported) X(SetVirtualAddressMap, rt_set_virtual_map) \
    X(ConvertPointer, rt_convert_pointer) X(GetVariable, rt_get_variable) \
    X(GetNextVariableName, rt_get_next_variable) X(SetVariable, rt_set_variable) \
    X(GetNextHighMonotonicCount, rt_next_high_monotonic) X(ResetSystem, rt_reset_system) \
    /* the console */ \
    X(ConInReset, con_in_reset) X(ConInReadKeyStroke, con_in_read_key) \
    X(ConOutReset, con_out_reset) X(ConOutOutputString, con_out_string) \
    X(ConOutTestString, con_out_test_string) X(ConOutQueryMode, con_out_query_mode) \
    X(ConOutSetMode, con_out_set_mode) X(ConOutSetAttribute, con_out_set_attribute) \
    X(ConOutClearScreen, con_out_clear) X(ConOutSetCursorPosition, con_out_set_cursor) \
    X(ConOutEnableCursor, con_out_enable_cursor) \
    /* block devices and files */ \
    X(BlockIoReset, bs_success) X(BlockIoReadBlocks, blk_read_blocks) \
    X(BlockIoWriteBlocks, blk_write_blocks) X(BlockIoFlushBlocks, bs_success) \
    X(DiskIoReadDisk, disk_read) X(DiskIoWriteDisk, disk_write) \
    X(OpenVolume, fs_open_volume) \
    X(FileOpen, file_open) X(FileClose, file_close) X(FileDelete, file_delete) \
    X(FileRead, file_read) X(FileWrite, file_write) X(FileGetPosition, file_get_position) \
    X(FileSetPosition, file_set_position) X(FileGetInfo, file_get_info) \
    X(FileSetInfo, file_set_info) X(FileFlush, bs_success) \
    X(ImageUnload, bs_unsupported) \
    /* the screen: Graphics Output, UGA Draw */ \
    X(GopQueryMode, gop_query_mode) X(GopSetMode, gop_set_mode) X(GopBlt, gop_blt) \
    X(UgaGetMode, uga_get_mode) X(UgaSetMode, uga_set_mode) X(UgaBlt, gop_blt) \
    /* PCI I/O (efi_pci.c), in its table's order */ \
    X(PciIoPollMem, pci_poll_mem) X(PciIoPollIo, pci_poll_io) \
    X(PciIoMemRead, pci_mem_read) X(PciIoMemWrite, pci_mem_write) \
    X(PciIoIoRead, pci_io_read) X(PciIoIoWrite, pci_io_write) \
    X(PciIoPciRead, pci_cfg_read) X(PciIoPciWrite, pci_cfg_write) \
    X(PciIoCopyMem, pci_copy_mem) X(PciIoMap, pci_map) X(PciIoUnmap, bs_success) \
    X(PciIoAllocateBuffer, pci_allocate_buffer) X(PciIoFreeBuffer, pci_free_buffer) \
    X(PciIoFlush, bs_success) X(PciIoGetLocation, pci_get_location) \
    X(PciIoAttributes, pci_attributes) X(PciIoGetBarAttributes, pci_get_bar_attributes) \
    X(PciIoSetBarAttributes, bs_unsupported)

typedef struct {
    uint64_t a[8];              /* in0-in7 */
    uint64_t sp;                /* the caller's sp: arguments 9+ at sp+16 */
    uint64_t status;            /* r8 */
    bool     retry;             /* run the service again (it waits) */
    bool     is_retry;          /* this is such a run */
    /* With retry: call fn(arg0, arg1) first - fn a function descriptor,
     * or (call_entry) code of the firmware's own at that address */
    uint64_t call_fn, call_arg[2], call_entry;
} EfiCall;

typedef void EfiServiceFn(GemuEfi *e, EfiCall *c);
#define X(name, fn) EFI_SVC_##name,
enum { EFI_SERVICES(X) EFI_SVC_COUNT };
#undef X
#define X(name, fn) EfiServiceFn fn;
EFI_SERVICES(X)
#undef X

/* Guest-only routines (efi_ia64.c), and the vector table's break: */
enum { EFI_ROUTINE_START = 0x1000, EFI_ROUTINE_START_DONE, EFI_ROUTINE_LAUNCH,
       EFI_ROUTINE_LAUNCH_DONE, EFI_ROUTINE_VECTOR = 0x1100 /* + vector */ };

/* efi_ia64.c: the guest code */
#define EFI_THUNK_SIZE 32u
/* A service's thunk: to_routine bytes on is the service routine. */
void     efi_ia64_thunk(uint8_t *at, unsigned service, int64_t to_routine);
#define EFI_SERVICE_ROUTINE_SIZE 0xC0u
unsigned efi_ia64_service_routine(uint8_t *at, uint64_t retry);
/* the touch routine, at a fixed place in the runtime code (EfiRun has no
 * field for it: older saved states lack it, and the firmware checks it is
 * there before using it) */
#define EFI_TOUCH_ROUTINE_OFF 0x7F00u   /* from EfiRun.code */
unsigned efi_ia64_touch_routine(uint8_t *at);
/* The start routine (StartImage), the launch routine and the return stub;
 * sizes in bytes. */
unsigned efi_ia64_start_routine(uint8_t *at);
unsigned efi_ia64_launch_routine(uint8_t *at, uint64_t addr);
unsigned efi_ia64_ret_stub(uint8_t *at);
/* efi_image.c: runtime drivers' images to where SetVirtualAddressMap put
 * them (va(pa) the address there, 0 if none). */
void     efi_image_to_virtual(GemuEfi *e, uint64_t (*va)(GemuEfi *e, uint64_t pa));
unsigned efi_ia64_pal_stub(uint8_t *at, uint64_t imm);
unsigned efi_ia64_sal_stub(uint8_t *at, uint64_t imm);
void     efi_ia64_ivt(uint8_t *at, uint64_t ram_top);    /* 32 KB */
/* A movl's 64-bit immediate in a bundle (PE IA64_IMM64 relocations). */
uint64_t efi_ia64_movl_get(const uint8_t *bundle);
void     efi_ia64_movl_set(uint8_t *bundle, uint64_t v);

/* efi_mem.c: guest memory */
#define EFI_PHYS(a) ((a) & UINT64_C(0x000FFFFFFFFFFFFF))
bool     efi_mem_ok(GemuEfi *e, uint64_t addr, uint64_t len);
uint8_t *efi_mem(GemuEfi *e, uint64_t addr, uint64_t len);     /* NULL if out of RAM */
uint64_t efi_rd(GemuEfi *e, uint64_t addr, unsigned size);
bool     efi_wr(GemuEfi *e, uint64_t addr, uint64_t v, unsigned size);
bool     efi_read_guid(GemuEfi *e, uint64_t addr, uint8_t guid[16]);
/* A guest CHAR16 string to ASCII (others as '?'); false if unreadable. */
bool     efi_rd_str16(GemuEfi *e, uint64_t addr, char *out, size_t len);
void     efi_mem_init(GemuEfi *e);
uint64_t efi_alloc_pages(GemuEfi *e, int how, uint32_t type, uint64_t pages, uint64_t addr);
bool     efi_free_pages(GemuEfi *e, uint64_t addr, uint64_t pages);
/* Firmware data from a pool, zeroed (never freed until the next boot). */
uint64_t efi_alloc_fw(GemuEfi *e, uint64_t size, uint32_t type);
uint64_t efi_alloc_pool(GemuEfi *e, uint32_t type, uint64_t size);
bool     efi_free_pool(GemuEfi *e, uint64_t addr);
enum { EFI_ALLOC_ANY, EFI_ALLOC_MAX, EFI_ALLOC_ADDRESS };

/* efi_services.c */
uint32_t efi_crc32(const void *data, size_t len, uint32_t crc);
bool     efi_guid_eq(const uint8_t *a, const uint8_t *b);
extern const uint8_t efi_guid_loaded_image[16], efi_guid_device_path[16],
    efi_guid_block_io[16], efi_guid_disk_io[16], efi_guid_sfs[16],
    efi_guid_text_in[16], efi_guid_text_out[16], efi_guid_file_info[16],
    efi_guid_fs_info[16], efi_guid_fs_label[16], efi_guid_global[16], efi_guid_sal[16];
uint64_t efi_new_handle(GemuEfi *e);
int      efi_handle_index(GemuEfi *e, uint64_t handle);
bool     efi_install(GemuEfi *e, uint64_t handle, const uint8_t guid[16], uint64_t iface);
uint64_t efi_find_proto(GemuEfi *e, uint64_t handle, const uint8_t guid[16]);
/* The descriptor (function pointer) of a service. */
uint64_t efi_fn(GemuEfi *e, unsigned service);
void     efi_table_crc(GemuEfi *e, uint64_t table);
/* Set up the runtime (memory, tables, console, devices) for a boot. */
bool     efi_run_init(GemuEfi *e);
void     efi_run_stop(GemuEfi *e);
bool     efi_var_set(GemuEfi *e, const uint8_t guid[16], const char *name,
                     uint32_t attrs, const void *data, uint32_t len);
bool     efi_var_get(GemuEfi *e, const uint8_t guid[16], const char *name,
                     void *data, uint32_t *len, uint32_t *attrs);
/* gemu_efi_key while an image runs: into ConIn's queue. */
void     efi_con_in_key(GemuEfi *e, int key);
uint64_t efi_dp_size(GemuEfi *e, uint64_t dp);

/* efi_disk.c: block devices, partitions, FAT */
void     efi_disk_init(GemuEfi *e);
/* A whole device's EfiBlk, or -1. */
int      efi_blk_of_dev(GemuEfi *e, unsigned dev);
bool     efi_blk_read(GemuEfi *e, int blk, uint64_t offset, void *buf, uint64_t len);
/* The device path of blk (a guest address, built once). */
uint64_t efi_blk_path(GemuEfi *e, int blk);
/* Open a file on a FAT blk by its path ("\EFI\BOOT\X.EFI"); its size,
 * and with data != NULL its contents (malloc'd). */
bool     efi_fat_load(GemuEfi *e, int blk, const char *path, uint8_t **data, uint64_t *size);
/* The blk of a device path's partition, and where the path goes on. */
int      efi_blk_from_path(GemuEfi *e, const uint8_t *dp, size_t len, size_t *rest);
/* Directory names under `dir` on blk: calls fn per entry. */
void     efi_fat_list(GemuEfi *e, int blk, const char *dir,
                      void (*fn)(GemuEfi *e, int blk, const char *path, bool is_dir,
                                 uint64_t size, void *ctx), void *ctx);

/* efi_pci.c: a handle with the PCI I/O protocol and a device path for each
 * function on bus 0 (none without the platform's bus callbacks). */
bool     efi_pci_init(GemuEfi *e);

/* efi_image.c */
/* Load a PE image into guest memory: its handle, or 0 (status in *st). */
uint64_t efi_image_load(GemuEfi *e, const uint8_t *data, uint64_t size, uint64_t parent,
                        uint64_t device, uint64_t file_path, uint64_t *st);
int      efi_image_index(GemuEfi *e, uint64_t handle);
/* Start the processor in the boot manager's image. */
bool     efi_image_launch(GemuEfi *e, uint64_t image);
void     efi_image_routine(GemuEfi *e, unsigned routine);

/* efi_shell.c */
void efi_shell_enter(GemuEfi *e);
void efi_shell_key(GemuEfi *e, int key);
/* Back from an image the shell started: why, then the prompt. */
void efi_shell_resume(GemuEfi *e, const char *why);
