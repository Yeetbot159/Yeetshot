"""CreateThread with a small explicit stack: the wrapper must grow past glibc's static TLS block.

glibc keeps the executable's static TLS block at the top of every thread's stack and refuses, with EINVAL, a stack too small to
hold that block plus a guard page and a rest stack. The shipped host binary's PT_TLS MemSiz is 0x00f1f0 = 61,936 bytes, so the
64 KiB stack host/hos_ab.c asks for could not start there although the same request starts in a small program (HOS_AB logged
"the A/B's thread did not start"). Windows takes any explicit stack size, so CreateThread treats the request as a floor, grows
it, and retries larger if glibc still refuses (a startup library's TLS block is not in the executable's phdrs).

The real stack_round, tls_of_main, static_tls_size and CreateThread are cut from host/posix/win32_posix.c over a 61,936-byte
__thread block, so the refusal is reproduced here; thread_new, thread_entry and error_of are stubs. What the thread actually got
is read back with pthread_getattr_np inside it. Run: python -I -B tests/test_create_thread_small_stack.py.
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "tests the POSIX thread shim"}
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import between


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    posix = ROOT / "host" / "posix"
    source = (posix / "win32_posix.c").read_text()
    shim = between(source, "static SIZE_T stack_round(", "HANDLE GetCurrentThread(")
    harness = r"""
#define _GNU_SOURCE
#include <windows.h>
#include <link.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* (the shipped host binary's PT_TLS MemSiz is 0x00f1f0 = 61,936 bytes: this fixture carries that block, so a 64 KiB request
   sits below glibc's static TLS plus a rest stack in the same way it does in the game) */
static __thread char tls_block[61936];
static void *volatile tls_keep;   /* (the block is escaped to a volatile sink, so the compiler cannot drop the TLS segment) */

static __thread DWORD last_error;
static DWORD error_of(int e) { return (DWORD)e; }

typedef struct HThread {
    pthread_t th;
    pid_t tid;
    LPTHREAD_START_ROUTINE fn;
    void *arg;
    int refs;
} HThread;

static HThread *thread_new(void) { return (HThread *)calloc(1, sizeof(HThread)); }
static void *thread_entry(void *p) {
    HThread *t = (HThread *)p;
    t->tid = 1;
    t->fn(t->arg);
    return NULL;
}
"""
    cases = r"""
static _Atomic int body_ran;
static _Atomic size_t seen_stack;
static void run_body(void *arg) {
    /* (the whole block is written and escaped: the TLS segment must exist for the size under test to mean anything) */
    memset(tls_block, (int)(intptr_t)arg, sizeof tls_block);
    tls_keep = tls_block;
    pthread_attr_t ga;
    size_t got = 0;
    if (!pthread_getattr_np(pthread_self(), &ga)) {
        pthread_attr_getstacksize(&ga, &got);
        pthread_attr_destroy(&ga);
    }
    atomic_store_explicit(&seen_stack, got, memory_order_release);
    atomic_store_explicit(&body_ran, 1, memory_order_release);
}
static DWORD WINAPI body(void *arg) {
    run_body(arg);
    return 0;
}
static void *raw_body(void *arg) {
    run_body(arg);
    return NULL;
}
static size_t stack_got(void) { return atomic_load_explicit(&seen_stack, memory_order_acquire); }
static void wait_for_body(void) {
    const struct timespec pause = {0, 1000 * 1000};
    for (int i = 0; i < 5000 && !atomic_load_explicit(&body_ran, memory_order_acquire); i++) nanosleep(&pause, NULL);
    assert(atomic_load_explicit(&body_ran, memory_order_acquire));
    atomic_store_explicit(&body_ran, 0, memory_order_relaxed);
}
int main(void) {
    assert(static_tls_size() >= sizeof tls_block);   /* (the fixture's own block is in the binary's phdrs) */

    /* the size the wrapper chooses for a request: the block plus 64 KiB when the request is under it, the request itself
       above it, the executable's 8 MB for none, and nothing at all for a size that cannot exist. Asserted directly, because a
       glibc that refuses a small stack would also be rescued by the retry below, hiding a missing floor. */
    const SIZE_T floor = sizeof tls_block + (64u << 10);
    assert(stack_want(64u << 10) >= floor);
    assert(stack_want(128u << 10) >= floor);
    assert(stack_want(64u << 10) % 0x10000 == 0);
    assert(stack_want(1u << 20) == (1u << 20));
    assert(stack_want(64u << 20) == (64u << 20));
    assert(stack_want(0) == (8u << 20));
    assert(stack_want((SIZE_T)-4096) == 0);

    /* glibc on its own with the size HOS_AB asks for: reported, so a platform that accepts it says so rather than passing
       quietly for the wrong reason */
    pthread_attr_t raw;
    pthread_t raw_thread;
    pthread_attr_init(&raw);
    pthread_attr_setstacksize(&raw, 64u << 10);
    pthread_attr_setdetachstate(&raw, PTHREAD_CREATE_DETACHED);
    const int rr = pthread_create(&raw_thread, &raw, raw_body, NULL);
    pthread_attr_destroy(&raw);
    printf("a bare 64 KiB pthread_create here: %s\n", rr ? strerror(rr) : "accepted");
    if (!rr) wait_for_body();

    /* the size host/hos_ab.c asks for: too small for this program's static TLS block plus the rest it keeps, so grown */
    assert(CreateThread(NULL, 64u << 10, body, NULL, 0, NULL));
    wait_for_body();
    assert(stack_got() >= sizeof tls_block + (32u << 10));

    /* above the block but still under the block plus that rest, so still grown */
    assert(CreateThread(NULL, 128u << 10, body, NULL, 0, NULL));
    wait_for_body();
    assert(stack_got() >= sizeof tls_block + (32u << 10));

    /* no size asked: the executable's 8 MB, unchanged */
    assert(CreateThread(NULL, 0, body, NULL, 0, NULL));
    wait_for_body();
    assert(stack_got() == (8u << 20));

    /* a large explicit stack (guest thread style), unchanged */
    assert(CreateThread(NULL, 64u << 20, body, NULL, 0, NULL));
    wait_for_body();
    assert(stack_got() == (64u << 20));

    /* already above the floor: passed through as asked */
    assert(CreateThread(NULL, 1u << 20, body, NULL, 0, NULL));
    wait_for_body();
    assert(stack_got() == (1u << 20));

    /* not a representable size: refused outright, never turned into a smaller thread */
    assert(CreateThread(NULL, (SIZE_T)-4096, body, NULL, 0, NULL) == NULL);
    assert(!atomic_load_explicit(&body_ran, memory_order_acquire));
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as temp:
        fixture = Path(temp) / "create_thread.c"
        fixture.write_text(harness + shim + cases)
        exe = fixture.with_suffix("")
        subprocess.run([args.cc, "-std=gnu11", "-O2", "-Werror", "-pthread", "-I", str(posix), str(fixture),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    main()
