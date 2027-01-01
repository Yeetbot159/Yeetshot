"""Direct3D 12: the renderer's status tells the game side when the Insert menu or a mod's UI holds the input.

The game's settings host reads `settings_link::menu_open` from `LsRendererStatus.input_held`, and the Insert menu's
owners use it to learn that the menu opened (its rows then read and drawn) and to keep the game's own input out. A
status stub that leaves it 0 draws an empty page and lets the game see the menu's keys. And which upscaler runs, and the display's refresh.
The source, no GPU needed (xbox/app/test/test_renderer.cpp reads the values):
python -I -B tests/test_d3d12_menu_status.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    api = (ROOT / "gpu/d3d12/d3d_api.cpp").read_text(encoding="utf-8")
    status = block(api, "int api_renderer_status(LsRendererStatus* out) {")
    for text in (
        "out->size = sizeof(LsRendererStatus);",
        "out->layout = LS_CAPS_LAYOUT;",
        "out->input_held = (mkwvk::ui_modal() || mkwvk::ui_captures_input()) ? 1 : 0;",
        "out->render_state = mkwvk::ui_modal() ? HOS_RENDER_MENU_OPEN : 0;",
        "out->upscaler = (uint8_t)mkwvk::upscaler_rows::family(temporal_drawing());",
        "return 1;",
    ):
        if text not in status:
            raise SystemExit("d3d_api.cpp: api_renderer_status is missing `%s`" % text)
    # (the display's refresh, by which the game words the frame generation rows and cuts their choices, and has them read again when it changes)
    caps = block(api, "int api_capabilities(LsCapabilities* out) {")
    for text in ("out->refresh_mhz = (uint32_t)std::max(0, present_refresh_mhz());", "((uint64_t)out->refresh_mhz << 8)"):
        if text not in caps:
            raise SystemExit("d3d_api.cpp: api_capabilities is missing `%s`" % text)
    header = (ROOT / "gpu/d3d12/d3d_ui.h").read_text(encoding="utf-8")
    for fn in ("bool ui_modal();", "bool ui_captures_input();"):
        if fn not in header:
            raise SystemExit("d3d_ui.h: it does not declare `%s`" % fn)
    ui = (ROOT / "gpu/d3d12/d3d_ui_game.cpp").read_text(encoding="utf-8")
    for fn in ("bool ui_modal()", "bool ui_captures_input()"):
        if fn not in ui:
            raise SystemExit("d3d_ui_game.cpp: it does not define `%s`" % fn)
    print("the Direct3D 12 renderer status reports the Insert menu and mod UI's input hold")


if __name__ == "__main__":
    main()
