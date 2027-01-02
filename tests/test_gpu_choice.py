"""The Insert menu's GPU device row (gpu/vk/gpu_choice.h and its use in vk_main.cpp's pick_device), no game or GPU
required.

python -I -B tests/test_gpu_choice.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import setting  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))
from menu_model_fixture import renderer_text   # noqa: E402
RUN_ALL_ARGS = ["--cxx", "{cxx}"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    vk = ROOT / "gpu" / "vk"
    main_src = (vk / "vk_main.cpp").read_text(encoding="utf-8")
    pick = main_src[main_src.index("bool pick_device() {"):]
    pick = pick[:pick.index("\n}\n")]
    for need, why in (("settings_init()", "the saved choice is read before it is used"),
                      ("set_gpu_count((int)valid_gpus.size())", "the row offers only the usable GPUs"),
                      ("p.apiVersion >= VK_API_VERSION_1_3", "only Vulkan 1.3 GPUs are listed"),
                      ('getenv("RX_VK_DEVICE")', "RX_VK_DEVICE wins over the row"),
                      ("gpu_choice::menu_device(opts.gpu_device, (int)valid_gpus.size())", "the row's choice is taken")):
        if need not in pick:
            raise SystemExit("pick_device: %s is missing (%s)" % (need, why))
    if pick.index("settings_init()") > pick.index("gpu_choice::menu_device"):
        raise SystemExit("pick_device reads the GPU row before settings_init")
    if pick.index('getenv("RX_VK_DEVICE")') > pick.index("gpu_choice::menu_device"):
        raise SystemExit("pick_device takes the GPU row before RX_VK_DEVICE")
    menu = renderer_text()
    # (the row saved as the card itself, gpu_device_id=, and found where it is in this run's list: gpu_choice.h)
    if "gpu_device_cards.push_back({p.vendorID, p.deviceID})" not in pick or \
            pick.index("gpu_device_cards.push_back") > pick.index("set_gpu_count("):
        raise SystemExit("pick_device: the usable GPUs' models (gpu_device_cards) are not listed before the row is counted")
    count = menu[menu.index("void set_gpu_count(int count) {"):]
    count = count[:count.index("\n}\n")]
    if "gpu_choice::menu_of_card(gpu_device_cards, gpu_saved_card)" not in count or \
            count.index("menu_of_card") > count.index("opts.gpu_device = at;"):
        raise SystemExit("set_gpu_count: the saved card is not found in the list before the row is set")
    # (the card the game keeps, gpu_device_id=, read from the start's snapshot; the game writes it when the row is set, from
    # the capabilities' ids, card_id: a missing card is kept, as no write touches it)
    if "gpu_saved_card.assign(card, strcspn(card," not in menu or "settings_start().gpu_device_id" not in menu:
        raise SystemExit("settings_init: the start's gpu_device_id is not the card looked for")
    if "gpu_choice::card_id(gpu_device_cards, (int)i)" not in menu:
        raise SystemExit("fill_capabilities: the GPUs' ids (gpu_choice.h card_id) are not given beside their names")
    service = (ROOT / "game" / "crates" / "api" / "src" / "settings" / "service.rs").read_text(encoding="utf-8")
    if 'out.push(("gpu_device_id".to_owned(), card.unwrap_or_default()));' not in service:
        raise SystemExit("the game does not keep the chosen card's id (gpu_device_id=) from the capabilities")
    # (#2434: the game owns the row and the file: system/graphics declares it, Auto then the renderer's GPUs, applied at the
    # next start, outside the quality preset; the game saves the card as gpu_device_id= beside its place, options_store.rs)
    decl = setting("gpu_device")
    if not decl or decl.get("codec") != "gpu" or decl.get("choicesFrom") != "gpus" or decl.get("options") != ["Auto"] or \
            decl.get("restart") is not True or decl.get("presetExempt") is not True or "renderer" not in decl.get("abi", []):
        raise SystemExit("system/graphics: gpu_device is not Auto then the GPUs, a restart's, outside the quality preset")
    store = (ROOT / "game" / "crates" / "longshot-game" / "src" / "options_store.rs").read_text(encoding="utf-8")
    if 'Codec::Gpu => Some(("gpu_device_id", None)),' not in store:
        raise SystemExit("options_store.rs: the game does not keep the GPU row's card in gpu_device_id=")
    with tempfile.TemporaryDirectory(prefix="gpu-choice-") as tmp:
        exe = Path(tmp) / "gpu-choice"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests" / "test_gpu_choice.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
