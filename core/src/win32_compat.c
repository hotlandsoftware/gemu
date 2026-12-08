/*
 * win32_compat.c - the XP calls, made so gemu.exe also runs on Windows 2000
 * (gemu/win32_compat.h, gemu/win32_net.h).  Each wrapper asks the Windows
 * version: 5.1 (XP) or later, the XP function, looked up in its DLL at run
 * time; before that, the Windows 2000 way.
 */
#ifdef _WIN32
#define FD_SETSIZE 1024          /* as net.c: must precede winsock2.h */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gemu/win32_compat.h"
#include "gemu/win32_net.h"
/* below, the names are Windows' own again */
#undef getaddrinfo
#undef freeaddrinfo
#undef getnameinfo
#undef SetWindowSubclass
#undef DefSubclassProc
#undef InitCommonControlsEx
#undef GetAncestor
#undef AddFontMemResourceEx
#undef RemoveFontMemResourceEx

#ifndef AI_NUMERICSERV
#  define AI_NUMERICSERV 0x0008
#endif

bool gemu_win_at_least(unsigned major, unsigned minor) {
    /* Asked once; the answer never changes (two threads asking first both
     * work it out, alike).  GetVersionEx tells an 8.1-or-later Windows as 6.2
     * without a manifest saying otherwise: still "later than XP". */
    static volatile LONG ver;    /* major << 8 | minor, 0 until asked */
    if (!ver) {
        OSVERSIONINFOW vi = { .dwOSVersionInfoSize = sizeof vi };
        LONG v = GetVersionExW(&vi) ? (LONG)(vi.dwMajorVersion << 8 | (vi.dwMinorVersion & 0xFF))
                                    : 0x0500;
        InterlockedExchange(&ver, v);
    }
    return (unsigned)ver >= (major << 8 | minor);
}

/* ── comctl32: subclassing ───────────────────────────────────────────────── */

typedef BOOL (WINAPI *SetSubclassFn)(HWND, SUBCLASSPROC, UINT_PTR, DWORD_PTR);
typedef LRESULT (WINAPI *DefSubclassFn)(HWND, UINT, WPARAM, LPARAM);

/* By name from XP on; Windows 2000's comctl32 (5.81) exports them by
 * ordinal only - the same ordinals XP's still has. */
static FARPROC comctl32_proc(const char *name, WORD ordinal) {
    HMODULE cc = GetModuleHandleA("comctl32.dll");
    if (!cc) cc = LoadLibraryA("comctl32.dll");
    if (!cc) return NULL;
    return GetProcAddress(cc, gemu_win_at_least(5, 1) ? name : (LPCSTR)(ULONG_PTR)ordinal);
}

BOOL gemu_SetWindowSubclass(HWND hwnd, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR data) {
    static SetSubclassFn fn;
    if (!fn) fn = (SetSubclassFn)(void (*)(void))comctl32_proc("SetWindowSubclass", 410);
    return fn ? fn(hwnd, proc, id, data) : FALSE;
}

LRESULT gemu_DefSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    static DefSubclassFn fn;
    if (!fn) fn = (DefSubclassFn)(void (*)(void))comctl32_proc("DefSubclassProc", 413);
    /* only reached from a subclass procedure, so SetWindowSubclass found
     * its DLL; DefWindowProc is the last resort all the same */
    return fn ? fn(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

/* A function of a DLL the process has loaded (user32, gdi32, comctl32) */
static FARPROC dll_proc(const char *dll, const char *name) {
    HMODULE m = GetModuleHandleA(dll);
    if (!m) m = LoadLibraryA(dll);
    return m ? GetProcAddress(m, name) : NULL;
}

/* ── comctl32: InitCommonControlsEx ──────────────────────────────────────── */

typedef BOOL (WINAPI *InitCCExFn)(const INITCOMMONCONTROLSEX *);

/* Not a version of Windows but of comctl32: NT 4's own is 4.00, without it;
 * Internet Explorer 3 and later bring 4.70+.  Every 2000 has it. */
BOOL gemu_InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc) {
    static InitCCExFn fn;
    static bool looked;
    if (!looked) {
        fn = (InitCCExFn)(void (*)(void))dll_proc("comctl32.dll", "InitCommonControlsEx");
        looked = true;
    }
    if (fn) return fn(icc);
    InitCommonControls();        /* registers every class comctl32 has */
    return TRUE;
}

/* ── user32: GetAncestor ─────────────────────────────────────────────────── */

typedef HWND (WINAPI *GetAncestorFn)(HWND, UINT);

static HWND ancestor_nt4(HWND hwnd, UINT flags) {
    if (!IsWindow(hwnd)) return NULL;
    HWND parent;
    switch (flags) {
    case GA_PARENT:      /* the parent proper - not an owner */
        return (GetWindowLongW(hwnd, GWL_STYLE) & WS_CHILD) ? GetParent(hwnd) : GetDesktopWindow();
    case GA_ROOT:        /* up the parents while it's a child window */
        while ((GetWindowLongW(hwnd, GWL_STYLE) & WS_CHILD) && (parent = GetParent(hwnd)))
            hwnd = parent;
        return hwnd;
    case GA_ROOTOWNER:   /* up parents and owners alike */
        while ((parent = GetParent(hwnd)))
            hwnd = parent;
        return hwnd;
    default:
        return NULL;
    }
}

HWND gemu_GetAncestor(HWND hwnd, UINT flags) {
    static GetAncestorFn fn;
    if (!fn && gemu_win_at_least(5, 0))
        fn = (GetAncestorFn)(void (*)(void))dll_proc("user32.dll", "GetAncestor");
    return fn ? fn(hwnd, flags) : ancestor_nt4(hwnd, flags);
}

/* ── gdi32: one-colour fills, fonts from memory ──────────────────────────── */

typedef COLORREF (WINAPI *SetDCBrushColorFn)(HDC, COLORREF);

void gemu_fill_rect_color(HDC dc, const RECT *r, COLORREF color) {
    static SetDCBrushColorFn fn;
    if (!fn && gemu_win_at_least(5, 0))
        fn = (SetDCBrushColorFn)(void (*)(void))dll_proc("gdi32.dll", "SetDCBrushColor");
    if (fn) {
        fn(dc, color);
        FillRect(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
        return;
    }
    HBRUSH b = CreateSolidBrush(color);
    if (!b) return;
    FillRect(dc, r, b);
    DeleteObject(b);
}

typedef HANDLE (WINAPI *AddFontMemFn)(PVOID, DWORD, PVOID, DWORD *);
typedef BOOL (WINAPI *RemoveFontMemFn)(HANDLE);

/* NT 4: the file the font was added from */
typedef struct { char path[MAX_PATH]; } FontFile;

static bool fonts_from_memory(AddFontMemFn *add, RemoveFontMemFn *rem) {
    static AddFontMemFn a;
    static RemoveFontMemFn r;
    static bool looked;
    if (!looked) {
        if (gemu_win_at_least(5, 0)) {
            a = (AddFontMemFn)(void (*)(void))dll_proc("gdi32.dll", "AddFontMemResourceEx");
            r = (RemoveFontMemFn)(void (*)(void))dll_proc("gdi32.dll", "RemoveFontMemResourceEx");
            if (!a || !r) a = NULL, r = NULL;
        }
        looked = true;
    }
    *add = a;
    *rem = r;
    return a != NULL;
}

HANDLE gemu_AddFontMemResourceEx(PVOID data, DWORD len, PVOID reserved, DWORD *n_fonts) {
    AddFontMemFn add;
    RemoveFontMemFn rem;
    if (fonts_from_memory(&add, &rem)) return add(data, len, reserved, n_fonts);
    if (n_fonts) *n_fonts = 0;
    /* a .ttf of its own in the temporary directory (one per process) */
    FontFile *f = calloc(1, sizeof *f);
    char dir[MAX_PATH];
    DWORD dl = GetTempPathA(sizeof dir, dir);
    if (!f || !dl || dl >= sizeof dir) { free(f); return NULL; }
    snprintf(f->path, sizeof f->path, "%sgemu-font-%lu-%p.ttf", dir,
             (unsigned long)GetCurrentProcessId(), (void *)data);
    HANDLE h = CreateFileA(f->path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(f); return NULL; }
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, len, &wrote, NULL) && wrote == len;
    CloseHandle(h);
    int n = ok ? AddFontResourceA(f->path) : 0;
    if (!n) {
        DeleteFileA(f->path);
        free(f);
        return NULL;
    }
    if (n_fonts) *n_fonts = (DWORD)n;
    return (HANDLE)f;
}

BOOL gemu_RemoveFontMemResourceEx(HANDLE h) {
    AddFontMemFn add;
    RemoveFontMemFn rem;
    if (!h) return FALSE;
    if (fonts_from_memory(&add, &rem)) return rem(h);
    FontFile *f = (FontFile *)h;
    BOOL ok = RemoveFontResourceA(f->path);
    DeleteFileA(f->path);
    free(f);
    return ok;
}

/* ── ws2_32: name lookups ────────────────────────────────────────────────── */

typedef int (WSAAPI *GetAddrInfoFn)(const char *, const char *, const struct addrinfo *,
                                    struct addrinfo **);
typedef void (WSAAPI *FreeAddrInfoFn)(struct addrinfo *);
typedef int (WSAAPI *GetNameInfoFn)(const struct sockaddr *, socklen_t, char *, DWORD, char *,
                                    DWORD, int);

static GetAddrInfoFn  xp_getaddrinfo;
static FreeAddrInfoFn xp_freeaddrinfo;
static GetNameInfoFn  xp_getnameinfo;

/* True when ws2_32's own lookups are used (XP on): all three or none, so a
 * list is always freed by whoever made it. */
static bool xp_lookups(void) {
    static volatile LONG state;   /* 0 not yet, 1 XP's, 2 ours */
    if (!state) {
        LONG s = 2;
        HMODULE ws = GetModuleHandleA("ws2_32.dll");
        if (!ws) ws = LoadLibraryA("ws2_32.dll");
        if (gemu_win_at_least(5, 1) && ws) {
            GetAddrInfoFn ga = (GetAddrInfoFn)(void (*)(void))GetProcAddress(ws, "getaddrinfo");
            FreeAddrInfoFn fa = (FreeAddrInfoFn)(void (*)(void))GetProcAddress(ws, "freeaddrinfo");
            GetNameInfoFn gn = (GetNameInfoFn)(void (*)(void))GetProcAddress(ws, "getnameinfo");
            if (ga && fa && gn) {
                xp_getaddrinfo = ga;
                xp_freeaddrinfo = fa;
                xp_getnameinfo = gn;
                s = 1;
            }
        }
        InterlockedExchange(&state, s);
    }
    return state == 1;
}

/* Windows 2000: one IPv4 answer, its address beside it in one allocation */
typedef struct {
    struct addrinfo    ai;
    struct sockaddr_in sin;
} V4Answer;

#define V4_MAX_ADDRS 16

static int v4_error(void) {
    switch (WSAGetLastError()) {
    case WSAHOST_NOT_FOUND: case WSANO_DATA: return EAI_NONAME;
    case WSATRY_AGAIN:                       return EAI_AGAIN;
    case WSA_NOT_ENOUGH_MEMORY:              return EAI_MEMORY;
    default:                                 return EAI_FAIL;
    }
}

static void v4_freeaddrinfo(struct addrinfo *ai) {
    while (ai) {
        struct addrinfo *next = ai->ai_next;
        free(ai->ai_canonname);
        free(ai);                 /* the V4Answer it starts */
        ai = next;
    }
}

static int v4_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                          struct addrinfo **res) {
    int family = hints ? hints->ai_family : AF_UNSPEC;
    int flags = hints ? hints->ai_flags : 0;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    *res = NULL;
    if (family != AF_UNSPEC && family != AF_INET) return EAI_FAMILY;
    if ((!node || !*node) && (!service || !*service)) return EAI_NONAME;

    /* the port: a number, or a service name unless AI_NUMERICSERV */
    unsigned long port = 0;
    if (service && *service) {
        char *end;
        port = strtoul(service, &end, 10);
        if (*end || port > 65535) {
            if (flags & AI_NUMERICSERV) return EAI_NONAME;
            struct servent *se = getservbyname(service, socktype == SOCK_DGRAM ? "udp" : "tcp");
            if (!se) return EAI_SERVICE;
            port = ntohs(se->s_port);
        }
    }

    /* the addresses: none given is any (to listen) or loopback; a dotted
     * quad is itself; a name goes to the resolver */
    struct in_addr addrs[V4_MAX_ADDRS];
    int n = 0;
    const char *canon = NULL;
    if (!node || !*node) {
        addrs[n++].s_addr = htonl((flags & AI_PASSIVE) ? INADDR_ANY : INADDR_LOOPBACK);
    } else {
        unsigned long a = inet_addr(node);
        if (a != INADDR_NONE || strcmp(node, "255.255.255.255") == 0) {
            addrs[n++].s_addr = a;
            canon = node;
        } else {
            if (flags & AI_NUMERICHOST) return EAI_NONAME;
            struct hostent *he = gethostbyname(node);
            if (!he) return v4_error();
            if (he->h_addrtype != AF_INET || he->h_length != 4) return EAI_FAMILY;
            /* each address once: a resolver can repeat one (Wine's does
             * for localhost), and a listener can't bind it twice */
            for (int i = 0; he->h_addr_list[i] && n < V4_MAX_ADDRS; i++) {
                struct in_addr a4;
                memcpy(&a4, he->h_addr_list[i], 4);
                int j = 0;
                while (j < n && addrs[j].s_addr != a4.s_addr) j++;
                if (j == n) addrs[n++] = a4;
            }
            if (!n) return EAI_NODATA;
            canon = he->h_name;
        }
    }

    struct addrinfo *head = NULL, **tail = &head;
    for (int i = 0; i < n; i++) {
        V4Answer *v = calloc(1, sizeof *v);
        if (!v) { v4_freeaddrinfo(head); return EAI_MEMORY; }
        v->sin.sin_family = AF_INET;
        v->sin.sin_port = htons((u_short)port);
        v->sin.sin_addr = addrs[i];
        v->ai.ai_family = AF_INET;
        v->ai.ai_socktype = socktype;
        v->ai.ai_protocol = protocol;
        v->ai.ai_addrlen = sizeof v->sin;
        v->ai.ai_addr = (struct sockaddr *)&v->sin;
        if (i == 0 && (flags & AI_CANONNAME) && canon) {
            v->ai.ai_canonname = _strdup(canon);
            if (!v->ai.ai_canonname) { free(v); v4_freeaddrinfo(head); return EAI_MEMORY; }
        }
        *tail = &v->ai;
        tail = &v->ai.ai_next;
    }
    *res = head;
    return 0;
}

static int v4_copy(char *out, DWORD len, const char *s) {
    if (strlen(s) >= len) return WSAEFAULT;     /* as ws2_32's: the buffer's too small */
    strcpy(out, s);
    return 0;
}

static int v4_getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen,
                          char *serv, DWORD servlen, int flags) {
    if (!sa || salen < (socklen_t)sizeof(struct sockaddr_in) || sa->sa_family != AF_INET)
        return EAI_FAMILY;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
    if (host && hostlen) {
        const char *name = NULL;
        char shortname[NI_MAXHOST];
        if (!(flags & NI_NUMERICHOST)) {
            struct hostent *he = gethostbyaddr((const char *)&sin->sin_addr, 4, AF_INET);
            if (he && he->h_name) {
                name = he->h_name;
                if (flags & NI_NOFQDN) {
                    snprintf(shortname, sizeof shortname, "%s", name);
                    char *dot = strchr(shortname, '.');
                    if (dot) *dot = 0;
                    name = shortname;
                }
            } else if (flags & NI_NAMEREQD) {
                return EAI_NONAME;
            }
        }
        int e = v4_copy(host, hostlen, name ? name : inet_ntoa(sin->sin_addr));
        if (e) return e;
    }
    if (serv && servlen) {
        char num[8];
        const char *name = NULL;
        if (!(flags & NI_NUMERICSERV)) {
            struct servent *se = getservbyport(sin->sin_port, (flags & NI_DGRAM) ? "udp" : "tcp");
            if (se) name = se->s_name;
        }
        if (!name) {
            snprintf(num, sizeof num, "%u", ntohs(sin->sin_port));
            name = num;
        }
        int e = v4_copy(serv, servlen, name);
        if (e) return e;
    }
    return 0;
}

int gemu_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                     struct addrinfo **res) {
    return xp_lookups() ? xp_getaddrinfo(node, service, hints, res)
                        : v4_getaddrinfo(node, service, hints, res);
}

void gemu_freeaddrinfo(struct addrinfo *ai) {
    if (xp_lookups()) xp_freeaddrinfo(ai);
    else v4_freeaddrinfo(ai);
}

int gemu_getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, DWORD hostlen,
                     char *serv, DWORD servlen, int flags) {
    return xp_lookups() ? xp_getnameinfo(sa, salen, host, hostlen, serv, servlen, flags)
                        : v4_getnameinfo(sa, salen, host, hostlen, serv, servlen, flags);
}
#endif
