"""Where the mod's folders are.

In the development tree the mod is Codex/pc of the project, with its sources in game/, and its work (builds,
the client) goes to Codex/.dev-work. A release is the mod's own folder: src/, compat/ and tools/ beside the
installer, and its work goes to builds/ and client/ there.
"""
import hashlib
from pathlib import Path

TITLE = "PCSG00351"
PC = Path(__file__).resolve().parents[1]
DEVELOPMENT = PC.name == "pc" and PC.parent.name == "Codex"
ROOT = PC.parents[1] if DEVELOPMENT else PC
WORK = ROOT / "Codex/.dev-work" if DEVELOPMENT else ROOT
SOURCES = PC / ("game" if DEVELOPMENT else "src") / TITLE
MODULES = ("libc", "libgxm_es4", "libgpu_es4", "libscemp4", "libsceavplayer")
IMAGES = ("game.img", *(f"{module}.img" for module in MODULES))


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()
