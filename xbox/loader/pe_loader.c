/* The game-module loader: pe_loader.h says what and why. */
#include "pe_loader.h"

#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- system functions, looked up at run time (the UWP import library lacks the desktop ones) ---- */

typedef PVOID(WINAPI *VirtualAllocFromApp_t)(PVOID, SIZE_T, ULONG, ULONG);
typedef BOOL(WINAPI *VirtualProtectFromApp_t)(PVOID, SIZE_T, ULONG, PULONG);
typedef LPVOID(WINAPI *VirtualAlloc_t)(LPVOID, SIZE_T, DWORD, DWORD);
typedef BOOL(WINAPI *VirtualProtect_t)(LPVOID, SIZE_T, DWORD, PDWORD);
typedef BOOL(WINAPI *VirtualFree_t)(LPVOID, SIZE_T, DWORD);
typedef PVOID(WINAPI *AddVeh_t)(ULONG, PVECTORED_EXCEPTION_HANDLER);
typedef ULONG(WINAPI *RemoveVeh_t)(PVOID);
typedef BOOLEAN(WINAPI *RtlAddFunctionTable_t)(PRUNTIME_FUNCTION, DWORD, DWORD64);
typedef BOOLEAN(WINAPI *RtlDeleteFunctionTable_t)(PRUNTIME_FUNCTION);
typedef HMODULE(WINAPI *LoadPackagedLibrary_t)(LPCWSTR, DWORD);
typedef HMODULE(WINAPI *LoadLibraryExW_t)(LPCWSTR, HANDLE, DWORD);
typedef BOOL(WINAPI *FreeLibrary_t)(HMODULE);
typedef BOOL(WINAPI *FlushInstructionCache_t)(HANDLE, LPCVOID, SIZE_T);
typedef BOOL(WINAPI *DllMain_t)(HINSTANCE, DWORD, LPVOID);

static struct {
    int ready;
    VirtualAllocFromApp_t alloc_app;
    VirtualProtectFromApp_t protect_app;
    VirtualAlloc_t alloc;
    VirtualProtect_t protect;
    VirtualFree_t free_;
    AddVeh_t add_veh;
    RemoveVeh_t remove_veh;
    RtlAddFunctionTable_t add_table;
    RtlDeleteFunctionTable_t delete_table;
    LoadPackagedLibrary_t load_packaged;
    LoadLibraryExW_t load_ex;
    FreeLibrary_t free_library;
    FlushInstructionCache_t flush_icache;
} sys;

static FARPROC find_sys(const char *name) {
    static const wchar_t *dlls[] = {L"kernelbase.dll", L"kernel32.dll", L"ntdll.dll"};
    for (size_t i = 0; i < sizeof dlls / sizeof *dlls; ++i) {
        HMODULE h = GetModuleHandleW(dlls[i]);
        FARPROC p = h ? GetProcAddress(h, name) : NULL;
        if (p) return p;
    }
    return NULL;
}

static void sys_init(void) {
    if (sys.ready) return;
    sys.alloc_app = (VirtualAllocFromApp_t)find_sys("VirtualAllocFromApp");
    sys.protect_app = (VirtualProtectFromApp_t)find_sys("VirtualProtectFromApp");
    sys.alloc = (VirtualAlloc_t)find_sys("VirtualAlloc");
    sys.protect = (VirtualProtect_t)find_sys("VirtualProtect");
    sys.free_ = (VirtualFree_t)find_sys("VirtualFree");
    sys.add_veh = (AddVeh_t)find_sys("AddVectoredExceptionHandler");
    sys.remove_veh = (RemoveVeh_t)find_sys("RemoveVectoredExceptionHandler");
    sys.add_table = (RtlAddFunctionTable_t)find_sys("RtlAddFunctionTable");
    sys.delete_table = (RtlDeleteFunctionTable_t)find_sys("RtlDeleteFunctionTable");
    sys.load_packaged = (LoadPackagedLibrary_t)find_sys("LoadPackagedLibrary");
    sys.load_ex = (LoadLibraryExW_t)find_sys("LoadLibraryExW");
    sys.free_library = (FreeLibrary_t)find_sys("FreeLibrary");
    sys.flush_icache = (FlushInstructionCache_t)find_sys("FlushInstructionCache");
    sys.ready = 1;
}

static void *mem_alloc(void *at, size_t size, DWORD how) {
    if (sys.alloc_app) return sys.alloc_app(at, size, how, PAGE_READWRITE);
    return sys.alloc ? sys.alloc(at, size, how, PAGE_READWRITE) : NULL;
}

static int mem_protect(void *at, size_t size, DWORD prot) {
    ULONG old_app;
    DWORD old;
    // (the app's call first; a desktop process (xbox/app/test/pc_run) is refused it (5): the plain call then)
    if (sys.protect_app && sys.protect_app(at, size, prot, &old_app)) return 1;
    return sys.protect && sys.protect(at, size, prot, &old);
}

/* ---- the module ---- */

#define PEL_MAX_DLLS 64
#define PEL_CHUNK 0x10000u
#define PEL_MAX_ZERO 4

/* Code read from the module's file as it is used (pel_options.demand_code): one section's address range, in chunks of
 * 64 KB by address. */
typedef struct {
    HANDLE file;
    uint8_t *lo, *hi;     /* the section, whole pages; NULL when the module was loaded whole */
    uint64_t file_at;     /* its bytes in the file: of lo, and how many (zeros after them) */
    size_t file_size;
    uint8_t *have;        /* a byte a chunk: kNone, ... */
    size_t read;          /* bytes read so far, a chunk read again counted again */
    size_t held;          /* bytes in memory now */
    size_t hand;          /* pel_demand_trim's place, a chunk's index */
    DWORD protect;        /* what a chunk is once read: writable during the load, for the relocations */
    PVOID handler;
    struct { uint8_t *lo, *hi; } zero[PEL_MAX_ZERO];   /* (pel_zero_on_demand's, whole chunks) */
    volatile LONG nzero;
} demand;

/* A chunk: not in memory; in it; in it with no access, so that its next use is seen (pel_demand_trim); in it for good */
enum { kNone, kHere, kAsked, kKept };

struct pel_module {
    uint8_t *base;
    size_t size;
    IMAGE_NT_HEADERS64 *nt;
    PRUNTIME_FUNCTION table;
    int attached;
    HMODULE dlls[PEL_MAX_DLLS];
    int ndlls;
    pel_tls_slot *tls;
    demand code;
};

typedef struct {
    int (*read)(void *src, uint64_t offset, void *dst, size_t size);
    void *src;
    uint64_t size;
    HANDLE file;   /* (NULL: from memory) */
} reader;

static void fail(char *err, size_t errlen, const char *f, ...) {
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, f);
    vsnprintf(err, errlen, f, ap);
    va_end(ap);
}

/* ---- code read as it is used ---- */

static pel_module *volatile g_demand;   /* the one module whose code is */
static SRWLOCK g_demand_lock = SRWLOCK_INIT;
static uint8_t g_demand_chunk[PEL_CHUNK];   /* (under the lock: a chunk is whole before anyone can see it) */

static uint8_t *chunk_start(uint8_t *p) { return (uint8_t *)((uintptr_t)p & ~(uintptr_t)(PEL_CHUNK - 1)); }
static size_t chunk_index(const demand *d, uint8_t *p) { return (size_t)(chunk_start(p) - chunk_start(d->lo)) / PEL_CHUNK; }

/* The chunk holding p: its first address in the section, and its size there */
static uint8_t *chunk_span(const demand *d, uint8_t *p, size_t *size) {
    uint8_t *lo = chunk_start(p), *hi = lo + PEL_CHUNK;
    if (lo < d->lo) lo = d->lo;
    if (hi > d->hi) hi = d->hi;
    *size = (size_t)(hi - lo);
    return lo;
}

/* Reads and pages refused so far, and the last one's error: a drive that stops answering ends the game with no word of its own, as
 * what would say it is code on that drive too */
static volatile LONG g_demand_refused, g_demand_error;
static void demand_refused(void) {
    const LONG error = (LONG)GetLastError();
    InterlockedExchange(&g_demand_error, error);
    InterlockedIncrement(&g_demand_refused);
}
unsigned pel_demand_refused(unsigned *error) {
    if (error) *error = (unsigned)g_demand_error;
    return (unsigned)g_demand_refused;
}

/* The chunk holding p, read if it was not, and with its access back if it had none (under the lock). */
static int demand_chunk(demand *d, uint8_t *p) {
    const size_t i = chunk_index(d, p);
    size_t size;
    uint8_t *lo = chunk_span(d, p, &size);
    if (d->have[i] == kAsked) {
        if (!mem_protect(lo, size, d->protect)) return 0;
        d->have[i] = kHere;
    }
    if (d->have[i]) return 1;
    const size_t at = (size_t)(lo - d->lo);
    size_t want = at < d->file_size ? d->file_size - at : 0;
    if (want > size) want = size;
    memset(g_demand_chunk, 0, size);
    /* (a console short of resources refuses a read too, error 1450: the same wait as for the memory below) */
    int tries = 0;
    for (size_t done = 0; done < want;) {
        OVERLAPPED o = {0};   /* (only the offset: the handle is a synchronous one) */
        const uint64_t from = d->file_at + at + done;
        o.Offset = (DWORD)from;
        o.OffsetHigh = (DWORD)(from >> 32);
        DWORD got = 0;
        if (!ReadFile(d->file, g_demand_chunk + done, (DWORD)(want - done), &got, &o) || !got) {
            demand_refused();
            if (++tries > 500) return 0;
            Sleep(10);
            continue;
        }
        done += got;
    }
    /* (at the app's memory limit the renderer gives some back within a few frames: wait for it, five seconds at most) */
    for (tries = 0; !mem_alloc(lo, size, MEM_COMMIT); ++tries) {
        demand_refused();
        if (tries == 500) return 0;
        Sleep(10);
    }
    memcpy(lo, g_demand_chunk, size);
    if (d->protect != PAGE_READWRITE && !mem_protect(lo, size, d->protect)) return 0;
    if (sys.flush_icache) sys.flush_icache(GetCurrentProcess(), lo, size);
    d->read += size;
    d->held += size;
    /* (read during the load: the loader writes the relocations into it, which the file does not have) */
    d->have[i] = d->protect == PAGE_READWRITE ? kKept : kHere;
    return 1;
}

size_t pel_demand_trim(pel_module *m, size_t chunks) {
    if (!m || m != g_demand || !m->attached) return 0;
    demand *d = &m->code;
    const size_t all = chunk_index(d, d->hi - 1) + 1;
    size_t freed = 0;
    for (size_t seen = 0; seen < all && chunks; ++seen) {
        AcquireSRWLockExclusive(&g_demand_lock);   /* (one chunk at a time: a thread whose code is not here waits for the lock) */
        const size_t i = d->hand++ % all;
        size_t size;
        uint8_t *lo = chunk_span(d, chunk_start(d->lo) + i * PEL_CHUNK, &size);
        if (d->have[i] == kHere) {
            --chunks;
            if (mem_protect(lo, size, PAGE_NOACCESS)) d->have[i] = kAsked;
        } else if (d->have[i] == kAsked) {   /* (not used since the hand was here) */
            --chunks;
            if (sys.free_(lo, size, MEM_DECOMMIT)) {
                d->have[i] = kNone;
                d->held -= size;
                freed += size;
            }
        }
        ReleaseSRWLockExclusive(&g_demand_lock);
    }
    return freed;
}

static int all_zero(const uint8_t *p, size_t n) { return !*p && !memcmp(p, p + 1, n - 1); }

size_t pel_zero_on_demand(pel_module *m, void *at, size_t size) {
    uint8_t *p = (uint8_t *)at;
    if (!m || m != g_demand || !m->attached || p < m->base || size > m->size || (size_t)(p - m->base) > m->size - size) return 0;
    demand *d = &m->code;
    uint8_t *lo = chunk_start(p + PEL_CHUNK - 1), *hi = chunk_start(p + size);
    if (lo >= hi || (lo < d->hi && d->lo < hi) || d->nzero == PEL_MAX_ZERO) return 0;
    d->zero[d->nzero].lo = lo;
    d->zero[d->nzero].hi = hi;
    InterlockedIncrement(&d->nzero);   /* (before the memory goes: a use from here on finds it) */
    size_t freed = 0;
    for (; lo < hi; lo += PEL_CHUNK)
        if (all_zero(lo, PEL_CHUNK) && sys.free_(lo, PEL_CHUNK, MEM_DECOMMIT)) freed += PEL_CHUNK;
    return freed;
}

/* Whether p is in memory pel_zero_on_demand gave back, and has it again */
static int zero_chunk(const demand *d, uint8_t *p) {
    for (LONG i = d->nzero; i-- > 0;) {
        if (p < d->zero[i].lo || p >= d->zero[i].hi) continue;
        /* (two threads at once: memory that is there already keeps what is in it. At the app's limit: as demand_chunk) */
        for (int tries = 0; !mem_alloc(chunk_start(p), PEL_CHUNK, MEM_COMMIT); ++tries) {
            if (tries == 500) return 0;
            Sleep(10);
        }
        return 1;
    }
    return 0;
}

/* The chunk holding p, read now and never given back (under the lock) */
static void demand_keep(demand *d, uint8_t *p) {
    if (demand_chunk(d, p)) d->have[chunk_index(d, p)] = kKept;
}

/* The module's own handlers it asked Windows to call first, called from demand_fault instead: ahead of it, one whose code
 * is not read yet would fault, be called for that fault, and so on until the stack ends. Newest at the highest index. */
#define PEL_MAX_HANDLERS 32
static PVECTORED_EXCEPTION_HANDLER volatile g_handlers[PEL_MAX_HANDLERS];
static volatile LONG g_nhandlers;

static LONG module_handlers(EXCEPTION_POINTERS *info) {
    for (LONG i = g_nhandlers; i-- > 0;) {
        const PVECTORED_EXCEPTION_HANDLER h = g_handlers[i];
        if (h && h(info) == EXCEPTION_CONTINUE_EXECUTION) return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static PVOID WINAPI module_add_handler(ULONG first, PVECTORED_EXCEPTION_HANDLER h) {
    pel_module *m = g_demand;
    uint8_t *p = (uint8_t *)(uintptr_t)h;
    if (!m || p < m->code.lo || p >= m->code.hi) return sys.add_veh(first, h);
    PVOID out = NULL;
    AcquireSRWLockExclusive(&g_demand_lock);
    /* (its code read now: it may run on the last page of a stack, with no room for a fault of its own) */
    demand_keep(&m->code, p);
    if (p >= m->code.lo + PEL_CHUNK) demand_keep(&m->code, p - PEL_CHUNK);
    if (p + PEL_CHUNK < m->code.hi) demand_keep(&m->code, p + PEL_CHUNK);
    if (first && g_nhandlers < PEL_MAX_HANDLERS) {
        g_handlers[g_nhandlers] = h;
        out = (PVOID)&g_handlers[g_nhandlers];
        InterlockedIncrement(&g_nhandlers);
    }
    ReleaseSRWLockExclusive(&g_demand_lock);
    return first ? out : sys.add_veh(0, h);
}

static ULONG WINAPI module_remove_handler(PVOID which) {
    const uintptr_t at = (uintptr_t)which - (uintptr_t)g_handlers;
    if (at >= sizeof g_handlers) return sys.remove_veh(which);
    AcquireSRWLockExclusive(&g_demand_lock);
    g_handlers[at / sizeof *g_handlers] = NULL;
    while (g_nhandlers && !g_handlers[g_nhandlers - 1]) InterlockedDecrement(&g_nhandlers);
    ReleaseSRWLockExclusive(&g_demand_lock);
    return 1;
}

static LONG CALLBACK demand_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *e = info->ExceptionRecord;
    if (e->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->NumberParameters < 2) return module_handlers(info);
    pel_module *m = g_demand;
    uint8_t *p = (uint8_t *)e->ExceptionInformation[1];
    if (!m) return module_handlers(info);
    const DWORD error = GetLastError();   /* (the code that faulted may be about to ask for it) */
    if (p < m->code.lo || p >= m->code.hi) {
        const int zeros = e->ExceptionInformation[0] != 8 && zero_chunk(&m->code, p);   /* (8: it would be run) */
        SetLastError(error);
        return zeros ? EXCEPTION_CONTINUE_EXECUTION : module_handlers(info);
    }
    int ok;
    AcquireSRWLockExclusive(&g_demand_lock);
    uint8_t *const have = &m->code.have[chunk_index(&m->code, p)];
    if (*have == kNone || *have == kAsked) {
        ok = demand_chunk(&m->code, p);
    } else if (e->ExceptionInformation[0] == 1) {
        /* (a write to code: the C runtime's own relocations, in DllMain; after it, a fault like any other) */
        ok = !m->attached && mem_protect((uint8_t *)((uintptr_t)p & ~(uintptr_t)4095), 4096, PAGE_EXECUTE_READWRITE);
        if (ok) *have = kKept;   /* (the file does not have what is written) */
    } else {
        ok = 1;   /* (another thread read it meanwhile) */
    }
    ReleaseSRWLockExclusive(&g_demand_lock);
    SetLastError(error);
    return ok ? EXCEPTION_CONTINUE_EXECUTION : module_handlers(info);
}

/* The chunks read so far, given the protection every later one gets. */
static int demand_protect(demand *d, DWORD prot) {
    int ok = 1;
    AcquireSRWLockExclusive(&g_demand_lock);
    d->protect = prot;
    for (uint8_t *p = chunk_start(d->lo); p < d->hi && ok; p += PEL_CHUNK) {
        if (!d->have[chunk_index(d, p)]) continue;
        uint8_t *lo = p < d->lo ? d->lo : p, *hi = p + PEL_CHUNK > d->hi ? d->hi : p + PEL_CHUNK;
        ok = mem_protect(lo, (size_t)(hi - lo), prot);
    }
    ReleaseSRWLockExclusive(&g_demand_lock);
    return ok;
}

/* The section demand_code is for, set up in m->code: 0 when there is none, or the module must be loaded whole. */
static int demand_begin(pel_module *m, const reader *r, const pel_options *opt, const IMAGE_SECTION_HEADER *s, WORD count) {
    if (!opt || !opt->demand_code || !r->file || !sys.add_veh || !sys.remove_veh) return 0;
    for (WORD i = 0; i < count; ++i, ++s) {
        const DWORD c = s->Characteristics;
        if (!(c & IMAGE_SCN_MEM_EXECUTE) || (c & IMAGE_SCN_MEM_WRITE) || s->Misc.VirtualSize < opt->demand_code) continue;
        const uint64_t n = ((uint64_t)s->Misc.VirtualSize + 4095) & ~4095ull;
        size_t raw = s->SizeOfRawData < s->Misc.VirtualSize ? s->SizeOfRawData : s->Misc.VirtualSize;
        if ((s->VirtualAddress & 4095) || s->VirtualAddress + n > m->size || (uint64_t)s->PointerToRawData + raw > r->size) return 0;
        demand *d = &m->code;
        d->have = (uint8_t *)calloc((size_t)(n / PEL_CHUNK) + 2, 1);
        if (!d->have) return 0;
        if (!DuplicateHandle(GetCurrentProcess(), r->file, GetCurrentProcess(), &d->file, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
            free(d->have);
            memset(d, 0, sizeof *d);
            return 0;
        }
        d->lo = (uint8_t *)(uintptr_t)s->VirtualAddress;   /* (from the image's start until it has a base) */
        d->hi = d->lo + n;
        d->file_at = s->PointerToRawData;
        d->file_size = raw;
        d->protect = PAGE_READWRITE;
        return 1;
    }
    return 0;
}

static void demand_end(pel_module *m) {
    if (g_demand == m) {
        g_demand = NULL;
        g_nhandlers = 0;
        memset((void *)g_handlers, 0, sizeof g_handlers);
    }
    if (m->code.handler) sys.remove_veh(m->code.handler);
    if (m->code.file) CloseHandle(m->code.file);
    free(m->code.have);
    memset(&m->code, 0, sizeof m->code);
}

/* ---- the load ---- */

static int in_image(const pel_module *m, uint64_t rva, uint64_t size) {
    return rva <= m->size && size <= m->size - rva;
}

static IMAGE_DATA_DIRECTORY *dir(pel_module *m, int which) {
    if ((DWORD)which >= m->nt->OptionalHeader.NumberOfRvaAndSizes) return NULL;
    IMAGE_DATA_DIRECTORY *d = &m->nt->OptionalHeader.DataDirectory[which];
    return d->VirtualAddress && d->Size && in_image(m, d->VirtualAddress, d->Size) ? d : NULL;
}

static HMODULE open_dll(pel_module *m, const char *name) {
    wchar_t w[MAX_PATH];
    size_t n = strlen(name);
    if (n >= MAX_PATH) return NULL;
    for (size_t i = 0; i <= n; ++i) w[i] = (wchar_t)(unsigned char)name[i];
    HMODULE h = GetModuleHandleW(w);
    if (h) return h;
    if (sys.load_packaged) h = sys.load_packaged(w, 0);
    if (!h && sys.load_ex) h = sys.load_ex(w, NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (h && m->ndlls < PEL_MAX_DLLS) m->dlls[m->ndlls++] = h;
    return h;
}

static void *export_of(pel_module *m, const char *name, unsigned ordinal);

static void *default_import(pel_module *m, const char *dll, const char *name, unsigned ordinal) {
    HMODULE h = open_dll(m, dll);
    if (!h) return NULL;
    return (void *)GetProcAddress(h, name ? name : (LPCSTR)(uintptr_t)ordinal);
}

/* The PE header and the section table lie in the headers the image gets (SizeOfHeaders bytes of the file): they are read there from
   then on, and past them the image may hold nothing, or no memory at all */
static int headers_hold(uint64_t headers, uint64_t pe_at, uint64_t pe_size, uint64_t optional_size, uint64_t optional_at, uint64_t sections,
                        uint64_t section_size) {
    return pe_at <= headers && pe_at + pe_size <= headers && pe_at + optional_at + optional_size + sections * section_size <= headers;
}

static int map_image(pel_module *m, const reader *r, const pel_options *opt, char *err, size_t errlen) {
    IMAGE_DOS_HEADER dos;
    if (r->size < sizeof dos || !r->read(r->src, 0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        return fail(err, errlen, "not a PE file (no MZ header)"), 0;
    IMAGE_NT_HEADERS64 nt;
    if ((uint64_t)dos.e_lfanew + sizeof nt > r->size || !r->read(r->src, (uint64_t)dos.e_lfanew, &nt, sizeof nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE)
        return fail(err, errlen, "not a PE file (no PE header)"), 0;
    if (nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return fail(err, errlen, "not an x64 module (machine 0x%04x)", nt.FileHeader.Machine), 0;
    if (!(nt.FileHeader.Characteristics & IMAGE_FILE_DLL)) return fail(err, errlen, "not a DLL"), 0;
    const IMAGE_OPTIONAL_HEADER64 *oh = &nt.OptionalHeader;
    if (oh->SizeOfHeaders > oh->SizeOfImage || oh->SizeOfHeaders > r->size) return fail(err, errlen, "bad header size"), 0;
    if (!headers_hold(oh->SizeOfHeaders, (uint64_t)dos.e_lfanew, sizeof nt, nt.FileHeader.SizeOfOptionalHeader,
                      offsetof(IMAGE_NT_HEADERS64, OptionalHeader), nt.FileHeader.NumberOfSections, sizeof(IMAGE_SECTION_HEADER)))
        return fail(err, errlen, "its headers do not hold the section table"), 0;

    m->size = oh->SizeOfImage;
    /* (the section table, before there is an image to read it in) */
    IMAGE_SECTION_HEADER table[96];
    const WORD sections = nt.FileHeader.NumberOfSections;
    const uint64_t table_at = (uint64_t)dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
    const int on_demand = !g_demand && sections <= sizeof table / sizeof *table &&
                          table_at + sections * sizeof *table <= r->size &&
                          r->read(r->src, table_at, table, sections * sizeof *table) && demand_begin(m, r, opt, table, sections);
    const DWORD how = on_demand ? MEM_RESERVE : MEM_RESERVE | MEM_COMMIT;
    if (!opt || !opt->avoid_preferred_base) m->base = (uint8_t *)mem_alloc((void *)(uintptr_t)oh->ImageBase, m->size, how);
    if (!m->base) m->base = (uint8_t *)mem_alloc(NULL, m->size, how);
    if (opt && opt->avoid_preferred_base && m->base == (uint8_t *)(uintptr_t)oh->ImageBase) {
        uint8_t *other = (uint8_t *)mem_alloc(NULL, m->size, how);
        sys.free_(m->base, 0, MEM_RELEASE);
        m->base = other;
    }
    if (!m->base) return fail(err, errlen, "cannot allocate %zu MB for the image (%lu)", m->size >> 20, GetLastError()), 0;
    if (on_demand) {
        const size_t lo = (size_t)(uintptr_t)m->code.lo, hi = (size_t)(uintptr_t)m->code.hi;
        m->code.lo = m->base + lo;
        m->code.hi = m->base + hi;
        if (!mem_alloc(m->base, lo, MEM_COMMIT) || (hi < m->size && !mem_alloc(m->base + hi, m->size - hi, MEM_COMMIT)))
            return fail(err, errlen, "cannot commit %zu MB for the image (%lu)", (m->size - (hi - lo)) >> 20, GetLastError()), 0;
        g_demand = m;
        m->code.handler = sys.add_veh(1, demand_fault);
        if (!m->code.handler) return fail(err, errlen, "cannot watch for the code's first use (%lu)", GetLastError()), 0;
    }

    if (!r->read(r->src, 0, m->base, oh->SizeOfHeaders)) return fail(err, errlen, "cannot read the headers"), 0;
    m->nt = (IMAGE_NT_HEADERS64 *)(m->base + dos.e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(m->nt);
    if (!in_image(m, (uint64_t)((uint8_t *)(s + m->nt->FileHeader.NumberOfSections) - m->base), 0))
        return fail(err, errlen, "bad section table"), 0;
    for (WORD i = 0; i < m->nt->FileHeader.NumberOfSections; ++i, ++s) {
        uint64_t n = s->SizeOfRawData;
        if (s->Misc.VirtualSize && s->Misc.VirtualSize < n) n = s->Misc.VirtualSize;
        if (!n || (m->code.lo && m->base + s->VirtualAddress == m->code.lo)) continue;
        if (!in_image(m, s->VirtualAddress, n) || (uint64_t)s->PointerToRawData + n > r->size)
            return fail(err, errlen, "section %.8s lies outside the file or image", (const char *)s->Name), 0;
        if (!r->read(r->src, s->PointerToRawData, m->base + s->VirtualAddress, (size_t)n))
            return fail(err, errlen, "cannot read section %.8s", (const char *)s->Name), 0;
    }
    return 1;
}

static int relocate(pel_module *m, char *err, size_t errlen) {
    int64_t delta = (int64_t)((uint64_t)(uintptr_t)m->base - m->nt->OptionalHeader.ImageBase);
    if (!delta) return 1;
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_BASERELOC);
    if (!d || (m->nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED))
        return fail(err, errlen, "the module has no relocations and its image base is taken"), 0;
    uint8_t *p = m->base + d->VirtualAddress, *end = p + d->Size;
    while (p + sizeof(IMAGE_BASE_RELOCATION) <= end) {
        IMAGE_BASE_RELOCATION *b = (IMAGE_BASE_RELOCATION *)p;
        if (b->SizeOfBlock < sizeof *b || p + b->SizeOfBlock > end) return fail(err, errlen, "bad relocation block"), 0;
        WORD *e = (WORD *)(b + 1);
        size_t n = (b->SizeOfBlock - sizeof *b) / sizeof(WORD);
        for (size_t i = 0; i < n; ++i) {
            unsigned type = e[i] >> 12, off = e[i] & 0xfff;
            if (type == IMAGE_REL_BASED_ABSOLUTE) continue;
            uint64_t rva = (uint64_t)b->VirtualAddress + off;
            if (type == IMAGE_REL_BASED_DIR64 && in_image(m, rva, 8)) {
                uint64_t v;
                memcpy(&v, m->base + rva, 8);
                v += (uint64_t)delta;
                memcpy(m->base + rva, &v, 8);
            } else if (type == IMAGE_REL_BASED_HIGHLOW && in_image(m, rva, 4)) {
                uint32_t v;
                memcpy(&v, m->base + rva, 4);
                v += (uint32_t)delta;
                memcpy(m->base + rva, &v, 4);
            } else {
                return fail(err, errlen, "relocation type %u at 0x%llx not handled", type, (unsigned long long)rva), 0;
            }
        }
        p += b->SizeOfBlock;
    }
    return 1;
}

static const char *str_at(pel_module *m, DWORD rva) {
    if (!in_image(m, rva, 1)) return NULL;
    const char *s = (const char *)m->base + rva;
    return memchr(s, 0, m->size - rva) ? s : NULL;
}

static int bind_imports(pel_module *m, const pel_options *opt, char *err, size_t errlen) {
    if (dir(m, IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT)) return fail(err, errlen, "delay-load imports are not handled"), 0;
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_IMPORT);
    if (!d) return 1;
    for (IMAGE_IMPORT_DESCRIPTOR *id = (IMAGE_IMPORT_DESCRIPTOR *)(m->base + d->VirtualAddress);
         in_image(m, (uint64_t)((uint8_t *)(id + 1) - m->base), 0) && id->Name; ++id) {
        const char *dll = str_at(m, id->Name);
        if (!dll) return fail(err, errlen, "bad import name"), 0;
        DWORD lookup_rva = id->OriginalFirstThunk ? id->OriginalFirstThunk : id->FirstThunk;
        for (size_t i = 0;; ++i) {
            uint64_t lrva = lookup_rva + i * 8, irva = id->FirstThunk + i * 8;
            if (!in_image(m, lrva, 8) || !in_image(m, irva, 8)) return fail(err, errlen, "bad import table of %s", dll), 0;
            uint64_t t;
            memcpy(&t, m->base + lrva, 8);
            if (!t) break;
            const char *name = NULL;
            unsigned ordinal = 0;
            if (IMAGE_SNAP_BY_ORDINAL64(t)) {
                ordinal = (unsigned)IMAGE_ORDINAL64(t);
            } else {
                name = str_at(m, (DWORD)t + 2);   /* (IMAGE_IMPORT_BY_NAME: a 2-byte hint, then the name) */
                if (!name) return fail(err, errlen, "bad import entry of %s", dll), 0;
            }
            void *fn = NULL;
            if (m->code.lo && name && !strcmp(name, "AddVectoredExceptionHandler")) fn = (void *)module_add_handler;
            if (m->code.lo && name && !strcmp(name, "RemoveVectoredExceptionHandler")) fn = (void *)module_remove_handler;
            if (!fn) fn = opt && opt->resolve ? opt->resolve(opt->user, dll, name, ordinal) : NULL;
            if (!fn) fn = default_import(m, dll, name, ordinal);
            if (!fn) {
                if (name) return fail(err, errlen, "unresolved import %s!%s", dll, name), 0;
                return fail(err, errlen, "unresolved import %s!#%u", dll, ordinal), 0;
            }
            uint64_t v = (uint64_t)(uintptr_t)fn;
            memcpy(m->base + irva, &v, 8);
        }
    }
    return 1;
}

static int setup_tls(pel_module *m, const pel_options *opt, char *err, size_t errlen) {
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_TLS);
    if (!d) return 1;
    IMAGE_TLS_DIRECTORY64 *t = (IMAGE_TLS_DIRECTORY64 *)(m->base + d->VirtualAddress);
    const uint64_t base = (uint64_t)(uintptr_t)m->base, raw = t->EndAddressOfRawData - t->StartAddressOfRawData,
                   data = raw + t->SizeOfZeroFill, index = t->AddressOfIndex - base;
    if (!data) {
        if (t->AddressOfIndex && in_image(m, index, 4)) memset(m->base + index, 0, 4);
        return 1;
    }
    /* (a module whose thread-local template is all zeros and has no zero-fill — a MinGW C runtime's empty template
       when the real thread-locals are emulated (-femulated-tls), as the D3D12 back end is built — needs no slot:
       its thread-local access goes through the emulated runtime, so give it index 0 and leave the slot alone) */
    if (t->EndAddressOfRawData >= t->StartAddressOfRawData && t->SizeOfZeroFill == 0 &&
        in_image(m, t->StartAddressOfRawData - base, raw)) {
        const uint8_t *tpl = m->base + (t->StartAddressOfRawData - base);
        int zero = 1;
        for (uint64_t i = 0; i < raw && zero; i++) zero = tpl[i] == 0;
        if (zero) {
            if (t->AddressOfIndex && in_image(m, index, 4)) memset(m->base + index, 0, 4);
            return 1;
        }
    }
    pel_tls_slot *slot = opt ? opt->tls : NULL;
    if (!slot)
        return fail(err, errlen, "the module has %llu bytes of thread-local data: build it with -femulated-tls, or give the loader a TLS slot",
                    (unsigned long long)data), 0;
    if (slot->taken) return fail(err, errlen, "the TLS slot is taken by another module"), 0;
    if (data > slot->capacity)
        return fail(err, errlen, "the module has %llu bytes of thread-local data; the TLS slot holds %zu", (unsigned long long)data,
                    slot->capacity), 0;
    if (!t->AddressOfIndex || !in_image(m, index, 4) || t->EndAddressOfRawData < t->StartAddressOfRawData ||
        (raw && !in_image(m, t->StartAddressOfRawData - base, raw)))
        return fail(err, errlen, "bad TLS directory"), 0;
    /* (the linker puts a TLS template with nothing else in its section among the read-only data) */
    if (!mem_protect(slot->template_data, (size_t)data, PAGE_READWRITE))
        return fail(err, errlen, "cannot write the TLS slot's template (%lu)", GetLastError()), 0;
    memcpy(slot->template_data, m->base + (t->StartAddressOfRawData - base), (size_t)raw);
    memset((uint8_t *)slot->template_data + raw, 0, (size_t)t->SizeOfZeroFill);
    const DWORD i = (DWORD)slot->index;
    memcpy(m->base + index, &i, 4);
    /* (this thread's block, made when the slot DLL loaded: the TEB's ThreadLocalStoragePointer) */
    void **blocks = *(void ***)((uint8_t *)NtCurrentTeb() + 0x58);
    if (blocks && blocks[i]) memcpy(blocks[i], slot->template_data, (size_t)data);
    slot->taken = 1;
    m->tls = slot;
    return 1;
}

static void tls_callbacks(pel_module *m, DWORD reason) {
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_TLS);
    if (!d) return;
    IMAGE_TLS_DIRECTORY64 *t = (IMAGE_TLS_DIRECTORY64 *)(m->base + d->VirtualAddress);
    if (!t->AddressOfCallBacks) return;
    for (uint64_t at = t->AddressOfCallBacks - (uint64_t)(uintptr_t)m->base; in_image(m, at, 8); at += 8) {
        uint64_t cb;
        memcpy(&cb, m->base + at, 8);
        if (!cb) break;
        ((PIMAGE_TLS_CALLBACK)(uintptr_t)cb)(m->base, reason, NULL);
    }
}

static int protect_sections(pel_module *m, char *err, size_t errlen) {
    DWORD page = 4096, align = m->nt->OptionalHeader.SectionAlignment;
    if (align < page) align = page;
    if (!mem_protect(m->base, m->nt->OptionalHeader.SizeOfHeaders, PAGE_READONLY))
        return fail(err, errlen, "cannot protect the headers (%lu)", GetLastError()), 0;
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(m->nt);
    for (WORD i = 0; i < m->nt->FileHeader.NumberOfSections; ++i, ++s) {
        uint64_t n = s->Misc.VirtualSize > s->SizeOfRawData ? s->Misc.VirtualSize : s->SizeOfRawData;
        n = (n + align - 1) & ~(uint64_t)(align - 1);
        if (!n) continue;
        if (n > m->size - s->VirtualAddress) n = m->size - s->VirtualAddress;
        if ((s->Characteristics & IMAGE_SCN_MEM_DISCARDABLE) && !(s->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            /* (read while loading only: the relocations, debugging information; the memory given back) */
            sys.free_(m->base + s->VirtualAddress, (size_t)n, MEM_DECOMMIT);
            continue;
        }
        DWORD c = s->Characteristics, prot;
        int x = (c & IMAGE_SCN_MEM_EXECUTE) != 0, w = (c & IMAGE_SCN_MEM_WRITE) != 0;
        prot = x ? (w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) : (w ? PAGE_READWRITE : PAGE_READONLY);
        /* (the C runtime looks at a section's first page before it writes to one: read by then) */
        const int on_demand = m->code.lo && m->base + s->VirtualAddress == m->code.lo;
        if (on_demand) (void)*(volatile uint8_t *)m->code.lo;
        if (on_demand ? !demand_protect(&m->code, prot) : !mem_protect(m->base + s->VirtualAddress, (size_t)n, prot))
            return fail(err, errlen, "cannot make section %.8s %s (%lu)%s", (const char *)s->Name, x ? "executable" : "read-only",
                        GetLastError(), x ? ": the app needs the codeGeneration capability" : ""), 0;
    }
    if (sys.flush_icache) sys.flush_icache(GetCurrentProcess(), m->base, m->size);
    return 1;
}

static int register_unwind(pel_module *m, char *err, size_t errlen) {
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    if (!d) return 1;
    if (!sys.add_table) return fail(err, errlen, "RtlAddFunctionTable is missing: exceptions could not unwind through the module"), 0;
    PRUNTIME_FUNCTION f = (PRUNTIME_FUNCTION)(m->base + d->VirtualAddress);
    if (!sys.add_table(f, d->Size / sizeof(RUNTIME_FUNCTION), (DWORD64)(uintptr_t)m->base))
        return fail(err, errlen, "RtlAddFunctionTable refused the module's table"), 0;
    m->table = f;
    return 1;
}

static pel_module *load(const reader *r, const pel_options *opt, char *err, size_t errlen) {
    sys_init();
    if (err && errlen) err[0] = 0;
    pel_module *m = (pel_module *)calloc(1, sizeof *m);
    if (!m) return fail(err, errlen, "out of memory"), NULL;
    if (map_image(m, r, opt, err, errlen) && relocate(m, err, errlen) && bind_imports(m, opt, err, errlen) &&
        setup_tls(m, opt, err, errlen) && protect_sections(m, err, errlen) && register_unwind(m, err, errlen)) {
        tls_callbacks(m, DLL_PROCESS_ATTACH);
        DWORD entry = m->nt->OptionalHeader.AddressOfEntryPoint;
        if (!entry || ((DllMain_t)(void *)(m->base + entry))((HINSTANCE)m->base, DLL_PROCESS_ATTACH, NULL)) {
            m->attached = 1;
            if (m->code.lo) demand_protect(&m->code, m->code.protect);
            return m;
        }
        fail(err, errlen, "the module's DllMain failed");
        tls_callbacks(m, DLL_PROCESS_DETACH);
    }
    pel_unload(m);
    return NULL;
}

static int read_memory(void *src, uint64_t offset, void *dst, size_t size) {
    memcpy(dst, (const uint8_t *)src + offset, size);
    return 1;
}

static int read_file(void *src, uint64_t offset, void *dst, size_t size) {
    HANDLE h = (HANDLE)src;
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(h, at, NULL, FILE_BEGIN)) return 0;
    while (size) {
        DWORD want = size > (1u << 30) ? (1u << 30) : (DWORD)size, got = 0;
        if (!ReadFile(h, dst, want, &got, NULL) || !got) return 0;
        dst = (uint8_t *)dst + got;
        size -= got;
    }
    return 1;
}

pel_module *pel_load_memory(const void *image, size_t size, const pel_options *opt, char *err, size_t errlen) {
    reader r = {read_memory, (void *)image, size, NULL};
    return load(&r, opt, err, errlen);
}

pel_module *pel_load_file(const wchar_t *path, const pel_options *opt, char *err, size_t errlen) {
    HANDLE h = CreateFile2(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
    if (h == INVALID_HANDLE_VALUE) return fail(err, errlen, "cannot open the module (%lu)", GetLastError()), NULL;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size)) {
        CloseHandle(h);
        return fail(err, errlen, "cannot size the module (%lu)", GetLastError()), NULL;
    }
    reader r = {read_file, h, (uint64_t)size.QuadPart, h};
    pel_module *m = load(&r, opt, err, errlen);
    CloseHandle(h);
    return m;
}

static void *export_of(pel_module *m, const char *name, unsigned ordinal) {
    IMAGE_DATA_DIRECTORY *d = dir(m, IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (!d) return NULL;
    IMAGE_EXPORT_DIRECTORY *e = (IMAGE_EXPORT_DIRECTORY *)(m->base + d->VirtualAddress);
    if (!in_image(m, e->AddressOfFunctions, (uint64_t)e->NumberOfFunctions * 4) ||
        !in_image(m, e->AddressOfNames, (uint64_t)e->NumberOfNames * 4) ||
        !in_image(m, e->AddressOfNameOrdinals, (uint64_t)e->NumberOfNames * 2))
        return NULL;
    const DWORD *funcs = (const DWORD *)(m->base + e->AddressOfFunctions);
    const DWORD *names = (const DWORD *)(m->base + e->AddressOfNames);
    const WORD *ords = (const WORD *)(m->base + e->AddressOfNameOrdinals);
    DWORD index = (DWORD)-1;
    if (name) {
        DWORD lo = 0, hi = e->NumberOfNames;   /* (the names are sorted) */
        while (lo < hi) {
            DWORD mid = lo + (hi - lo) / 2;
            const char *s = str_at(m, names[mid]);
            int c = s ? strcmp(name, s) : -1;
            if (!c) { index = ords[mid]; break; }
            if (c < 0) hi = mid; else lo = mid + 1;
        }
    } else {
        index = ordinal - e->Base;
    }
    if (index >= e->NumberOfFunctions || !funcs[index]) return NULL;
    DWORD rva = funcs[index];
    if (rva >= d->VirtualAddress && rva < d->VirtualAddress + d->Size) {   /* (a forwarder, "DLL.Function") */
        const char *fwd = str_at(m, rva), *dot = fwd ? strchr(fwd, '.') : NULL;
        if (!dot || dot - fwd > MAX_PATH - 5) return NULL;
        char dll[MAX_PATH];
        memcpy(dll, fwd, (size_t)(dot - fwd));
        memcpy(dll + (dot - fwd), ".dll", 5);
        return default_import(m, dll, dot[1] == '#' ? NULL : dot + 1, dot[1] == '#' ? (unsigned)atoi(dot + 2) : 0);
    }
    return m->base + rva;
}

void *pel_symbol(pel_module *m, const char *name) { return m && name ? export_of(m, name, 0) : NULL; }
void *pel_base(pel_module *m) { return m ? m->base : NULL; }
size_t pel_size(pel_module *m) { return m ? m->size : 0; }
size_t pel_demand_size(pel_module *m) { return m ? (size_t)(m->code.hi - m->code.lo) : 0; }
size_t pel_demand_read(pel_module *m) { return m ? m->code.read : 0; }
size_t pel_demand_held(pel_module *m) { return m ? m->code.held : 0; }

void pel_unload(pel_module *m) {
    if (!m) return;
    if (m->attached) {
        DWORD entry = m->nt->OptionalHeader.AddressOfEntryPoint;
        if (entry) ((DllMain_t)(void *)(m->base + entry))((HINSTANCE)m->base, DLL_PROCESS_DETACH, NULL);
        tls_callbacks(m, DLL_PROCESS_DETACH);
    }
    if (m->table && sys.delete_table) sys.delete_table(m->table);
    if (m->tls) m->tls->taken = 0;
    for (int i = 0; i < m->ndlls; ++i)
        if (sys.free_library) sys.free_library(m->dlls[i]);
    demand_end(m);
    if (m->base && sys.free_) sys.free_(m->base, 0, MEM_RELEASE);
    free(m);
}
