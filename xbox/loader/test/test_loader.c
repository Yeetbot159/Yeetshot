/* The loader's test on a PC: load test_mod.dll away from its image base, twice, from a file and from memory, and call
 * every export; and refuse test_tls.dll. Prints one line per check and exits non-zero on a failure. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../pe_loader.h"

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        int ok_ = (cond);                                   \
        printf("%s: ", ok_ ? "ok  " : "FAIL");              \
        printf(__VA_ARGS__);                                \
        printf("\n");                                       \
        if (!ok_) ++failures;                               \
    } while (0)

static int host_add_impl(int a, int b) { return a + b + 1000; }

static void *resolve(void *user, const char *dll, const char *name, unsigned ordinal) {
    (void)user, (void)ordinal;
    if (_stricmp(dll, "host.dll") == 0 && name && strcmp(name, "host_add") == 0) return (void *)host_add_impl;
    return NULL;
}

typedef int (*int2_t)(int, int);
typedef int (*int1_t)(int);
typedef int (*int0_t)(void);
typedef void (*set_t)(int);
typedef const char *(*name_t)(int);

static int0_t tls_bump;

static DWORD WINAPI other_thread(LPVOID out) {
    *(int *)out = tls_bump();
    return 0;
}

static void exercise(pel_module *m, const char *label) {
    int2_t add = (int2_t)pel_symbol(m, "mod_add");
    name_t name = (name_t)pel_symbol(m, "mod_name");
    int0_t ctor = (int0_t)pel_symbol(m, "mod_ctor_value");
    int1_t thrown = (int1_t)pel_symbol(m, "mod_throw_catch");
    int2_t host_call = (int2_t)pel_symbol(m, "mod_host_call");
    tls_bump = (int0_t)pel_symbol(m, "mod_tls_bump");
    CHECK(add && name && ctor && thrown && host_call && tls_bump, "%s: every export found", label);
    if (!(add && name && ctor && thrown && host_call && tls_bump)) return;
    CHECK(pel_symbol(m, "mod_missing") == NULL, "%s: a missing export is NULL", label);
    CHECK(add(2, 3) == 5, "%s: mod_add(2, 3) = %d", label, add(2, 3));
    CHECK(strcmp(name(2), "two") == 0, "%s: relocated table, mod_name(2) = %s", label, name(2));
    CHECK(ctor() == 42, "%s: constructor ran, value %d", label, ctor());
    CHECK(host_call(3, 4) == 2014, "%s: import resolved to the host, mod_host_call(3, 4) = %d", label, host_call(3, 4));
    CHECK(thrown(5) == 6, "%s: C++ exception thrown and caught in the module, %d", label, thrown(5));
    int a = tls_bump(), b = tls_bump(), c = 0;
    HANDLE t = CreateThread(NULL, 0, other_thread, &c, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    CHECK(a == 1 && b == 2 && c == 1, "%s: emulated thread-locals, this thread %d %d, another thread %d", label, a, b, c);
}

static size_t committed(pel_module *m) {
    size_t sum = 0;
    MEMORY_BASIC_INFORMATION i;
    for (char *p = (char *)pel_base(m), *end = p + pel_size(m); p < end; p = (char *)i.BaseAddress + i.RegionSize) {
        if (!VirtualQuery(p, &i, sizeof i)) break;
        if (i.State == MEM_COMMIT) sum += i.RegionSize;
    }
    return sum;
}

static HANDLE go;
static DWORD WINAPI far_thread(LPVOID f) {
    WaitForSingleObject(go, INFINITE);
    return (DWORD)((int0_t)f)();
}

static volatile LONG stop_trim, bad_far, far_calls;
static DWORD WINAPI far_calls_thread(LPVOID m) {
    int0_t f = (int0_t)pel_symbol((pel_module *)m, "mod_far2"), g = (int0_t)pel_symbol((pel_module *)m, "mod_farther");
    while (!stop_trim) {
        if (f() != 79 || g() != 78) InterlockedIncrement(&bad_far);
        InterlockedIncrement(&far_calls);
    }
    return 0;
}

/* ReadFile as a console short of resources answers it: refused with error 1450 some times, then as ever. Put in the place of
 * this program's own import, which the loader's reads go through. */
extern void *__imp_ReadFile;
typedef BOOL(WINAPI *read_file_t)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
static read_file_t real_read;
static volatile LONG refusals;
static BOOL WINAPI refusing_read(HANDLE h, LPVOID to, DWORD n, LPDWORD got, LPOVERLAPPED o) {
    if (InterlockedDecrement(&refusals) < 0) return real_read(h, to, n, got, o);
    if (got) *got = 0;
    SetLastError(ERROR_NO_SYSTEM_RESOURCES);
    return FALSE;
}

static void refused_read(pel_module *m) {
    pel_demand_trim(m, 100000);
    pel_demand_trim(m, 100000);
    DWORD was;
    VirtualProtect(&__imp_ReadFile, sizeof(void *), PAGE_READWRITE, &was);
    real_read = (read_file_t)__imp_ReadFile;
    refusals = 20;
    __imp_ReadFile = (void *)refusing_read;
    const size_t read = pel_demand_read(m);
    const int got = ((int0_t)pel_symbol(m, "mod_far"))();
    __imp_ReadFile = (void *)real_read;
    VirtualProtect(&__imp_ReadFile, sizeof(void *), was, &was);
    CHECK(got == 77 && refusals < 0 && pel_demand_read(m) > read, "a read of the code refused 20 times is made again: %d", got);
}

/* The code that did not run lately given back (pel_demand_trim), and read again when it runs. */
static void trimmed(pel_module *m) {
    ((int0_t)pel_symbol(m, "mod_far"))();
    const int handled = ((int0_t)pel_symbol(m, "mod_handler"))();
    const size_t held = pel_demand_held(m), read = pel_demand_read(m), was = committed(m);
    CHECK(held && pel_demand_trim(m, 100000) == 0, "trim: the first round gives back nothing");
    CHECK(((int0_t)pel_symbol(m, "mod_far2"))() == 79 && pel_demand_read(m) == read, "trim: code asked about runs, with no read of the file");
    const size_t freed = pel_demand_trim(m, 100000);
    CHECK(freed && pel_demand_held(m) == held - freed && committed(m) == was - freed, "trim: %zu KB of %zu KB given back", freed >> 10, held >> 10);
    CHECK(((int0_t)pel_symbol(m, "mod_far2"))() == 79 && pel_demand_read(m) == read, "trim: the code that ran since stayed");
    CHECK(((int0_t)pel_symbol(m, "mod_far"))() == 77 && pel_demand_read(m) > read, "trim: the other is read again");
    pel_demand_trim(m, 100000);
    pel_demand_trim(m, 100000);
    const int again = ((int0_t)pel_symbol(m, "mod_handler"))() - handled;
    CHECK(again == 1, "trim: the module's own exception handler, after its code was given back, called %d time(s) more", again);
    pel_demand_trim(m, 100000);
    pel_demand_trim(m, 100000);
    CHECK(((int (*)(int))pel_symbol(m, "mod_throw_catch"))(5) == 6, "trim: a C++ exception goes through code given back");
    HANDLE t[4];
    stop_trim = bad_far = far_calls = 0;
    for (int i = 0; i < 4; ++i) t[i] = CreateThread(NULL, 0, far_calls_thread, m, 0, NULL);
    size_t given = 0;
    for (int i = 0; i < 300; ++i) {
        given += pel_demand_trim(m, 7);
        if (i % 8 == 0) Sleep(1);
    }
    stop_trim = 1;
    for (int i = 0; i < 4; ++i) WaitForSingleObject(t[i], INFINITE), CloseHandle(t[i]);
    CHECK(!bad_far && far_calls > 0, "trim: 4 threads ran the code %ld times while %zu KB of it went, %ld wrong", far_calls, given >> 10, bad_far);
}

static volatile LONG zeros_right;
static DWORD WINAPI zeros_thread(LPVOID m) {
    int2_t add = (int2_t)pel_symbol((pel_module *)m, "mod_zeros_add");
    WaitForSingleObject(go, INFINITE);
    for (int at = 0; at < 4 << 20; at += 4096 * 8) add(at, 0);
    InterlockedIncrement(&zeros_right);
    return 0;
}

/* A large zeroed variable's memory given back, and there again as it is used (pel_zero_on_demand). */
static void zeros_given_back(pel_module *m) {
    unsigned char *z = ((unsigned char *(*)(void))pel_symbol(m, "mod_zeros"))();
    int2_t add = (int2_t)pel_symbol(m, "mod_zeros_add");
    const size_t size = 4 << 20, was = committed(m);
    add((2 << 20) + 5, 9);   /* (one piece in use: it stays) */
    CHECK(pel_zero_on_demand(m, (char *)pel_base(m) - 4096, 4096) == 0 && pel_zero_on_demand(m, z, pel_size(m)) == 0,
          "zeros: outside the module nothing is given back");
    const size_t freed = pel_zero_on_demand(m, z, size);
    CHECK(freed >= size - 3 * 0x10000 && freed < size && committed(m) == was - freed, "zeros: %zu KB of %zu KB given back", freed >> 10, size >> 10);
    CHECK(add((2 << 20) + 5, 0) == 9 && committed(m) == was - freed, "zeros: a piece in use kept what it holds");
    SetLastError(1234);
    const int got = add(3 << 20, 7);
    CHECK(got == 7 && GetLastError() == 1234 && committed(m) == was - freed + 0x10000, "zeros: used again, 64 KB is there, %d in it", got);
    CHECK(z[1 << 20] == 0 && add(3 << 20, 1) == 8, "zeros: a read finds a zero, a second write the first");
    HANDLE t[8];
    go = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (int i = 0; i < 8; ++i) t[i] = CreateThread(NULL, 0, zeros_thread, m, 0, NULL);
    SetEvent(go);
    for (int i = 0; i < 8; ++i) WaitForSingleObject(t[i], INFINITE), CloseHandle(t[i]);
    CloseHandle(go);
    CHECK(zeros_right == 8 && committed(m) == was && add(3 << 20, 0) == 8 && add((2 << 20) + 5, 0) == 9,
          "zeros: 8 threads used all of it at once, and nothing in it is lost");
    zeros_right = 0;
}

/* The code read as it is used: the same module, its 4 MB that never runs never held. */
static void on_demand(const wchar_t *path, int avoid) {
    char err[512];
    pel_options opt = {resolve, NULL, avoid, NULL, 1 << 20};
    pel_module *m = pel_load_file(path, &opt, err, sizeof err);
    CHECK(m != NULL, "on demand: loads%s%s", m ? "" : ": ", m ? "" : err);
    if (!m) return;
    CHECK(pel_demand_size(m) > 4 << 20 && committed(m) < 6 << 20, "on demand: %zu KB of %zu KB held", committed(m) >> 10,
          pel_size(m) >> 10);
    const int handled = ((int0_t)pel_symbol(m, "mod_handler"))();
    CHECK(handled == 1, "on demand: the module's own exception handler, with code not read yet, called %d time(s)", handled);
    exercise(m, "on demand");
    const size_t before = pel_demand_read(m);
    HANDLE t[16];
    go = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (int i = 0; i < 16; ++i) t[i] = CreateThread(NULL, 0, far_thread, pel_symbol(m, i & 1 ? "mod_far2" : "mod_farther"), 0, NULL);
    SetEvent(go);
    int right = 0;
    for (int i = 0; i < 16; ++i) {
        DWORD code = 0;
        WaitForSingleObject(t[i], INFINITE);
        GetExitCodeThread(t[i], &code);
        CloseHandle(t[i]);
        right += code == (i & 1 ? 79u : 78u);
    }
    CloseHandle(go);
    const size_t more = pel_demand_read(m) - before;
    CHECK(right == 16 && more && more <= 0x20000, "on demand: 16 threads at two new places, %d right, %zu KB read", right, more >> 10);
    trimmed(m);
    zeros_given_back(m);
    refused_read(m);
    pel_module *second = pel_load_file(path, &opt, err, sizeof err);
    CHECK(second && !pel_demand_size(second) && ((int0_t)pel_symbol(second, "mod_far"))() == 77, "on demand: a second module is loaded whole");
    pel_unload(second);
    pel_unload(m);
}

static IMAGE_NT_HEADERS64 *headers_of(void *base) {
    return (IMAGE_NT_HEADERS64 *)((char *)base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 4) {
        fprintf(stderr, "usage: test_loader <test_mod.dll> <test_tls.dll> <longshot_tls.dll>\n");
        return 2;
    }
    wchar_t mod[MAX_PATH], tls[MAX_PATH], slot_path[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, mod, MAX_PATH);
    MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, tls, MAX_PATH);
    MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, slot_path, MAX_PATH);
    char err[512];
    pel_options opt = {resolve, NULL, 1};

    pel_module *m1 = pel_load_file(mod, &opt, err, sizeof err);
    CHECK(m1 != NULL, "load from file%s%s", m1 ? "" : ": ", m1 ? "" : err);
    if (!m1) return 1;
    void *base = pel_base(m1);
    CHECK((unsigned long long)(size_t)base != headers_of(base)->OptionalHeader.ImageBase, "loaded away from the image base (%p)", base);
    exercise(m1, "file");

    FILE *f = _wfopen(mod, L"rb");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *bytes = malloc((size_t)n);
    fread(bytes, 1, (size_t)n, f);
    fclose(f);
    pel_module *m2 = pel_load_memory(bytes, (size_t)n, &opt, err, sizeof err);
    free(bytes);
    CHECK(m2 != NULL, "second copy from memory%s%s", m2 ? "" : ": ", m2 ? "" : err);
    if (m2) {
        ((set_t)pel_symbol(m1, "mod_set_ctor_value"))(7);
        CHECK(((int0_t)pel_symbol(m2, "mod_ctor_value"))() == 42, "the two copies keep their own data");
        pel_unload(m2);
    }
    pel_unload(m1);
    on_demand(mod, 0);
    on_demand(mod, 1);

    pel_module *bad = pel_load_file(tls, &opt, err, sizeof err);
    CHECK(bad == NULL && strstr(err, "thread-local"), "a module with thread-local data is refused (%s)", bad ? "loaded" : err);
    if (bad) pel_unload(bad);

    /* (a TLS slot: longshot_tls.dll, loaded by Windows) */
    HMODULE slot_dll = LoadLibraryW(slot_path);
    typedef void (*slot_fn)(ULONG *, void **, SIZE_T *);
    slot_fn get_slot = slot_dll ? (slot_fn)(void *)GetProcAddress(slot_dll, "longshot_tls_slot") : NULL;
    CHECK(get_slot != NULL, "longshot_tls.dll loads and exports its slot");
    if (get_slot) {
        pel_tls_slot slot = {0};
        get_slot(&slot.index, &slot.template_data, &slot.capacity);
        CHECK(slot.capacity >= 64 * 1024 && slot.template_data, "the slot: index %lu, %zu bytes", slot.index, slot.capacity);
        pel_options with_slot = {resolve, NULL, 1, &slot};
        pel_module *t1 = pel_load_file(tls, &with_slot, err, sizeof err);
        CHECK(t1 != NULL, "with the slot, the module with thread-local data loads%s%s", t1 ? "" : ": ", t1 ? "" : err);
        if (t1) {
            tls_bump = (int0_t)pel_symbol(t1, "tls_value");
            int a = tls_bump(), b = tls_bump(), c = 0;
            HANDLE th = CreateThread(NULL, 0, other_thread, &c, 0, NULL);
            WaitForSingleObject(th, INFINITE);
            CloseHandle(th);
            CHECK(a == 106 && b == 107 && c == 106, "its thread-locals: this thread %d %d, a new thread %d (106 107 106)", a, b, c);
            pel_module *t2 = pel_load_file(tls, &with_slot, err, sizeof err);
            CHECK(t2 == NULL && strstr(err, "taken"), "a second module is refused the slot (%s)", t2 ? "loaded" : err);
            if (t2) pel_unload(t2);
            pel_unload(t1);
            CHECK(!slot.taken, "unloading frees the slot");
        }
        slot.capacity = 16;
        pel_module *cramped = pel_load_file(tls, &with_slot, err, sizeof err);
        CHECK(cramped == NULL && strstr(err, "slot holds"), "a slot too small is refused (%s)", cramped ? "loaded" : err);
        if (cramped) pel_unload(cramped);
    }

    pel_options plain = {NULL, NULL, 0};
    pel_module *unresolved = pel_load_file(mod, &plain, err, sizeof err);
    CHECK(unresolved == NULL && strstr(err, "host_add"), "an unresolved import is named (%s)", unresolved ? "loaded" : err);
    if (unresolved) pel_unload(unresolved);

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
