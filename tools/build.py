"""Build a Windows development candidate from a pinned local Recomp installation (Beta 4; Beta 3 still builds)."""

import argparse
from collections.abc import Iterable
from contextlib import contextmanager
import hashlib
import importlib.util
import json
import msvcrt
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import tomllib

from paths import DEVELOPMENT, IMAGES, MODULES, PC, ROOT, SOURCES, TITLE, WORK, sha256
from hud_assets import HUD_ASSETS, build_atlas


BUILDS = WORK / "builds"
COMPILER = Path("llvm-mingw/bin/x86_64-w64-mingw32-clang.exe")
RUNTIME_DIRS = ("core", "gfx", "audio", "media", "input", "net", "ui", "platform", "debug")
ENGINE_DIRS = ("runtime", "recompiler", "third_party", f"packs/{TITLE}")
# One compatibility manifest per supported Recomp installation; the work tree is named after it.
MANIFESTS = {"Beta 4": PC / "compat/pcsg00351-1.05-beta4.json", "Beta 3": PC / "compat/pcsg00351-1.05-beta3.json"}
MANIFEST = MANIFESTS["Beta 4"]
GUEST_PATCH_HEADERS = {
    "game_part15.c": ("nova_world.h",),
    "game_part22.c": ("nova_menu.h",),
    "game_part27.c": ("nova_menu.h",),
    "game_part28.c": ("nova_menu.h",),
    "game_part29.c": ("nova_menu.h",),
    "game_part30.c": ("nova_menu.h",),
    "game_part32.c": ("nova_camera.h",),
    "game_part38.c": ("nova_menu.h",),
    "game_part40.c": ("nova_trace.h", "nova_camera.h", "nova_player.h"),
    "game_part42.c": ("nova_player.h", "nova_menu.h", "nova_vita_hud.h"),
    "game_part43.c": ("nova_subpage.h", "nova_camera.h", "nova_world.h", "nova_menu.h"),
    "game_part47.c": ("nova_trace.h",),
    "game_part49.c": ("nova_trace.h", "nova_world.h"),
    "game_part51.c": ("nova_trace.h",),
    "game_part52.c": ("nova_world.h",),
}
HEADERS = sorted({name for names in GUEST_PATCH_HEADERS.values() for name in names})
HOST_SUPPORT = ("nova_subpage_hud.inc", "nova_wheel_hud.inc", "nova_pc_hud.inc", "nova_hud_assets.inc", "nova_actions.h")
HOST_PATCH = ("runtime/ui/window.c", "runtime/ui/overlay.cpp", "runtime/gfx/display.c", "runtime/media/video.c",
              f"packs/{TITLE}/buttons.c")


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def inventory(root: Path, files: Iterable[Path]) -> dict[str, str]:
    return {p.relative_to(root).as_posix(): sha256(p) for p in sorted(files) if p.is_file()}


def mod_inputs(pc: Path, sources: Path) -> dict[str, str]:
    """build.py's own inputs under the names of the development tree, so that a release, which keeps the
    sources in src/, has the digest of the tree it was packed from."""
    files = [pc / "tools/build.py", pc / "tools/hud_assets.py", pc / "compat" / MANIFEST.name]
    return {**inventory(pc, files), **{f"game/{TITLE}/{p.name}": sha256(p) for p in sorted(sources.glob("*")) if p.is_file()}}


def tree_digest(entries: dict[str, str]) -> str:
    data = json.dumps(entries, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(data.encode()).hexdigest()


def guest_sources(generated: Path) -> list[Path]:
    return sorted(p for p in generated.iterdir()
                  if p.is_file() and p.suffix in (".c", ".h", ".img"))


def engine_files(engine: Path) -> list[Path]:
    return [p for d in ENGINE_DIRS for p in (engine / d).rglob("*") if "__pycache__" not in p.parts]


def source_digest(engine: Path) -> str:
    return tree_digest(inventory(engine, engine_files(engine)))


def locate_installation(installation: Path) -> tuple[Path, Path, Path]:
    """The engine sources the current generation was built from, the toolchain and the title folder.

    Setup's in-place update (Beta 3, release 4) leaves the release's `engine` folder as it was and keeps
    the newer engine sources as a verified component under NovaData/Updates; the bundled toolchain and
    Python stay in `engine`. The generation's provenance names the component it was built from."""
    installation = installation.resolve(strict=True)
    nova_data = installation / "NovaData"
    generation = (nova_data / "current.txt").read_text().strip()
    require(re.fullmatch(r"[a-f0-9]{24}", generation) is not None, "invalid installation generation")
    install = nova_data / "installs" / generation
    sources = installation / "engine"
    provenance = install / "provenance.json"
    record = json.loads(provenance.read_text(encoding="utf-8"))["sources"]["engine"] if provenance.is_file() else {}
    if str(record.get("origin", "release")).startswith("update:"):
        content = record["content"]
        sources = nova_data / "Updates/components/engine" / content[:16]
        component = json.loads((sources / "component.json").read_text(encoding="utf-8"))
        require(component.get("content_sha256") == content, "the engine update component differs from its provenance")
    return sources, installation / "engine/toolchain", install / "library/decrypted" / TITLE


def inputs(engine: Path, toolchain: Path, title: Path) -> dict[str, str]:
    generated = title / "recomp"
    firmware = title.parents[1] / "firmware/3.74"
    return {
        "title": title.name,
        "game_version": (title / "version").read_text().strip(),
        "recomp_version": (engine / "version.txt").read_text().strip(),
        "entry": (generated / "entry.txt").read_text().strip(),
        "recompile_inputs": (generated / ".recompile_inputs").read_text().strip(),
        "part_inputs": (generated / "obj_win/.part_inputs").read_text().strip(),
        "elf": sha256(title / "elf/eboot.bin.elf"),
        "patch_eboot": sha256(title / "patch0/eboot.bin"),
        "stock_host": sha256(generated / "game_host.exe"),
        "engine_sources": source_digest(engine),
        "toolchain": tree_digest(inventory(toolchain, toolchain.rglob("*"))),
        "firmware": tree_digest(inventory(firmware, firmware.rglob("*"))),
        "filesystem": tree_digest(inventory(generated / "fs", (generated / "fs").rglob("*"))),
        "generated": tree_digest(inventory(generated, guest_sources(generated))),
        "guest_objects": tree_digest(inventory(generated, (generated / "obj_win").glob("*.o"))),
    }


def check_inputs(observed: dict[str, str]) -> None:
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    expected = manifest["inputs"]
    require(expected.keys() == observed.keys(), "input schema differs from the compatibility manifest")
    failures = [f"{key}: expected {allowed}, found {observed[key]}" for key, allowed in expected.items()
                if observed[key] != allowed]
    require(not failures, "unsupported local inputs:\n" + "\n".join(failures))


def verify_guest_abi(title: Path) -> None:
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    require(manifest["guest_abi_schema"] == 1, "unknown guest ABI schema")
    elf = (title / "elf/eboot.bin.elf").read_bytes()
    require(len(elf) >= 52 and elf[:6] == b"\x7fELF\x01\x01", "expect a little-endian 32-bit ELF")
    header_offset, = struct.unpack_from("<I", elf, 28)
    header_size, header_count = struct.unpack_from("<HH", elf, 42)
    require(header_size >= 32 and header_offset + header_size * header_count <= len(elf),
            "invalid ELF program header table")
    execute = []
    for i in range(header_count):
        kind, offset, address, _, size, _, flags, _ = struct.unpack_from("<8I", elf, header_offset + i * header_size)
        if kind == 1 and flags & 1:
            require(offset + size <= len(elf), "executable ELF segment exceeds the input file")
            execute.append((address, address + size, offset))
    for name, site in manifest["guest_sites"].items():
        address = int(site["address"], 16)
        expected = bytes.fromhex(site["bytes"])
        require(site["mode"] == "thumb" and address % 2 == 0 and bool(expected), f"invalid guest site: {name}")
        matches = [offset + address - first for first, last, offset in execute
                   if first <= address and address + len(expected) <= last]
        require(len(matches) == 1, f"guest site is outside a unique executable segment: {name}")
        start = matches[0]
        require(elf[start:start + len(expected)] == expected, f"guest instructions changed: {name}")


def part_stamp(engine: Path, toolchain: Path, sources: Path, installed_log: Path, expected: str) -> str:
    # build.py's guest cache includes absolute paths. Verify the recorded stamp, then
    # derive the relocated one using the same flags, toolchain and byte-identical headers.
    original = re.search(r"^\s*(.+?)\\toolchain\\llvm-mingw\\bin\\x86_64-w64-mingw32-clang\.exe ",
                         installed_log.read_text(encoding="utf-8"), re.MULTILINE)
    require(original is not None, "cannot identify original compilation paths")
    original_tools = Path(original[1]) / "toolchain"
    compiler = toolchain / COMPILER
    banner = subprocess.check_output([str(compiler), "--version"], text=True, encoding="utf-8")
    content = hashlib.sha256()
    for path in (sources / "recompiler/rt.h", sources / "runtime/platform/win32_compat.h",
                 *sorted((sources / "third_party/libatrac9").glob("*.h"))):
        content.update(path.read_bytes())

    def stamp(src: Path, tools: Path, version: str) -> str:
        flags = ["-O2", "-ffp-contract=off", "-w"]
        for name in RUNTIME_DIRS:
            flags.extend(("-I", str(src / "runtime" / name)))
        flags.extend(("-I", str(src / "recompiler"), "-I", str(src), "-D_FILE_OFFSET_BITS=64",
                      "-D_POSIX_THREAD_SAFE_FUNCTIONS", "-include", str(src / "runtime/platform/win32_compat.h"),
                      "-I", str(tools / "zlib/include")))
        fingerprint = content.copy()
        fingerprint.update("\0".join([str(tools / COMPILER), *flags, *version.split()]).encode())
        return fingerprint.hexdigest()

    original_banner = banner.replace(toolchain.parent.as_posix(), original_tools.parent.as_posix())
    # The release built from its own engine folder; an update builds from the component's sources.
    require(any(stamp(src, original_tools, original_banner) == expected for src in {original_tools.parent, engine}),
            "cannot verify the original guest object build recipe")
    return stamp(sources, toolchain, banner)


def stage(engine: Path, title: Path, stage: Path, observed: dict[str, str]) -> tuple[Path, Path]:
    sources = stage / "engine"
    guest = stage / "guest"
    for name in ENGINE_DIRS:
        shutil.copytree(engine / name, sources / name, ignore=shutil.ignore_patterns("__pycache__"))
    guest.mkdir()
    generated = title / "recomp"
    for path in guest_sources(generated):
        shutil.copy2(path, guest / path.name)
    shutil.copy2(generated / "entry.txt", guest / "entry.txt")
    shutil.copytree(generated / "obj_win", guest / "obj_win", ignore=shutil.ignore_patterns("imgui", "*.tmp"))
    require(source_digest(sources) == observed["engine_sources"], "staged engine differs from the local engine")
    require(tree_digest(inventory(guest, guest_sources(guest))) == observed["generated"],
            "staged guest input differs from the installation")
    require(tree_digest(inventory(guest, (guest / "obj_win").glob("*.o"))) == observed["guest_objects"],
            "staged guest objects differ from the installation")
    return sources, guest


@contextmanager
def stage_lock(target: Path):
    target.parent.mkdir(parents=True, exist_ok=True)
    with target.with_suffix(".lock").open("a+b") as lock:
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as error:
            raise ValueError(f"this work tree is already building: {target.name}") from error
        try:
            yield
        finally:
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)


def verify_reused_sources(engine: Path, generated: Path, sources: Path, guest: Path) -> None:
    ignored_host = set(HOST_PATCH) | {"runtime/core/" + name for name in (*HEADERS, *HOST_SUPPORT)}
    installed_host = inventory(engine, engine_files(engine))
    staged_host = inventory(sources, engine_files(sources))
    require({name: digest for name, digest in installed_host.items() if name not in ignored_host} ==
            {name: digest for name, digest in staged_host.items() if name not in ignored_host},
            "work tree has different upstream host sources")
    installed_guest = inventory(generated, guest_sources(generated))
    staged_guest = inventory(guest, guest_sources(guest))
    require({name: digest for name, digest in installed_guest.items() if name not in GUEST_PATCH_HEADERS} ==
            {name: digest for name, digest in staged_guest.items() if name not in GUEST_PATCH_HEADERS},
            "work tree has different upstream guest sources or images")
    require((generated / "entry.txt").read_bytes() == (guest / "entry.txt").read_bytes(),
            "work tree has a different guest entry")


def apply_to_work_tree(engine: Path, generated: Path, sources: Path, guest: Path, scratch: Path) -> None:
    # Apply the recipe to a small clean set of upstream files, then update the cached tree
    # only when the patched content differs. Unchanged translation units keep their mtimes.
    patched_host = scratch / "engine"
    patched_guest = scratch / "guest"
    patched_guest.mkdir()
    for name in HOST_PATCH:
        path = patched_host / name
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(engine / name, path)
    for name in GUEST_PATCH_HEADERS:
        shutil.copyfile(generated / name, patched_guest / name)
    applied = apply_trace(patched_host, patched_guest) | apply_camera(patched_host, patched_guest)
    applied |= apply_subpage(patched_host, patched_guest)
    applied |= apply_world(patched_host, patched_guest)
    apply_key_icons(patched_host)
    apply_window_shots(patched_host)
    require(applied == set(GUEST_PATCH_HEADERS), "guest patch does not match the declared dependencies")
    files = [(patched_host / name, sources / name) for name in HOST_PATCH]
    files.extend((patched_guest / name, guest / name) for name in GUEST_PATCH_HEADERS)
    files.extend((SOURCES / name, sources / "runtime/core" / name) for name in HEADERS)
    overlay_support_changed = False
    for name in HOST_SUPPORT:
        base = SOURCES / name
        installed = sources / "runtime/core" / name
        if not installed.is_file() or sha256(base) != sha256(installed):
            shutil.copyfile(base, installed)
            overlay_support_changed = True
    for original, destination in files:
        if not destination.is_file() or sha256(original) != sha256(destination):
            shutil.copyfile(original, destination)
    if overlay_support_changed:
        (sources / "runtime/ui/overlay.cpp").touch()


def insert(path: Path, context: bytes, replacement: bytes) -> None:
    data = path.read_bytes()
    # The installed C files may have been written with either newline convention.
    if b"\r\n" in data:
        context = context.replace(b"\n", b"\r\n")
        replacement = replacement.replace(b"\n", b"\r\n")
    require(data.count(context) == 1, f"expected one patch site in {path.name}: {context!r}")
    path.write_bytes(data.replace(context, replacement, 1))


def apply_trace(sources: Path, guest: Path) -> set[str]:
    sites = {
        "game_part40.c": (("81887e9e", "CAMERA_LAYER"), ("8187a480", "CAMERA_SUBLAYER")),
        "game_part47.c": (("81a1f284", "ASKA"),),
        "game_part49.c": (("81a7756c", "FRAME"),),
        "game_part51.c": (("81aede0c", "CLOCK"), ("81aede7c", "UPDATE_BEGIN"),
                          ("81aede7e", "UPDATE_END")),
    }
    for name, probes in sites.items():
        path = guest / name
        for address, label in probes:
            line = f"\tTR(0x{address}u);\n".encode("ascii")
            probe = f"\tnova_trace_guest(c, NOVA_TRACE_{label});\n".encode("ascii")
            insert(path, line, line + probe)
        include = b'#include "game.h"\n'
        insert(path, include, include + b'#include "nova_trace.h"\n')
    window = sources / "runtime/ui/window.c"
    top = b'#include "overlay.h"\n'
    insert(window, top, top + b'#include "nova_trace.h"\n')
    update = b"\t\tif (overlay_game_paused()) { extern void gfx_shader_prep_tick(void);"
    insert(window, update, b"\t\tnova_trace_window();\n" + update)
    return set(sites)


def apply_camera(sources: Path, guest: Path) -> set[str]:
    include = b'#include "game.h"\n'
    sites = {
        "game_part32.c": (("816c5580", "tps_enter"), ("816c57a0", "tps_delta"),
                          ("816c5318", "tps_center")),
        "game_part40.c": (("8188385e", "normal_enter"), ("81883a6a", "normal_delta"),
                          ("81882c24", "normal_center"), ("81880e76", "lock_tick")),
        "game_part43.c": (("8192bf0c", "switch_action"), ("8192bf1a", "switch_dispatch")),
    }
    for name, hooks in sites.items():
        path = guest / name
        insert(path, include, include + b'#include "nova_camera.h"\n')
        for address, function in hooks:
            line = f"\tTR(0x{address}u);\n".encode("ascii")
            insert(path, line, line + f"\tnova_camera_{function}(c);\n".encode("ascii"))
    window = sources / "runtime/ui/window.c"
    include = b'#include "overlay.h"\n'
    insert(window, include, include + b'#include "nova_camera.h"\n')
    focus = b"\t\t\tSDL_JoystickID source = pad_event_id(&e);\n"
    insert(window, focus, b'''\t\t\tif (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
\t\t\t\tnova_camera_input_boundary();
''' + focus)
    capture = b"\t\t\t\trel_on = want;\n"
    insert(window, capture, capture + b"\t\t\t\tnova_camera_input_boundary();\n")
    keys = b"\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F12)"
    insert(window, keys, b'''\t\t\tif ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
\t\t\t    nova_camera_switch_keyboard(e.key.scancode, e.type == SDL_EVENT_KEY_DOWN, e.key.repeat, e.key.mod)) {
\t\t\t\tif (e.type == SDL_EVENT_KEY_DOWN) { kbm_used(); kbm_auto = 1; }
\t\t\t\tcontinue;
\t\t\t}
''' + keys)
    overlay = sources / "runtime/ui/overlay.cpp"
    declaration = b"void settings_save(void);"
    insert(overlay, declaration, declaration + b"\nvoid settings_set_own(const char *key, const char *value);")
    row = b'\t\tui::row("Mouse sensitivity");\n'
    insert(overlay, row, b'''\t\tui::row("Nova direct camera (preview)", "Direct mouse look in Normal and TPS. Left Ctrl switches the view, hold Alt for the cursor.");
\t\t{ bool direct = settings_int("nova_normal_camera", 0) != 0;
\t\t  if (ui::toggle("nova-camera", &direct)) { settings_set_own("nova_normal_camera", direct ? "1" : "0"); settings_save(); } }
''' + row)
    return set(sites)


def apply_subpage(sources: Path, guest: Path) -> set[str]:
    generated = guest / "game_part43.c"
    include = b'#include "game.h"\n'
    insert(generated, include, include + b'#include "nova_subpage.h"\n')
    for address, function in (("8193d96a", "gate"), ("8193d97c", "action"), ("8193df64", "commit")):
        line = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(generated, line, line + f"\tnova_subpage_{function}(c);\n".encode("ascii"))
    message = b"\tTR(0x8193f6f8u);\n"
    insert(generated, message, message + b"\tnova_subslot_trace(c);\n")
    phase = b"\tTR(0x8192bfb2u);\n"
    insert(generated, phase, phase + b"\tif (nova_subslot_action(c)) goto L_8192c024;\n")
    cancel = b"\tTR(0x8192bed2u);\n"
    insert(generated, cancel, cancel + b"\tnova_subslot_cancel_tick(c);\n\tif (c->stop) return;\n")
    dispatch_cancel = b"\tTR(0x81935a08u);\n"
    insert(generated, dispatch_cancel, dispatch_cancel + b"\tnova_subslot_cancel_native(c);\n")
    for address, release in (("8192c004", 0), ("8192c064", 1)):
        native = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(generated, native, native + f"\tnova_subslot_native(c, {release});\n".encode("ascii"))

    window = sources / "runtime/ui/window.c"
    include = b'#include "overlay.h"\n'
    insert(window, include, include + b'#include "nova_subpage.h"\n')
    anchor = b"/* ---- the Controls page (read-only):"
    insert(window, anchor, b'''void nova_hud_panel_anchor(int tx, int ty, float *x, float *y) {
\ttouch_to_point(tx, ty, x, y);
}

/* The part of the window where the game picture is actually seen, in window points: the
 * letterboxed picture in fit, the window in stretch, the window over the cropped picture in fill.
 * Host HUD elements keep inside it, so a cropped or barred picture never hides them. */
void nova_hud_visible_rect(float *x0, float *y0, float *x1, float *y1) {
\tint w = 0, h = 0; SDL_GetWindowSize(win, &w, &h);
\tfloat sx, sy, sw, sh, dx, dy, dw, dh;
\tpresent_rect((float)w, (float)h, 960.f, 544.f, &sx, &sy, &sw, &sh, &dx, &dy, &dw, &dh);
\t*x0 = dx > 0 ? dx : 0; *y0 = dy > 0 ? dy : 0;
\t*x1 = dx + dw < (float)w ? dx + dw : (float)w; *y1 = dy + dh < (float)h ? dy + dh : (float)h;
}

/* Halfway through each display-test step, a left click on each probe point of Nova's 960x544 canvas,
 * placed where that point is drawn in the window. The click takes the real path (mouse_to_touch,
 * nova_menu_event), which logs whether it arrives on the same canvas point: menu hit areas are
 * canvas rectangles from the game's layout, so this is what keeps them under the cursor in every mode. */
static void nova_display_probe_clicks(void) {
\textern int nova_display_probe(int index, int *x, int *y);
\tint px, py;
\tfor (int i = 0; nova_display_probe(i, &px, &py); ++i) {
\t\tSDL_Event p; SDL_zero(p);
\t\ttouch_to_point(px * 2 + 1, py * 2 + 1, &p.button.x, &p.button.y);
\t\tp.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
\t\tp.button.windowID = SDL_GetWindowID(win);
\t\tp.button.which = NOVA_TEST_PROBE_MOUSE;
\t\tp.button.button = SDL_BUTTON_LEFT;
\t\tp.button.down = true;
\t\tp.button.clicks = (Uint8)i;
\t\tSDL_PushEvent(&p);
\t}
}

/* NOVA_PC_DISPLAY_TEST=<ms>: after that delay, walk the window through shapes and the three picture
 * modes, one step every 400 ms, without saving the mode. The overlay logs the HUD geometry for each;
 * the original size and mode come back at the end. The window stays visible: a hidden one gets no
 * swapchain image, so the overlay would never be built. */
static void nova_display_test_step(void) {
\tstatic const int shapes[][2] = {{1280, 720}, {1920, 1080}, {2560, 1080}, {1280, 548}, {1280, 400},
\t\t{1024, 768}, {1280, 800}, {800, 1000}, {640, 360}};
\tenum { SHAPES = sizeof shapes / sizeof *shapes, STEPS = SHAPES * 3 };
\tstatic int step = -2, w0, h0, mode0;
\tstatic Uint64 next;
\tif (step == STEPS) return;
\tconst char *spec = getenv("NOVA_PC_DISPLAY_TEST");
\tif (!spec) { step = STEPS; return; }
\tconst Uint64 now = SDL_GetTicks();
\tif (step == -2) { next = now + (Uint64)atoi(spec); step = -1; return; }
\tstatic int probed = -1;
\tif (step >= 0 && probed != step && now + 200 >= next) { probed = step; nova_display_probe_clicks(); }
\tif (now < next) return;
\tnext = now + 400;
\tif (step == -1) { SDL_GetWindowSize(win, &w0, &h0); mode0 = aspect_mode; }
\tif (++step == STEPS) {
\t\tSDL_SetWindowSize(win, w0, h0); aspect_mode = mode0;
\t\tfprintf(stderr, "nova-display done steps=%d\\n", STEPS);
\t\t/* the layout needs no guest frames, and a visible window may sit on a first-run card: end the
\t\t * run here the way a confirmed window close does (SDL_EVENT_QUIT would ask for confirmation) */
\t\textern void host_summary(const char *why); extern void gfx_gpu_quit(void);
\t\thost_summary("display test done"); gfx_gpu_quit(); _exit(0);
\t}
\taspect_mode = step % 3;
\tSDL_SetWindowSize(win, shapes[step / 3][0], shapes[step / 3][1]);
}

''' + anchor)
    flags = b"SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY); }"
    insert(window, flags, b'''SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
\t    ((getenv("NOVA_PC_SUBPAGE_KEYS_FRAME") || getenv("NOVA_PC_CAMERA_SWITCH_KEYS_FRAME") ||
\t      getenv("NOVA_PC_SUBSLOT_KEYS") || getenv("NOVA_PC_WORLD_TEST") || getenv("NOVA_PC_MENU_TEST") ||
\t      getenv("NOVA_PC_KEY_FEED")) ? SDL_WINDOW_HIDDEN : 0)); }
'''.rstrip(b"\n"))
    # Beta 3 runs key_script() after finger_script() on the same line: anchor on the poll loop only.
    events = b"\t\twhile (SDL_PollEvent(&e)) {"
    insert(window, events, b"\t\tnova_test_keyboard_window(SDL_GetWindowID(win));\n"
           b"\t\tnova_display_test_step();\n\t\twhile (SDL_PollEvent(&e)) {")
    focus = (b"\t\t\tif (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED)\n"
             b"\t\t\t\tnova_camera_input_boundary();\n")
    context = b"\t\t\tSDL_JoystickID source = pad_event_id(&e);\n"
    insert(window, focus + context, b'''\t\t\tif (e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
\t\t\t\tnova_camera_input_boundary();
\t\t\t\tnova_subpage_invalidate();
\t\t\t}
''' + context)
    overlay_open = b"\t\t\tif (overlay_is_open()) { overlay_process_event(&e); continue; }\n"
    insert(window, overlay_open, b'''\t\t\tif (overlay_is_open()) { nova_subpage_invalidate(); overlay_process_event(&e); continue; }
''')
    dialog = b"\t\t\tif (overlay_dialog_active()) {\n\t\t\t\tif ((e.type == SDL_EVENT_KEY_DOWN"
    insert(window, dialog, b"\t\t\tif (overlay_dialog_active()) {\n\t\t\t\tnova_subpage_invalidate();\n"
           b"\t\t\t\tif ((e.type == SDL_EVENT_KEY_DOWN")
    hotkey = b"\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F12)"
    insert(window, hotkey, b'''\t\t\tif ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
\t\t\t    nova_subpage_keyboard(e.key.scancode, e.type == SDL_EVENT_KEY_DOWN, e.key.repeat)) {
\t\t\t\tif (e.type == SDL_EVENT_KEY_DOWN) { kbm_used(); kbm_auto = 1; }
\t\t\t\tcontinue;
\t\t\t}
\t\t\tif ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
\t\t\t    nova_subslot_keyboard(e.key.scancode, e.type == SDL_EVENT_KEY_DOWN, e.key.repeat, e.key.mod)) {
\t\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) { kbm_used(); kbm_auto = 1; }
\t\t\t\tcontinue;
\t\t\t}
''' + hotkey)
    marker = b"static void raw_look_toggle(void) {"
    insert(window, marker, b'''void nova_log_mark(void) {
\tstatic int mark;
\textern void gfx_gpu_history_save(int mark);
\t++mark;
\tfprintf(stderr, "user mark %d at frame %llu\\n", mark, (unsigned long long)display_frames());
\tgfx_gpu_history_save(mark);
\tchar message[48];
\tsnprintf(message, sizeof message, "Mark %d at frame %llu", mark, (unsigned long long)display_frames());
\toverlay_toast_titled("Marked in the log", message, 2.0);
}

''' + marker)
    marker_shortcut = b'''\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F5) {   /* a marker in the log: "that just happened" for a bug report (a doubled voice line, a glitch) */
\t\t\t\tstatic int n; n++; extern uint64_t display_frames(void);
\t\t\t\tfprintf(stderr, "user mark %d at frame %llu\\n", n, (unsigned long long)display_frames());
\t\t\t\t{ extern void gfx_gpu_history_save(int mark); gfx_gpu_history_save(n); }   /* and the frames before it (gfx_gpu.c: F5's frame history) */
\t\t\t\tchar b[48]; snprintf(b, sizeof b, "Mark %d at frame %llu", n, (unsigned long long)display_frames()); overlay_toast_titled("Marked in the log", b, 2.0);
\t\t\t}
'''
    insert(window, marker_shortcut,
           b"\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F5) nova_log_mark();\n")

    overlay = sources / "runtime/ui/overlay.cpp"
    declaration = b"void settings_save(void);"
    insert(overlay, declaration, declaration + b'''\nint nova_subpage_binding(void);
int nova_subpage_bind(int scancode);
int nova_subpage_snapshot(int *scancode);
int nova_subpalette_enabled(void);
void nova_log_mark(void);
void nova_hud_panel_anchor(int tx, int ty, float *x, float *y);
void nova_hud_visible_rect(float *x0, float *y0, float *x1, float *y1);''')
    state = b"static std::atomic<bool> g_open, g_want_quit, g_want_capture, g_paused;"
    insert(overlay, state, state + b"\nstatic bool g_nova_page_rebind;")
    closing = b"void overlay_close(void) {   /* closing the menu resumes: a Game > Pause doesn't outlive it */\n"
    insert(overlay, closing, closing + b"\tg_nova_page_rebind = false;\n")
    event = b"\tif (g_rebind >= 0 && event->type == SDL_EVENT_KEY_DOWN"
    insert(overlay, event, b'''\tif (event->type == SDL_EVENT_WINDOW_FOCUS_LOST) g_nova_page_rebind = false;
\tif (g_nova_page_rebind && event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat) {
\t\tif (nova_subpage_bind(event->key.scancode)) g_nova_page_rebind = false;
\t\treturn;
\t}
''' + event)
    row = b'\t\tui::row("Mouse sensitivity");\n'
    insert(overlay, row, b'''\t\tui::row("Nova subpalette (preview)", "1-5 and F1-F5 select slots on the active page.");
\t\t{ bool submenu = settings_int("nova_subpage_preview", 0) != 0;
\t\t  if (ui::toggle("nova-subpage", &submenu)) { settings_set_own("nova_subpage_preview", submenu ? "1" : "0"); settings_save(); } }
\t\tui::row("Next subpalette page");
\t\t{ const char *label = g_nova_page_rebind ? "Press a key" : SDL_GetScancodeName((SDL_Scancode)nova_subpage_binding());
\t\t  if (ImGui::Button(label)) { g_nova_page_rebind = true; g_rebind = -1; } }
''' + row)
    performance = b'\tui::row("Frame rate now");\n'
    insert(overlay, performance, b'''\tui::row("Diagnostic log");
\tif (ImGui::Button("Add mark")) nova_log_mark();
''' + performance)
    shortcuts = b'static void shortcuts_row(int i, const char **a, const char **k, const char **p) { *a = g_shortcuts[i][0]; *k = g_shortcuts[i][1]; *p = g_shortcuts[i][2]; }'
    insert(overlay, shortcuts, b'''static void shortcuts_row(int i, const char **a, const char **k, const char **p) {
\t*a = g_shortcuts[i][0]; *k = g_shortcuts[i][1]; *p = g_shortcuts[i][2];
\tif (nova_subpalette_enabled()) {
\t\tif (i == 2 || i == 6) *k = "F10: Performance";
\t\tif (i == 3) *k = "F10: Video";
\t}
}''')
    insert(overlay, b" (F4 compares it live).", b".")
    insert(overlay, b" F1 cycles them.", b"")
    for key in (b"F1", b"F2"):
        shortcut = b'ImGui::MenuItem("Cycle", "' + key + b'")'
        insert(overlay, shortcut,
               b'ImGui::MenuItem("Cycle", nova_subpalette_enabled() ? nullptr : "' + key + b'")')
    draw = b"static void build_marks(void) {\n"
    insert(overlay, draw, b'#include "nova_subpage_hud.inc"\n\n' + draw + b"\tdraw_nova_subpage_hint();\n")
    forced = b"\tif (!strcmp(ui, \"quit\"))"
    insert(overlay, forced, b'''\tif (!strcmp(ui, "nova-page")) {
\t\tfor (int i = 0; i < 3; i++) forced_frame(device, target, w, h, i == 2, draw_nova_subpage_hint);
\t\treturn;
\t}
''' + forced)
    display = sources / "runtime/gfx/display.c"
    frames = b"static uint64_t t0, frames;"
    insert(display, frames, b"static uint64_t t0;\nstatic _Atomic uint64_t frames;")
    return {generated.name}


def apply_world(sources: Path, guest: Path) -> set[str]:
    sites = {
        "game_part15.c": (("8135ac44", "radar"),),
        "game_part43.c": (("81947c10", "tick"), ("81947c58", "begin_equip"),
                          ("819476c4", "confirm_equip"), ("819476d6", "equip_index")),
        "game_part49.c": (("81a7756c", "pause_boundary"),),
        "game_part52.c": (("81b181aa", "network_boundary"),),
    }
    include = b'#include "game.h"\n'
    for name, hooks in sites.items():
        source = guest / name
        insert(source, include, include + b'#include "nova_world.h"\n')
        for address, function in hooks:
            site = f"\tTR(0x{address}u);\n".encode("ascii")
            hook = f"\tnova_world_{function}(c);\n".encode("ascii")
            if function == "tick":
                hook += b"\tif (c->stop) return;\n"
            insert(source, site, site + hook)

    title = guest / "game_part30.c"
    insert(title, include, include + b'#include "nova_menu.h"\n')
    tick = b"\tTR(0x81682ef6u);\n"
    insert(title, tick, tick + b"\tnova_title_tick(c);\n\tif (c->stop) return;\n")
    route = b"\tTR(0x8165ca98u);\n"
    insert(title, route, route + b"\tnova_menu_route(c);\n")

    tutorial = guest / "game_part22.c"
    insert(tutorial, include, include + b'#include "nova_menu.h"\n')
    ready = b"\tTR(0x814ba1e4u);\n"
    insert(tutorial, ready, ready + b"\tnova_tutorial_ready(c);\n")
    for action, address in enumerate(("814ba200", "814ba216", "814ba22a"), 1):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(tutorial, site, site + f"\tnova_tutorial_action(c, {action}u);\n".encode("ascii"))
    result = b"\tTR(0x814b5b72u);\n"
    insert(tutorial, result, result + b"\tnova_result_advance(c);\n")
    scene_input = guest / "game_part27.c"
    insert(scene_input, include, include + b'#include "nova_menu.h"\n')
    # 815e6d9c: r6 is the scene widget about to receive vtable+0x28(widget, r7 input).
    widget = b"\tTR(0x815e6d9cu);\n"
    # A list the PC adapter has just focused skips the call as if it declined the input.
    insert(scene_input, widget, widget + b"\tif (nova_menu_widget_input(c)) goto L_815e6da6;\n")
    ui_list = guest / "game_part28.c"
    insert(ui_list, include, include + b'#include "nova_menu.h"\n')
    # 815f2710 (list vtable +0x08, r0 the list) runs every frame: a list that takes input joins there.
    for address, hook in (("815f3628", "nova_list_shown(c);"),
                          ("815f2710", "nova_list_tick(c);"),
                          ("815f1adc", "nova_menu_settings_close(c);")):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(ui_list, site, site + f"\t{hook}\n".encode("ascii"))

    # The message windows (base vtable 0x824088e8, the gate's Yes/No 0x82408970 among them): 81650520
    # follows the vtable store in the base constructor (r4 the window), 81650684 the one in the base
    # destructor that every subclass destructor reaches (r6 the window).
    windows = guest / "game_part29.c"
    insert(windows, include, include + b'#include "nova_menu.h"\n')
    for address, hook in (("81650520", "nova_prompt_created(c->r[4]);"),
                          ("81650684", "nova_prompt_destroyed(c->r[6]);")):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(windows, site, site + f"\t{hook}\n".encode("ascii"))
    # 8180d696 (r0 an event script runner, once a frame) arms the key WaitKey and SkipKey wait for and
    # takes it from the runner's input bits: the PC adapter answers there when the game waits for the player.
    events = guest / "game_part38.c"
    insert(events, include, include + b'#include "nova_menu.h"\n')
    key_wait = b"\tTR(0x8180d696u);\n"
    insert(events, key_wait, key_wait + b"\tnova_event_key(c);\n")

    menu = guest / "game_part43.c"
    insert(menu, include, include + b'#include "nova_menu.h"\n')
    for address, hook in (
            ("8193a502", "nova_menu_tick(c);"),
            ("81938c54", "nova_menu_initial_selection(c);"),
            ("81938916", "if (nova_menu_seek_row(c)) goto L_81938948;"),
            ("8193898e", "nova_menu_row(c);"),
            ("81938a6e", "if (nova_menu_tab(c)) goto L_81938a90;"),
            ("8193912a", "nova_menu_confirm(c);"),
            # 8194b36e updates the command help bar (r0) once a frame; after its push, r0 is unchanged.
            ("8194b372", "nova_command_help(c);")):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(menu, site, site + f"\t{hook}\n".encode("ascii"))

    player = guest / "game_part40.c"
    insert(player, include, include + b'#include "nova_player.h"\n')
    tick = b"\tTR(0x81896392u);\n"
    insert(player, tick, tick + b"\tnova_player_tick(c);\n\tif (c->stop) return;\n")
    dodge_check = b"\tTR(0x81896ce6u);\n"
    insert(player, dodge_check, dodge_check + b"\tnova_player_dodge_check(c);\n")
    for address, hook in (
            ("818939e2", "nova_player_trace_sample(c);"),
            ("81894e0a", "nova_player_attack_side(c);"),
            ("81894e0e", "nova_player_clear_attack_side();")):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(player, site, site + f"\t{hook}\n".encode("ascii"))
    palette = guest / "game_part42.c"
    insert(palette, include, include + b'#include "nova_player.h"\n#include "nova_menu.h"\n#include "nova_vita_hud.h"\n')
    # 8191a9ae creates a layout part by name, 81916db0 is a part's SetVisible(r0 part, r1 visible)
    # and 81917caa its destructor. The stock palettes are recognised by their first SetVisible
    # call sites, whose bytes the manifest pins (weapon_palette_first_hide, sub_palette_first_hide).
    for address, hook in (("8191a9ae", "nova_vita_hud_create(c);"), ("81916db0", "nova_vita_hud_visible(c);"),
                          ("81917caa", "nova_vita_hud_destroyed(c);")):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(palette, site, site + f"\t{hook}\n".encode("ascii"))
    story = b"\tTR(0x8191552eu);\n"
    insert(palette, story, story + b"\tnova_dialogue_tick(c);\n")
    dialogue = b"\tTR(0x8191576eu);\n"
    insert(palette, dialogue, dialogue + b"\tnova_dialogue_advance(c);\n")
    for address, reg in (("818f60fe", 1), ("818f62ae", 2)):
        site = f"\tTR(0x{address}u);\n".encode("ascii")
        insert(palette, site, site + f"\tnova_player_palette_side(c, {reg}u);\n".encode("ascii"))

    window = sources / "runtime/ui/window.c"
    include = b'#include "overlay.h"\n'
    insert(window, include, include + b'#include "nova_world.h"\n#include "nova_actions.h"\n#include "nova_menu.h"\n'
           b'extern int overlay_nova_hud_mouse(float x, float y, int down);\n')
    pump = b"\t\tnova_test_keyboard_window(SDL_GetWindowID(win));\n"
    insert(window, pump, pump + b'''\t\t{ extern void nova_world_test_window(SDL_WindowID window);
\t\t  extern void nova_menu_test_window(SDL_WindowID window);
\t\t  nova_world_test_window(SDL_GetWindowID(win)); nova_menu_test_window(SDL_GetWindowID(win)); }
''')
    route = b"\t\t\tSDL_JoystickID source = pad_event_id(&e);\n"
    insert(window, route, b'''\t\t\tnova_latin_key(&e);
\t\t\tif (nova_world_event(&e)) {
\t\t\t\tif (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { kbm_used(); kbm_auto = 1; }
\t\t\t\tif (e.type == SDL_EVENT_KEY_UP) {
\t\t\t\t\tnova_actions_event(&e, rel_on);
\t\t\t\t\tint i = kb_find(e.key.key);
\t\t\t\t\tif (i >= 0 && kb_binds[i].held) { kb_binds[i].held = 0; buttons &= ~kb_binds[i].bit; }
\t\t\t\t}
\t\t\t\tcontinue;
\t\t\t}
''' + route)
    focus = b"\t\t\t\tnova_subpage_invalidate();\n\t\t\t}\n"
    insert(window, focus, b"\t\t\t\tnova_subpage_invalidate();\n\t\t\t\tnova_actions_reset();\n\t\t\t}\n")
    context = b"\t\tconst int input_captured = overlay_is_open() || overlay_dialog_active();\n"
    insert(window, context, b"\t\tnova_actions_context();\n" + context)
    capture = b" && !(SDL_GetModState() & SDL_KMOD_ALT);"
    insert(window, capture, b" && (!nova_world_enabled() || nova_world_active())" + capture)
    apply_item_slot_keys(window)
    # Mailbox stays (with vsync every scene Nova submits waits out a refresh behind this loop's present:
    # 13-18 FPS), but the self-paced loop presents a new game frame at once and otherwise
    # at most 60 times a second. At the display's 144 it held the renderer's lock for every refresh and
    # Nova fell from 60 to about 33.
    pacing = b"const uint64_t period = (uint64_t)(1e6 / (dm && dm->refresh_rate > 1 ? dm->refresh_rate : 60.0f));"
    insert(window, pacing, b"const uint64_t period = (uint64_t)(1e6 / (dm && dm->refresh_rate > 1 && dm->refresh_rate < 60.0f"
                           b" ? dm->refresh_rate : 60.0f));")
    # A button's release always lets go the touch its press began. A click with no Nova window up (a load, a
    # fade) is the game's touch; the world or a Nova window that comes up before the release takes the release,
    # and the touch stayed held: the game then answered it on a touch screen such as the quest map
    # (clicks out of thin air).
    quit = b"\t\t\tif (e.type == SDL_EVENT_QUIT) { buttons = 0; touch_down = 0; gamepad_touch_release(); continue; }\n"
    insert(window, quit, quit + b"\t\t\tif (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) touch_down = 0;\n"
                       b"\t\t\tif (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT) mouse_rear_down = 0;\n")
    users =b"\t\t\tif (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.key == SDLK_F12)"
    insert(window, users, b'''\t\t\t{
\t\t\t\tint x = -2, y = -2;
\t\t\t\tif (e.type == SDL_EVENT_MOUSE_MOTION) mouse_to_touch(e.motion.x, e.motion.y, 0, &x, &y);
\t\t\t\tif (e.type == SDL_EVENT_MOUSE_WHEEL) mouse_to_touch(e.wheel.mouse_x, e.wheel.mouse_y, 0, &x, &y);
\t\t\t\tif (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP)
\t\t\t\t\tmouse_to_touch(e.button.x, e.button.y, 0, &x, &y);
\t\t\t\tif (nova_menu_event(&e, x, y)) {
\t\t\t\t\tif (e.type != SDL_EVENT_KEY_UP && e.type != SDL_EVENT_MOUSE_BUTTON_UP) { kbm_used(); kbm_auto = 1; }
\t\t\t\t\tcontinue;
\t\t\t\t}
\t\t\t}
\t\t\tif ((e.type == SDL_EVENT_MOUSE_BUTTON_UP || (!rel_on && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN)) &&
\t\t\t    e.button.button == SDL_BUTTON_LEFT && overlay_nova_hud_mouse(e.button.x, e.button.y, e.button.down))
\t\t\t\tcontinue;
\t\t\tif (nova_camera_world_event(&e)) {
\t\t\t\tif (e.type != SDL_EVENT_KEY_UP) { kbm_used(); kbm_auto = 1; }
\t\t\t\tcontinue;
\t\t\t}
\t\t\tconst int test_capture = (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
\t\t\t    e.button.which == NOVA_TEST_CAPTURE_MOUSE && (getenv("NOVA_PC_MENU_TEST") || getenv("NOVA_PC_KEY_FEED"));
\t\t\tif (nova_actions_event(&e, rel_on || test_capture)) {
\t\t\t\tif (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { kbm_used(); kbm_auto = 1; }
\t\t\t\tcontinue;
\t\t\t}
\t\t\t/* PC profile: a button no layer took is not Recomp's touch panel. The rear one drew its frame and
\t\t\t * marker over the picture and could act like the front. A front touch from a click in a load or a
\t\t\t * fade was kept by the game and done once the next screen came up (clicks
\t\t\t * during the quest gate's load landed on its map) -- the mouse works through the Nova layers only */
\t\t\t/* -- except a left press nova_menu_event left to the game's touch: a shown part of a screen that takes
\t\t\t * input now and that no adapter covers (nova_menu.c, scene_touch_targets) */
\t\t\tif (nova_world_enabled() && !rel_on && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
\t\t\t    (e.button.button == SDL_BUTTON_RIGHT || e.button.button == SDL_BUTTON_LEFT) && e.button.which != SDL_TOUCH_MOUSEID &&
\t\t\t    !(e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT && nova_menu_touch_pass(&e))) {
\t\t\t\tif (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { kbm_used(); kbm_auto = 1; }
\t\t\t\tif (e.button.button == SDL_BUTTON_RIGHT) mouse_rear_down = 0; else touch_down = 0;
\t\t\t\tcontinue;
\t\t\t}
''' + users)

    display = sources / "runtime/gfx/display.c"
    top = b'#include "settings.h"\n'
    insert(display, top, top + b'#include "nova_actions.h"\n#include "nova_menu.h"\n')
    playback = b"\t\tint played = play_loaded && play_ctrl(&b, st);\n"
    insert(display, playback, b'''\t\tstatic uint64_t replay_until;
\t\tstatic int replay_handoff;
\t\tif (!replay_handoff) {
\t\t\tconst char *value = getenv("NOVA_PC_REPLAY_UNTIL");
\t\t\treplay_until = value ? strtoull(value, NULL, 10) : UINT64_MAX;
\t\t\treplay_handoff = 1;
\t\t}
\t\tint played = play_loaded && frames <= replay_until && play_ctrl(&b, st);
''')
    pad = b"\t\tif (!played) (pad2 ? window_input_pad2 : window_input)(&b, st);\n"
    insert(display, pad, pad + b"\t\tnova_actions_pad(&b, st, pad2);\n\t\tnova_menu_pad(&b);\n")

    overlay = sources / "runtime/ui/overlay.cpp"
    include = b"#include <atomic>\n"
    insert(overlay, include, include + b'#include <algorithm>\n#include <string>\n#include <unordered_map>\n#include <vector>\n'
           b'#include "nova_world.h"\n#include "nova_actions.h"\n')
    pause = b"static void apply_pause(void) { display_set_paused(g_open || g_paused); }"
    insert(overlay, pause, b'''static std::mutex pause_guard;
static std::atomic<bool> g_nova_wheel_pause;

static void update_pause_clock(void) { display_set_paused(g_open || g_paused || g_nova_wheel_pause); }
static void apply_pause(void) {
\tstd::lock_guard<std::mutex> lock(pause_guard);
\tupdate_pause_clock();
}

extern "C" int overlay_nova_wheel_pause(int on) {
\tstd::lock_guard<std::mutex> lock(pause_guard);
\tif (on && (!g_ctx || g_open || g_paused || overlay_dialog_active())) return 0;
\tg_nova_wheel_pause = on != 0;
\tupdate_pause_clock();
\treturn 1;
}''')
    paused = b"int overlay_game_paused(void) { return g_ctx && (g_open || g_paused); }"
    insert(overlay, paused, b"int overlay_game_paused(void) { return g_ctx && (g_open || g_paused || g_nova_wheel_pause); }")
    opening = b"intro_end(); g_open = true; apply_pause();"
    insert(overlay, opening, opening + b" nova_world_cancel(); nova_actions_reset();")
    declaration = b'#include "nova_actions.h"\n'
    insert(overlay, declaration, declaration + b'#include "nova_subpage.h"\n')
    rebind = b"static bool g_nova_page_rebind;"
    insert(overlay, rebind, rebind + b"\nstatic int g_nova_action_rebind = -1, g_nova_rebind_alternate = 0, g_nova_binding_conflict = 0;")
    end_rebind = b"\tg_nova_page_rebind = false;\n"
    insert(overlay, end_rebind, end_rebind + b"\tg_nova_action_rebind = -1; g_nova_binding_conflict = 0;\n")
    bind_event = b"\tif (g_nova_page_rebind && event->type == SDL_EVENT_KEY_DOWN"
    insert(overlay, bind_event, b'''\tif (event->type == SDL_EVENT_WINDOW_FOCUS_LOST) g_nova_action_rebind = -1;
\tif (g_nova_action_rebind >= 0 && event->type == SDL_EVENT_KEY_DOWN && !event->key.repeat) {
\t\tconst int result = nova_action_bind(g_nova_action_rebind, g_nova_rebind_alternate, event->key.scancode);
\t\tif (result > 0) { g_nova_action_rebind = -1; g_nova_binding_conflict = 0; }
\t\telse g_nova_binding_conflict = result;
\t\treturn;
\t}
''' + bind_event)
    page_rebind = b"if (ImGui::Button(label)) { g_nova_page_rebind = true; g_rebind = -1; }"
    insert(overlay, page_rebind,
           b"if (ImGui::Button(label)) { g_nova_page_rebind = true; g_nova_action_rebind = -1; g_rebind = -1; }")
    row = b'\t\tui::row("Nova direct camera (preview)",'
    insert(overlay, row, b'''\t\tui::row("Nova PC profile (preview)", "Keyboard and mouse controls for combat, palettes and the weapon wheel.");
\t\t{ bool enabled = nova_world_enabled() != 0;
\t\t  if (ui::toggle("nova-profile", &enabled)) { settings_set_own("nova_pc_profile", enabled ? "1" : "0"); settings_save(); } }
\t\tif (nova_world_enabled()) {
\t\t\tui::row("Keep the weapon wheel open", "Press the wheel binding again to cancel. Confirm with Enter or a click.");
\t\t\tbool toggle = settings_int("nova_wheel_toggle", 0) != 0;
\t\t\tif (ui::toggle("nova-wheel-toggle", &toggle)) { settings_set_own("nova_wheel_toggle", toggle ? "1" : "0"); settings_save(); }
\t\t\tui::row("Combat HUD size", "Scale the controls and palette cells.");
\t\t\tint scale = settings_int("nova_hud_scale", 100);
\t\t\tif (ImGui::SliderInt("##nova_hud_scale", &scale, 75, 150, "%d%%")) {
\t\t\t\tchar value[16];
\t\t\t\tstd::snprintf(value, sizeof value, "%d", scale);
\t\t\t\tsettings_set_own("nova_hud_scale", value);
\t\t\t}
\t\t\tif (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
\t\t\tstatic const struct { const char *key, *label; } gain_options[] = {
\t\t\t\t{"nova_yaw_gain", "Horizontal mouse sensitivity"}, {"nova_pitch_gain", "Vertical mouse sensitivity"},
\t\t\t\t{"nova_normal_gain", "Normal view sensitivity"}, {"nova_tps_gain", "TPS sensitivity"}
\t\t\t};
\t\t\tfor (const auto &option : gain_options) {
\t\t\t\tui::row(option.label);
\t\t\t\tImGui::PushID(option.key);
\t\t\t\tint gain = settings_int(option.key, 100);
\t\t\t\tif (ImGui::SliderInt("##gain", &gain, 25, 400, "%d%%")) {
\t\t\t\t\tchar value[16];
\t\t\t\t\tstd::snprintf(value, sizeof value, "%d", gain);
\t\t\t\t\tsettings_set_own(option.key, value);
\t\t\t\t}
\t\t\t\tif (ImGui::IsItemDeactivatedAfterEdit()) settings_save();
\t\t\t\tImGui::PopID();
\t\t\t}
\t\t\tui::row("Invert Nova mouse axes");
\t\t\tbool invert_x = settings_int("nova_invert_x", 0) != 0;
\t\t\tbool invert_y = settings_int("nova_invert_y", settings_int("mouse_invert", 0)) != 0;
\t\t\tif (ImGui::Checkbox("Horizontal##nova_invert_x", &invert_x)) {
\t\t\t\tsettings_set_own("nova_invert_x", invert_x ? "1" : "0"); settings_save();
\t\t\t}
\t\t\tImGui::SameLine();
\t\t\tif (ImGui::Checkbox("Vertical##nova_invert_y", &invert_y)) {
\t\t\t\tsettings_set_own("nova_invert_y", invert_y ? "1" : "0"); settings_save();
\t\t\t}
\t\t\tui::row("Nova profile defaults");
\t\t\tif (ImGui::Button("Restore Nova defaults")) ImGui::OpenPopup("Restore Nova controls?");
\t\t\tif (ImGui::BeginPopupModal("Restore Nova controls?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
\t\t\t\tif (ui::primary_button("Restore defaults")) {
\t\t\t\t\tnova_profile_reset();
\t\t\t\t\tg_nova_action_rebind = -1; g_nova_binding_conflict = 0; g_nova_page_rebind = false;
\t\t\t\t\tImGui::CloseCurrentPopup();
\t\t\t\t}
\t\t\t\tImGui::SameLine();
\t\t\t\tif (ImGui::Button("Keep settings")) ImGui::CloseCurrentPopup();
\t\t\t\tImGui::EndPopup();
\t\t\t}
\t\t\tui::row("Nova profile file");
\t\t\tstatic char profile_path[512] = "nova-controls.ini";
\t\t\tstatic const char *profile_status;
\t\t\tif (ImGui::InputText("##nova_profile_path", profile_path, sizeof profile_path)) profile_status = nullptr;
\t\t\tif (ImGui::Button("Import##nova_profile")) {
\t\t\t\tif (nova_profile_import(profile_path)) {
\t\t\t\t\tg_nova_action_rebind = -1; g_nova_binding_conflict = 0; g_nova_page_rebind = false;
\t\t\t\t\tprofile_status = "Profile imported.";
\t\t\t\t} else profile_status = "Choose a valid Nova controls file.";
\t\t\t}
\t\t\tImGui::SameLine();
\t\t\tif (ImGui::Button("Export##nova_profile"))
\t\t\t\tprofile_status = nova_profile_export(profile_path) ? "Profile exported." : "Select a writable path with a new filename.";
\t\t\tif (profile_status) ImGui::TextWrapped("%s", profile_status);
\t\t}
\t\tif (nova_world_enabled()) for (int action = 0; action < NOVA_ACTION_COUNT; ++action) {
\t\t\tui::row(nova_action_label(action));
\t\t\tImGui::PushID(action);
\t\t\tfor (int alternate = 0; alternate < 2; ++alternate) {
\t\t\t\tif (alternate) ImGui::SameLine();
\t\t\t\tImGui::PushID(alternate);
\t\t\t\tconst bool editing = g_nova_action_rebind == action && g_nova_rebind_alternate == alternate;
\t\t\t\tconst char *label = editing ? "Press a key" : alternate ? nova_alternate_key(action) : nova_action_key(action);
\t\t\t\tif (ImGui::Button(label)) {
\t\t\t\t\tg_nova_action_rebind = action; g_nova_rebind_alternate = alternate;
\t\t\t\t\tg_nova_binding_conflict = 0; g_nova_page_rebind = false; g_rebind = -1;
\t\t\t\t}
\t\t\t\tif (ImGui::IsItemHovered()) ImGui::SetTooltip("%s binding", alternate ? "Alternate" : "Primary");
\t\t\t\tImGui::PopID();
\t\t\t}
\t\t\tif (g_nova_action_rebind == action && g_nova_binding_conflict < 0) {
\t\t\t\tconst int conflict = -g_nova_binding_conflict - 1;
\t\t\t\tconst int other = conflict / 2, other_alternate = conflict % 2;
\t\t\t\tImGui::TextWrapped("%s is assigned to %s", other_alternate ? nova_alternate_key(other) : nova_action_key(other),
\t\t\t\t                   nova_action_label(other));
\t\t\t\tif (ImGui::Button("Swap bindings") && nova_action_swap(action, g_nova_rebind_alternate, other, other_alternate)) {
\t\t\t\t\tg_nova_action_rebind = -1; g_nova_binding_conflict = 0;
\t\t\t\t}
\t\t\t}
\t\t\tif (g_nova_action_rebind == action) {
\t\t\t\tif (ImGui::Button("Clear binding") && nova_action_bind(action, g_nova_rebind_alternate, SDL_SCANCODE_UNKNOWN) > 0) {
\t\t\t\t\tg_nova_action_rebind = -1; g_nova_binding_conflict = 0;
\t\t\t\t}
\t\t\t\tImGui::SameLine();
\t\t\t\tif (ImGui::Button("Cancel")) { g_nova_action_rebind = -1; g_nova_binding_conflict = 0; }
\t\t\t}
\t\t\tImGui::PopID();
\t\t}
''' + row)
    draw = b"static void build_marks(void) {\n\tdraw_nova_subpage_hint();\n"
    insert(overlay, draw, b'''#include "nova_hud_assets.inc"
#include "nova_wheel_hud.inc"
#include "nova_pc_hud.inc"

static void build_marks(void) {
\tif (nova_world_enabled()) {
\t\tdraw_nova_pc_hud();
\t\tdraw_nova_tutorial_keys();
\t\tdraw_nova_result_command();
\t\tdraw_nova_palette_keys();
\t} else draw_nova_subpage_hint();
\tdraw_nova_weapon_wheel();
\tnova_hud_geometry_log();
''')
    # The ring cursor replaces the arrow once the ImGui backend has picked the OS cursor for this frame.
    backend = b"\t\tImGui_ImplSDL3_NewFrame();\n"
    insert(overlay, backend, backend + b"\t\tnova_ring_cursor_apply();\n")
    force = b'\tif (!strcmp(ui, "nova-page"))'
    insert(overlay, force, b'''\tif (!strcmp(ui, "nova-pc")) {
\t\tfor (int i = 0; i < 3; i++) forced_frame(device, target, w, h, i == 2, draw_nova_pc_hud);
\t\treturn;
\t}
''' + force)
    # A movie plays while the game holds a video decoder: the opening and the logos skip with SELECT, which
    # the PC profile then also presses for Esc, Enter and the left button (nova_actions.c).
    video = sources / "runtime/media/video.c"
    create = b"static void h_avcdec_create(Cpu *c) {"
    insert(video, create, b"void nova_movie_decoder(int change);\n" + create)
    insert(video, b"\td->used = 1;\n", b"\td->used = 1;\n\tnova_movie_decoder(1);\n")
    deleted = b'\tif (video_log()) fprintf(stderr, "video: decoder %d deleted after'
    insert(video, deleted, b"\tnova_movie_decoder(-1);\n" + deleted)
    return set(sites) | {title.name, player.name, tutorial.name, palette.name, ui_list.name, scene_input.name,
                        windows.name, events.name}


def apply_key_icons(sources: Path) -> None:
    # Beta 3 redraws the menus' button pictures for an Xbox controller (buttons.c). While the keyboard and
    # mouse lead in the PC profile, a third set draws the keys that press those buttons (nova_key_icons.c).
    # Its state carries a digest of the labels, so a rebound key draws the atlas again.
    buttons = sources / f"packs/{TITLE}/buttons.c"
    declaration = b"int window_kbm_active(void);\n"
    insert(buttons, declaration, declaration +
           b"int nova_key_icons_wanted(void);\nint nova_key_icon(float (*px)[4], int w, int h, int kind, int menu);\n")
    family = b"(window_kbm_active() ? 0 : window_pad_family() == 1);"
    insert(buttons, family, b"(window_kbm_active() ? (nova_key_icons_wanted() ? 2 : 0) : window_pad_family() == 1);")
    state = b"\treturn fam * 2 + swap;\n"
    insert(buttons, state, b"\treturn fam * 2 + swap + (fam == 2 ? 8 * nova_key_icons_wanted() : 0);\n")
    split = b"\tconst int fam = state / 2, swap = state & 1;\n"
    insert(buttons, split, b"\tconst int fam = state >= 4 ? 2 : state / 2, swap = state & 1;\n")
    # The SELECT pill below the START one's twin (read off the atlas, alpha > 100: 308,457-367,477) is a
    # picture of the keyboard set only (kind KIND_N): the Xbox set has no glyph for it and keeps the game's.
    # The menus' small L/R tabs, also keyboard-only (KIND_N + 1..4: L, R, L lit, R lit): the Items category
    # strip's ends (12x20, the cyan pair at 336/350, the dark pair at 364/378) and the 24x14 pairs at y 451.
    sticks = b"\t{3, 396, 40, 21, STICK_L3, 1}, {3, 422, 40, 21, STICK_R3, 1},\n"
    insert(buttons, sticks, sticks + b"\t{307, 456, 62, 23, KIND_N, 1},\n"
           b"\t{336, 280, 12, 20, KIND_N + 3, 1}, {350, 280, 12, 20, KIND_N + 4, 1},"
           b" {364, 280, 12, 20, KIND_N + 1, 1}, {378, 280, 12, 20, KIND_N + 2, 1},\n"
           b"\t{523, 451, 24, 14, KIND_N + 1, 1}, {548, 451, 24, 14, KIND_N + 2, 1},"
           b" {574, 451, 24, 14, KIND_N + 1, 1}, {599, 451, 24, 14, KIND_N + 2, 1},\n")
    draw = b"\t\tif (fam == 1 && ic->w <= 64 && ic->h <= 64) {\n\t\t\tdraw_xbox(pic, ic->w, ic->h, kind, bump);\n"
    insert(buttons, draw, b"\t\tif (ic->w <= 64 && ic->h <= 64 && ((fam == 1 && kind < KIND_N) || (fam == 2 && nova_key_icon(pic, ic->w, ic->h, kind, ic->menu)))) {\n"
                          b"\t\t\tif (fam == 1) draw_xbox(pic, ic->w, ic->h, kind, bump);\n")


def apply_window_shots(sources: Path) -> None:
    # RECOMP_SHOT reads the game's frame from guest memory, without the overlay. A development run with
    # NOVA_PC_WINDOW_SHOTS=FROM:EVERY:LAST[:MS] (run_control --env) draws the window's picture into a texture of
    # its own instead of the swapchain -- the frame in its display mode, the PC HUD and hints, the touch
    # marks -- shows it, and at those guest frames saves it as win_<frame>.ppm in the run folder. With MS it
    # saves one picture every MS milliseconds between frames FROM and LAST instead, named by the milliseconds
    # since the first (the weapon wheel pauses the game: its frames stand still). Unset,
    # the loop draws to the swapchain as before.
    window = sources / "runtime/ui/window.c"
    present = b"void window_present(uint32_t base, uint32_t w, uint32_t h, uint32_t pitch) {\n"
    insert(window, present, b'''static long nova_shot_from = -2, nova_shot_every, nova_shot_last, nova_shot_next, nova_shot_pending = -1, nova_shot_ms;
static Uint64 nova_shot_t0, nova_shot_due;
static SDL_GPUTexture *nova_shot_tex;
static SDL_GPUTransferBuffer *nova_shot_down;
static uint32_t nova_shot_w, nova_shot_h;
static SDL_GPUTextureFormat nova_shot_format;

static SDL_GPUTexture *nova_shot_target(SDL_GPUTexture *swap, uint32_t *ww, uint32_t *wh, SDL_GPUTextureFormat format) {
\tif (nova_shot_from == -2) {
\t\tconst char *e = getenv("NOVA_PC_WINDOW_SHOTS");
\t\tif (!e || sscanf(e, "%ld:%ld:%ld:%ld", &nova_shot_from, &nova_shot_every, &nova_shot_last, &nova_shot_ms) < 3 ||
\t\t    nova_shot_from < 0 || nova_shot_every <= 0)
\t\t\tnova_shot_from = -1;
\t\tnova_shot_next = nova_shot_from;
\t}
\tif (nova_shot_from < 0)
\t\treturn swap;
\tif (!swap || !*ww || !*wh) {  // a hidden window has no swapchain texture: draw at its pixel size
\t\tint pw = 0, ph = 0;
\t\tSDL_GetWindowSizeInPixels(win, &pw, &ph);
\t\tif (pw <= 0 || ph <= 0)
\t\t\treturn swap;
\t\t*ww = (uint32_t)pw; *wh = (uint32_t)ph;
\t}
\tconst uint32_t w = *ww, h = *wh;
\tif (!nova_shot_tex || nova_shot_w != w || nova_shot_h != h || nova_shot_format != format) {
\t\tif (nova_shot_tex) SDL_ReleaseGPUTexture(gpu, nova_shot_tex);
\t\tif (nova_shot_down) SDL_ReleaseGPUTransferBuffer(gpu, nova_shot_down);
\t\tSDL_GPUTextureCreateInfo ci = { .type = SDL_GPU_TEXTURETYPE_2D, .format = format,
\t\t\t.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
\t\t\t.width = w, .height = h, .layer_count_or_depth = 1, .num_levels = 1, .sample_count = SDL_GPU_SAMPLECOUNT_1 };
\t\tSDL_GPUTransferBufferCreateInfo di = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = 4u * w * h };
\t\tnova_shot_tex = SDL_CreateGPUTexture(gpu, &ci);
\t\tnova_shot_down = SDL_CreateGPUTransferBuffer(gpu, &di);
\t\tnova_shot_w = w; nova_shot_h = h; nova_shot_format = format;
\t\tif (!nova_shot_tex || !nova_shot_down) {
\t\t\tfprintf(stderr, "nova-shot: no texture for %ux%u\\n", w, h);
\t\t\tnova_shot_from = -1;
\t\t\treturn swap;
\t\t}
\t}
\treturn nova_shot_tex;
}

static void nova_shot_finish(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *target, SDL_GPUTexture *swap) {
\tif (target == swap)
\t\treturn;
\tif (swap) {
\t\t\tSDL_GPUBlitInfo blit = { .source = { .texture = target, .w = nova_shot_w, .h = nova_shot_h },
\t\t\t.destination = { .texture = swap, .w = nova_shot_w, .h = nova_shot_h },
\t\t\t.load_op = SDL_GPU_LOADOP_DONT_CARE, .filter = SDL_GPU_FILTER_NEAREST };
\t\tSDL_BlitGPUTexture(cmd, &blit);
\t}
\textern uint64_t display_frames(void);
\tconst long frame = (long)display_frames();
\tlong name = frame;
\tif (nova_shot_ms > 0) {
\t\tconst Uint64 now = SDL_GetTicks();
\t\tif (nova_shot_pending >= 0 || frame < nova_shot_from || frame > nova_shot_last || now < nova_shot_due)
\t\t\treturn;
\t\tif (!nova_shot_t0)
\t\t\tnova_shot_t0 = now;
\t\tnova_shot_due = now + (Uint64)nova_shot_ms;
\t\tname = (long)(now - nova_shot_t0);
\t} else if (nova_shot_pending >= 0 || frame < nova_shot_next || nova_shot_next > nova_shot_last)
\t\treturn;
\tSDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
\tSDL_GPUTextureRegion src = { .texture = target, .w = nova_shot_w, .h = nova_shot_h, .d = 1 };
\tSDL_GPUTextureTransferInfo dst = { .transfer_buffer = nova_shot_down, .pixels_per_row = nova_shot_w, .rows_per_layer = nova_shot_h };
\tSDL_DownloadFromGPUTexture(cp, &src, &dst);
\tSDL_EndGPUCopyPass(cp);
\tnova_shot_pending = name;
\twhile (nova_shot_next <= frame)
\t\tnova_shot_next += nova_shot_every;
}

static void nova_shot_write(SDL_GPUFence *fence) {
\tif (nova_shot_pending < 0)
\t\treturn;
\tif (fence)
\t\tSDL_WaitForGPUFences(gpu, true, &fence, 1);
\tconst uint8_t *px = SDL_MapGPUTransferBuffer(gpu, nova_shot_down, false);
\tchar path[32];
\tsnprintf(path, sizeof path, "win_%05ld.ppm", nova_shot_pending);
\tFILE *f = px ? fopen(path, "wb") : 0;
\tif (f) {
\t\tconst int bgr = nova_shot_format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM ||
\t\t                nova_shot_format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB;
\t\tuint8_t *row = malloc(3u * nova_shot_w);
\t\tfprintf(f, "P6\\n%u %u\\n255\\n", nova_shot_w, nova_shot_h);
\t\tfor (uint32_t y = 0; row && y < nova_shot_h; y++) {
\t\t\tfor (uint32_t x = 0; x < nova_shot_w; x++) {
\t\t\t\tconst uint8_t *p = px + 4u * (y * nova_shot_w + x);
\t\t\t\trow[3 * x] = p[bgr ? 2 : 0]; row[3 * x + 1] = p[1]; row[3 * x + 2] = p[bgr ? 0 : 2];
\t\t\t}
\t\t\tfwrite(row, 1, 3u * nova_shot_w, f);
\t\t}
\t\tfree(row);
\t\tfclose(f);
\t\textern uint64_t display_frames(void);
\t\tfprintf(stderr, "nova-shot frame=%llu name=%ld size=%ux%u\\n", (unsigned long long)display_frames(),
\t\t        nova_shot_pending, nova_shot_w, nova_shot_h);
\t}
\tif (px)
\t\tSDL_UnmapGPUTransferBuffer(gpu, nova_shot_down);
\tnova_shot_pending = -1;
}

''' + present)
    composed = b"\t\tif (got_swap && swap && (gsrc || src_tex)) {\n"
    insert(window, composed, b"\t\tSDL_GPUTexture *nova_target = got_swap ? "
           b"nova_shot_target(swap, &ww, &wh, SDL_GetGPUSwapchainTextureFormat(gpu, win)) : 0;\n"
           b"\t\tif (got_swap && nova_target && (gsrc || src_tex)) {\n")
    post = b"px, py, pw2, ph2, swap, SDL_GetGPUSwapchainTextureFormat(gpu, win), dx"
    insert(window, post, post.replace(b"swap,", b"nova_target,"))
    blit = b".destination = { .texture = swap, .x = (Uint32)dx"
    insert(window, blit, blit.replace(b"swap", b"nova_target"))
    insert(window, b"overlay_frame(cmd, swap, ww, wh, dt);", b"overlay_frame(cmd, nova_target, ww, wh, dt);")
    marks = b"\t\t\toverlay_marks(cmd, swap, ww, wh, dt, mk, nm, rear);\n"
    insert(window, marks, marks.replace(b"swap", b"nova_target") + b"\t\t\tnova_shot_finish(cmd, nova_target, swap);\n")
    submit = b"frame_fence[frame_fi] = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd); frame_fi"
    insert(window, submit, submit.replace(b"; frame_fi", b"; nova_shot_write(frame_fence[frame_fi]); frame_fi"))


def apply_item_slot_keys(window: Path) -> None:
    # Beta 3 taps a Subpalette slot with keys 1-9 and 0 (bind_slot1..10) and draws their caps over the
    # slots. The Nova subpalette keeps its own approved keys (1-5 and F1-F5 on the active page) and hides
    # the Vita palettes, so with it on the stock slot keys neither tap, label nor list in F10 > Controls.
    if b"bind_slot1" not in window.read_bytes():
        return
    if b"KB_ITEM_CURSOR" in window.read_bytes():
        # Beta 4 adds the Subpalette's item cursor (issue 10), its own key just before the slot keys: G, which the
        # PC profile has for Autorun, and the captured mouse wheel, which steps targets there. The Nova subpalette
        # takes its slots directly, so with it on the cursor has no keyboard or mouse input and no row in F10 >
        # Controls; a controller's left stick click still steps it.
        count = (b"int window_kb_count(void) { return window_slot_pos ? KB_N : window_item_cursor_offered ? "
                 b"KB_N - KB_SLOTS : KB_ITEM_CURSOR; }")
        insert(window, count, b"int window_kb_count(void) { return nova_subpalette_enabled() ? KB_ITEM_CURSOR : "
               b"window_slot_pos ? KB_N : window_item_cursor_offered ? KB_N - KB_SLOTS : KB_ITEM_CURSOR; }")
        held = b"int window_item_cursor_held(void) {\n"
        insert(window, held, held + b"\tif (nova_subpalette_enabled()) return ic_pad;\n")
    else:
        count = b"int window_kb_count(void) { return KB_N - (window_slot_pos ? 0 : KB_SLOTS); }"
        insert(window, count, b"int window_kb_count(void) { return KB_N - (window_slot_pos && !nova_subpalette_enabled() ? 0 : KB_SLOTS); }")
    label = b"\tif (!window_slot_pos || !kbm_on || slot < 0 || slot >= KB_SLOTS) return 0;\n"
    insert(window, label, b"\tif (!window_slot_pos || nova_subpalette_enabled() || !kbm_on || slot < 0 || slot >= KB_SLOTS) return 0;\n")
    tap = b"if (i >= KB_N - KB_SLOTS && dn && window_slot_pos) {"
    insert(window, tap, b"if (i >= KB_N - KB_SLOTS && dn && window_slot_pos && !nova_subpalette_enabled()) {")


def build(engine: Path, toolchain: Path, title: Path, target: Path, observed: dict[str, str], jobs: int, reuse: bool) -> None:
    generated = title / "recomp"
    receipt = target / "build.json"
    previous = json.loads(receipt.read_text(encoding="utf-8")) if receipt.is_file() else {}
    if target.exists():
        require(reuse or previous.get("recipe") == 2,
                "choose a new work tree name or pass --reuse for this existing tree")
        require(target == target.resolve() and not any(path.is_junction() or path.is_symlink()
                for path in target.rglob("*")), "work tree contains redirected paths")
        sources, guest = target / "engine", target / "guest"
        verify_reused_sources(engine, generated, sources, guest)
    else:
        target.mkdir(parents=True)
        sources, guest = stage(engine, title, target, observed)
    log = title.parents[2] / "logs/build.log"
    stamp = part_stamp(engine, toolchain, sources, log, observed["part_inputs"])
    with tempfile.TemporaryDirectory(prefix=".sources-", dir=target) as scratch:
        apply_to_work_tree(engine, generated, sources, guest, Path(scratch))
    installed_objects = inventory(generated, (generated / "obj_win").glob("*.o"))
    before = inventory(guest, (guest / "obj_win").glob("*.o"))
    patched_objects = {f"obj_win/{Path(name).stem}.o" for name in GUEST_PATCH_HEADERS}
    unpatched = installed_objects.keys() - patched_objects
    require(before.keys() <= installed_objects.keys() and all(before.get(n) == installed_objects[n] for n in unpatched),
            "work tree has different upstream guest objects")
    guest_keys = {name: tree_digest({"unit": sha256(guest / name), "stamp": stamp,
                                     **{n: sha256(sources / "runtime/core" / n) for n in headers}})
                  for name, headers in GUEST_PATCH_HEADERS.items()}
    prior_cache = previous.get("guest_cache", {})
    expected_changes = set()
    for name, key in guest_keys.items():
        obj = f"obj_win/{Path(name).stem}.o"
        if before.get(obj) is None or prior_cache.get(name) != {"key": key, "object": before[obj]}:
            expected_changes.add(name)
    (guest / "obj_win/.part_inputs").write_text(stamp + "\n", encoding="ascii")

    pack = sources / "packs" / TITLE
    pack_config = tomllib.loads((pack / "pack.toml").read_text(encoding="utf-8"))
    require(tuple(pack_config["MODULES"].split()) == MODULES, "pack module list changed")
    pack_sources = [*sorted(pack.glob("*.c")), *sorted(SOURCES.glob("*.c"))]
    # Keep upstream's compiler invocation. Reject an unplanned translation unit before the
    # toolchain runs it, so a cache mismatch cannot silently trigger an unrelated build.
    upstream_run = subprocess.run
    translated: set[str] = set()

    def checked_run(argv, *args, **kwargs):
        if "-c" in argv:
            for argument in argv:
                path = Path(argument)
                if path.parent == guest and path.suffix == ".c":
                    require(path.name in expected_changes, f"unexpected guest recompile: {path.name}")
                    translated.add(path.name)
        return upstream_run(argv, *args, **kwargs)

    for key in tuple(os.environ):
        if key.startswith("RECOMP_") or key in {"PROFILE", "VERIFY", "CC", "CXX"}:
            os.environ.pop(key)
    os.environ.update(TARGET="windows", RECOMP_CPU="generic", JOBS=str(jobs),
                      ATIV_WIN_TOOLCHAIN=str(toolchain), RECOMP_RUN_ENV=pack_config["RUN_ENV"],
                      RECOMP_PACK_SOURCES=os.pathsep.join(map(str, pack_sources)))
    spec = importlib.util.spec_from_file_location("nova_upstream_build", sources / "runtime/build.py")
    builder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(builder)
    upstream_newer = builder.newer

    def guest_newer(source, target_file):
        path = Path(source)
        if path.parent == guest and path.name in guest_keys:
            return path.name in expected_changes
        return upstream_newer(source, target_file)

    builder.newer = guest_newer
    with tempfile.TemporaryDirectory(prefix=".link-", dir=target) as scratch:
        output = Path(scratch)
        subprocess.run = checked_run
        try:
            exit_code = builder.main([str(guest / "game"), str(output / "game_host"),
                                      *(str(guest / ("mod_" + m)) for m in MODULES)])
        finally:
            subprocess.run = upstream_run
        require(exit_code == 0, f"upstream build exited with {exit_code}")
        require(translated == expected_changes, "some patched guest units were not rebuilt")
        after = inventory(guest, (guest / "obj_win").glob("*.o"))
        require(installed_objects.keys() == after.keys(), "guest object list changed unexpectedly")
        changed_objects = {f"obj_win/{Path(name).stem}.o" for name in translated}
        require(all(digest == after[name] for name, digest in before.items() if name not in changed_objects),
                "an object outside the planned dependency set changed")
        for name in ("SDL3.dll", "game_host.exe"):
            source = output / name
            if not (guest / name).is_file() or sha256(source) != sha256(guest / name):
                os.replace(source, guest / name)
    asset_tool = Path(__file__).with_name("hud_assets.py")
    # The texture and text decoders ship with the installation (localization/text, the same files as the
    # upstream source's packs/PCSG00351/english/text); a player's machine has no upstream checkout.
    decode_tools = title.parents[5] / "localization/text"
    if not (decode_tools / "aiftex.py").is_file() and os.environ.get("NOVA_DECODE_TOOLS"):
        decode_tools = Path(os.environ["NOVA_DECODE_TOOLS"])  # an installation without them (Beta 3)
    atlas = guest / HUD_ASSETS
    atlas_tools = ("aiftex.py", "rmdlib.py", "cpk.py", "messages.json")
    atlas_inputs = tree_digest({"filesystem": observed["filesystem"], "tool": sha256(asset_tool),
                               **{name: sha256(decode_tools / name) for name in atlas_tools}})
    if not atlas.is_file() or previous.get("atlas_inputs") != atlas_inputs or previous["outputs"].get(HUD_ASSETS) != sha256(atlas):
        build_atlas(atlas, decode_tools, generated / "fs/app0")
    own_inputs = mod_inputs(PC, SOURCES)
    cache = {name: {"key": key, "object": after[f"obj_win/{Path(name).stem}.o"]}
             for name, key in guest_keys.items()}
    result = {"kind": "development", "recipe": 2, "mod_sources": tree_digest(own_inputs), "guest_cache": cache,
              "inputs": observed, "rebuilt_guest_units": sorted(translated), "atlas_inputs": atlas_inputs,
              "objects_reused": len(after) - len(changed_objects),
              "outputs": inventory(guest, (guest / n for n in ("game_host.exe", "SDL3.dll", *IMAGES, HUD_ASSETS)))}
    with tempfile.NamedTemporaryFile(mode="w", dir=target, prefix=".receipt-", delete=False, encoding="utf-8") as stream:
        temp_receipt = Path(stream.name)
        json.dump(result, stream, indent=2)
        stream.write("\n")
    try:
        os.replace(temp_receipt, receipt)
    finally:
        temp_receipt.unlink(missing_ok=True)
    print(f"Built development candidate: {guest / 'game_host.exe'}", flush=True)


def installation_release(installation: Path) -> str:
    """The MANIFESTS key for a Recomp installation: by folder name in this project (Recomp/Beta 4), else (a
    player's folder has a name of its own, a release packs one manifest) by the Recomp version its current
    generation was built from."""
    release = installation.resolve().name
    if release in MANIFESTS and MANIFESTS[release].is_file():
        return release
    engine, *_ = locate_installation(installation)
    version = (engine / "version.txt").read_text().strip()
    found = [name for name, path in MANIFESTS.items() if path.is_file() and
             json.loads(path.read_text(encoding="utf-8"))["inputs"]["recomp_version"] == version]
    require(len(found) == 1, f"no compatibility manifest for Recomp {version} in {installation}")
    return found[0]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", nargs="?", default=None)
    parser.add_argument("--reuse", action="store_true", help="Adopt a named work tree built by the earlier recipe")
    parser.add_argument("--installation", type=Path, default=ROOT / "Recomp" / "Beta 4" if DEVELOPMENT else None,
                        required=not DEVELOPMENT)
    parser.add_argument("--verify-inputs", action="store_true")
    parser.add_argument("--inspect-inputs", action="store_true", help="Emit local fingerprints for maintainer review")
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    try:
        require(args.jobs > 0, "--jobs must be positive")
        global MANIFEST
        release = installation_release(args.installation)
        MANIFEST = MANIFESTS[release]
        tree = release.lower().replace(" ", "")
        args.name = args.name or tree
        # A work tree's cache belongs to one installation: beta3 from Beta 3, beta4 from Beta 4.
        require(not re.fullmatch(r"beta\d+", args.name or "") or args.name == tree,
                f"the {args.name} work tree is for another installation than {release}")
        engine, toolchain, title = locate_installation(args.installation)
        observed = inputs(engine, toolchain, title)
        if args.inspect_inputs:
            print(json.dumps(observed, indent=2))
            return
        check_inputs(observed)
        verify_guest_abi(title)
        print(f"Verified {observed['title']} JP {observed['game_version']} / {observed['recomp_version']}", flush=True)
        if args.verify_inputs:
            return
        require(args.name is not None and re.fullmatch(r"[a-z0-9-]+", args.name) is not None,
                "provide a new development build name using lowercase letters, digits and dashes")
        target = BUILDS / args.name
        require(target.resolve() == target, "work tree must be inside the project's independent build area")
        with stage_lock(target):
            build(engine, toolchain, title, target, observed, args.jobs, args.reuse)
    except (OSError, ValueError) as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
