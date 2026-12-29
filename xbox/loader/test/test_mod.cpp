// The loader's test module, built like the game module (llvm-mingw, -femulated-tls): one export for each thing the
// loader must get right.
#include <stdexcept>
#include <windows.h>

extern "C" __declspec(dllimport) int host_add(int a, int b);

static const char *const names[] = {"zero", "one", "two"};   // (a table of pointers: base relocations)
static int ctor_value;
static struct Init { Init() { ctor_value = 42; } } init;     // (the CRT's start-up runs constructors)
static thread_local int tls_count;                           // (emulated TLS: TlsAlloc, no TLS directory data)

extern "C" __declspec(dllexport) int mod_add(int a, int b) { return a + b; }
extern "C" __declspec(dllexport) const char *mod_name(int i) { return names[i]; }
extern "C" __declspec(dllexport) int mod_ctor_value() { return ctor_value; }
extern "C" __declspec(dllexport) void mod_set_ctor_value(int v) { ctor_value = v; }
extern "C" __declspec(dllexport) int mod_tls_bump() { return ++tls_count; }
extern "C" __declspec(dllexport) int mod_host_call(int a, int b) { return host_add(a, b) * 2; }

// (4 MB of code that never runs, and a function past it: the loader reads code as it is used, test_loader.c)
__asm__(".text\n.p2align 4\n.fill 0x400000, 1, 0xCC\n.globl far_code\nfar_code:\n movl $77, %eax\n ret\n.fill 0x20000, 1, 0xCC\n"
        ".globl far_code2\nfar_code2:\n movl $79, %eax\n ret\n.fill 0x20000, 1, 0xCC\n"
        ".globl farther_code\nfarther_code:\n movl $78, %eax\n ret\n");
extern "C" int far_code(), far_code2(), farther_code();
extern "C" __declspec(dllexport) int mod_far() { return far_code(); }
extern "C" __declspec(dllexport) int mod_far2() { return far_code2(); }
extern "C" __declspec(dllexport) int mod_farther() { return farther_code(); }

// (zeros by the MB: pel_zero_on_demand)
static volatile unsigned char zeros[4 << 20];
extern "C" __declspec(dllexport) volatile unsigned char *mod_zeros() { return zeros; }
extern "C" __declspec(dllexport) int mod_zeros_add(int at, int v) { return zeros[at] += (unsigned char)v; }

// (a handler of the module's own, called first, for code of the module not read yet: its own included)
static volatile long handled;
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *info) {
    if (info->ExceptionRecord->ExceptionCode != 0xE0001234) return EXCEPTION_CONTINUE_SEARCH;
    ++handled;
    return EXCEPTION_CONTINUE_EXECUTION;
}
extern "C" __declspec(dllexport) int mod_handler() {
    void *h = AddVectoredExceptionHandler(1, on_fault);
    const int value = far_code();
    RaiseException(0xE0001234, 0, 0, nullptr);
    return RemoveVectoredExceptionHandler(h) && value == 77 ? int(handled) : -1;
}

extern "C" __declspec(dllexport) int mod_throw_catch(int v) {   // (unwinding needs the registered exception table)
    try {
        if (v) throw std::runtime_error("thrown in the module");
        return 0;
    } catch (const std::exception &) {
        return v + 1;
    }
}
