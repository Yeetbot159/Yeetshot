"""Exercise present probe resource retirement with a fake driver, including partial initialization.

The probe initialization, idle wait and retirement are cut from the renderer. Both window-close
paths use their actual retirement statement. No game, GPU or Streamline SDK is needed.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between  # noqa: E402
from test_present_probe import FIXTURE, ROOT  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    window = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    streamline = (ROOT / "gpu/vk/vk_dlssg.cpp").read_text(encoding="utf-8")
    probe = between(replay, "constexpr int kProbeSlots = 32", "}  // namespace\n// doc: docs/dev/reference/architecture.md#frame-generations-presents")
    close = block(window, "void mkwvk_close_asked(void) {")
    shutdown = block(streamline, "bool dlssg_shutdown() {\n")   # (not the stand-in without Streamline: "{ return false; }")
    statement = r"if\s*\(dev\.device[^\n]*present_probe_retire\(\);"
    ordinary = re.search(statement, close)
    sl = re.search(statement, shutdown)
    if not ordinary or not sl or close.index("present_probe_close();") > close.index("dlssg_shutdown()"):
        raise SystemExit("probe close and retirement must be wired into both shutdown paths")
    if close.index("present_thread_drain()") > ordinary.start() or close.index("qk.owns_lock()") > ordinary.start() or \
            shutdown.index("lock_within(dev.present_mu)") > sl.start():
        raise SystemExit("probe retirement must follow presentation and queue locking")

    fixture = FIXTURE.split("// (the probe, cut from vk_replay.cpp)")[0]
    fixture = fixture.replace("#include <map>", "#include <map>\n#include <set>")
    fixture = fixture.replace("struct Dev {", "int fail_at = -1, creates = 0; bool idle_ok = false; int waits = 0, flushes = 0;\n"
                              "std::set<uintptr_t> live, destroyed;\n"
                              "bool fail_create() { return ++creates == fail_at; }\n"
                              "template<class H> void made(H h) { if (!live.insert((uintptr_t)h).second) std::abort(); }\n"
                              "template<class H> void gone(H h) { if (!idle_ok || !live.erase((uintptr_t)h) || "
                              "!destroyed.insert((uintptr_t)h).second) std::abort(); }\nstruct Dev {")
    fixture = fixture.replace("VkPhysicalDeviceProperties props{};", "VkPhysicalDeviceProperties props{};\n"
                              "    std::mutex present_queue_mu, presenter_queue_mu;")
    # (a failed create leaves its handle undefined: the fake writes one it never made, which a destroy then aborts on)
    fixture = fixture.replace("*out = handle<VkQueryPool>(0x100);", "if (fail_create()) { *out = handle<VkQueryPool>(0xbad1); return VK_ERROR_OUT_OF_HOST_MEMORY; }\n"
                              "    *out = handle<VkQueryPool>(0x100); made(*out);")
    fixture = fixture.replace("*out = handle<VkCommandPool>(0x200);", "if (fail_create()) { *out = handle<VkCommandPool>(0xbad2); return VK_ERROR_OUT_OF_HOST_MEMORY; }\n"
                              "    *out = handle<VkCommandPool>(0x200); made(*out);")
    fixture = fixture.replace("*out = handle<VkCommandBuffer>(n += 16);", "if (fail_create()) return VK_ERROR_OUT_OF_HOST_MEMORY;\n"
                              "    *out = handle<VkCommandBuffer>(n += 16);")
    fixture = fixture.replace("*out = handle<VkFence>(n += 16);", "if (fail_create()) { *out = handle<VkFence>(0xbad3); return VK_ERROR_OUT_OF_HOST_MEMORY; }\n"
                              "    *out = handle<VkFence>(n += 16); made(*out);")
    fixture += r"""
void queue_flush_locked() { ++flushes; }
void present_gate_release_locked() {}   // (no gate: test_submit_oom.py runs its wait)
VkResult vkDeviceWaitIdle(VkDevice) { ++waits; return idle_ok ? VK_SUCCESS : VK_ERROR_DEVICE_LOST; }
void vkDestroyFence(VkDevice, VkFence h, const VkAllocationCallbacks*) { gone(h); }
void vkDestroyCommandPool(VkDevice, VkCommandPool h, const VkAllocationCallbacks*) { gone(h); }
void vkDestroyQueryPool(VkDevice, VkQueryPool h, const VkAllocationCallbacks*) { gone(h); }
"""
    fixture += "\n" + probe + "\n" + block(replay, "bool device_idle_for_probe_locked() {")
    fixture += "\n" + block(replay, "bool present_probe_has_resources() {")
    fixture += "\n" + block(replay, "void present_probe_retire() {")
    fixture += "\nvoid ordinary_close() { " + ordinary.group() + " }\n"
    fixture += "void streamline_close() { " + sl.group() + " }\n"
    fixture += r"""
int main(int argc, char** argv) {
    if (argc != 4) return 1;
#ifdef _WIN32
    _putenv_s("RX_VK_PRESENT_PROBE", argv[3]);
#else
    setenv("RX_VK_PRESENT_PROBE", argv[3], 1);
#endif
    fail_at = std::atoi(argv[1]);
    const bool ready = probe_ready(0);
    if (ready != (fail_at < 0)) return 2;
    const size_t made_count = live.size();
    if (fail_at < 0 && made_count != 2 + 2 * kProbeSlots) return 3;
    if (fail_at > 1 && made_count == 0) return 4;
    probe_close();
    if (probe.reader) return 5;
    auto close = std::atoi(argv[2]) ? streamline_close : ordinary_close;
    idle_ok = false;
    close();
    if (live.size() != made_count || !destroyed.empty()) return 6;
    if (made_count && (waits != 1 || flushes != 1)) return 7;
    idle_ok = true;
    close();
    if (!live.empty() || destroyed.size() != made_count || present_probe_has_resources()) return 8;
    const int after = waits;
    close();
    if (!live.empty() || destroyed.size() != made_count) return 9;
    if (!std::atoi(argv[2]) && waits != after) return 10;
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="probe-retirement-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / ("fixture.exe" if sys.platform == "win32" else "fixture")
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-pthread", "-I" + str(args.headers), str(cpp), "-o", str(exe)], check=True)
        # Query pool, command pool, every command buffer and every fence can fail in turn.
        for path in (0, 1):
            for failure in [-1] + list(range(1, 2 + 4 * 32 + 1)):
                result = subprocess.run([str(exe), str(failure), str(path), str(tmp / "probe.csv")], capture_output=True, text=True)
                if result.returncode:
                    raise SystemExit("retirement path %d, create failure %d: exit %d\n%s%s" %
                                     (path, failure, result.returncode, result.stdout, result.stderr))
    print("ok: probe resources survive failed idle and retire after successful idle on both close paths")


if __name__ == "__main__":
    main()
