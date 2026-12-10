"""Stage and verify an isolated Nova client, with transactional release selection."""

import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import json
import msvcrt
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import uuid

from build import BUILDS, check_inputs, inventory, locate_installation, require, tree_digest
from hud_assets import HUD_ASSETS
from paths import DEVELOPMENT, IMAGES, MODULES, PC, ROOT, TITLE, WORK


INSTALLS = WORK / "client"
PAYLOAD = ("game_host.exe", "SDL3.dll", *IMAGES)


def read_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def checked_id(value: str) -> str:
    require(isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None,
            "invalid client generation")
    return value


def write_json(path: Path, data: dict) -> None:
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                     prefix=".nova-", delete=False) as stream:
        stage = Path(stream.name)
        json.dump(data, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
        stream.flush()
        os.fsync(stream.fileno())
    try:
        os.replace(stage, path)
    finally:
        stage.unlink(missing_ok=True)


@contextmanager
def player_lock(root: Path):
    root.mkdir(parents=True, exist_ok=True)
    with (root / "client.lock").open("a+b") as stream:
        stream.seek(0)
        try:
            msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as error:
            raise ValueError("the isolated client is running or being updated") from error
        try:
            yield
        finally:
            stream.seek(0)
            msvcrt.locking(stream.fileno(), msvcrt.LK_UNLCK, 1)


def regular_tree(root: Path) -> list[Path]:
    require(root.is_dir(), f"missing directory: {root.name}")
    paths = [root, *root.rglob("*")]
    for path in paths:
        attributes = path.lstat().st_file_attributes
        require(not attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                f"unexpected redirected path under {root.name}: {path.name}")
    return [p for p in paths if p.is_file()]


def generation_dir(root: Path, candidate: str) -> Path:
    return root / "generations" / checked_id(candidate)


def activate_state(root: Path) -> dict:
    path = root / "selection.json"
    if not path.is_file():
        return {"schema": 1, "active": None, "previous": None}
    state = read_json(path)
    require(state.get("schema") == 1 and "active" in state and "previous" in state,
            "unknown or incomplete client selection")
    for candidate in (state["active"], state["previous"]):
        if candidate is not None:
            checked_id(candidate)
    return state


def read_receipt(directory: Path, candidate: str) -> dict:
    receipt = read_json(directory / "generation.json")
    require(receipt["schema"] == 1 and receipt["id"] == candidate, "generation identifier differs from its receipt")
    payload = receipt["build"]
    require(generation_id(payload) == candidate, "build receipt differs from the generation identifier")
    check_inputs(payload["inputs"])
    return receipt


def assets_path(root: Path, generation: Path, fingerprint: str) -> Path:
    legacy = generation / "fs"
    return legacy if legacy.is_dir() else root / "assets" / checked_id(fingerprint)


def verify_assets(directory: Path, fingerprint: str) -> None:
    require(tree_digest(inventory(directory, regular_tree(directory))) == fingerprint,
            "generation filesystem hash mismatch")


def payload_names(build: dict) -> tuple[str, ...]:
    names = PAYLOAD + ((HUD_ASSETS,) if HUD_ASSETS in build["outputs"] else ())
    require(set(names) == set(build["outputs"]), "unexpected generation payload")
    return names


def verify(root: Path, candidate: str) -> dict:
    directory = generation_dir(root, candidate)
    receipt = read_receipt(directory, candidate)
    payload = receipt["build"]
    actual = inventory(directory, (directory / name for name in payload_names(payload)))
    require(actual == payload["outputs"], "generation binary hash mismatch")
    fingerprint = payload["inputs"]["filesystem"]
    verify_assets(assets_path(root, directory, fingerprint), fingerprint)
    return receipt


def generation_id(build: dict) -> str:
    data = {"kind": build["kind"], "inputs": build["inputs"], "outputs": build["outputs"]}
    for key in ("recipe", "mod_sources"):
        if key in build:
            data[key] = build[key]
    canonical = json.dumps(data, sort_keys=True, separators=(",", ":"))
    return tree_digest({"client": canonical})


def prepare(root: Path, name: str, installation: Path) -> str:
    require(re.fullmatch(r"[a-z0-9-]+", name) is not None, "invalid build name")
    built = BUILDS / name
    build = read_json(built / "build.json")
    check_inputs(build["inputs"])
    candidate = generation_id(build)
    directory = generation_dir(root, candidate)
    if directory.is_dir():
        verify(root, candidate)
        return candidate
    fingerprint = build["inputs"]["filesystem"]
    assets = assets_path(root, directory, fingerprint)
    names = payload_names(build)
    required_bytes = sum((built / "guest" / name).stat().st_size for name in names)
    game = None
    if assets.exists():
        verify_assets(assets, fingerprint)
    else:
        *_, title = locate_installation(installation)
        game = title / "recomp/fs"
        verify_assets(game, fingerprint)
        required_bytes += sum(p.stat().st_size for p in regular_tree(game))
    require(shutil.disk_usage(root).free >= required_bytes, "insufficient space for an independent client copy")

    if game is not None:
        assets.parent.mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".assets-", dir=assets.parent) as temporary:
            copied = Path(temporary) / "fs"
            shutil.copytree(game, copied)
            verify_assets(copied, fingerprint)
            copied.rename(assets)

    directory.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".stage-", dir=directory.parent) as temporary:
        stage = Path(temporary) / "client"
        stage.mkdir()
        for name in names:
            shutil.copy2(built / "guest" / name, stage / name)
        require(inventory(stage, (stage / name for name in names)) == build["outputs"],
                "copied client failed binary verification")
        write_json(stage / "generation.json", {"schema": 1, "id": candidate, "build": build})
        stage.rename(directory)
    return candidate


def backup_player(root: Path, selection: dict, reason: str) -> Path:
    player = root / "Player"
    player.mkdir(exist_ok=True)
    original = inventory(player, regular_tree(player))
    stamped = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    target = root / "backups" / (stamped + "-" + uuid.uuid4().hex[:8])
    target.mkdir(parents=True)
    snapshot = target / "Player"
    shutil.copytree(player, snapshot)
    require(inventory(snapshot, regular_tree(snapshot)) == original, "Player snapshot failed verification")
    require(inventory(player, regular_tree(player)) == original, "Player changed while taking a snapshot")
    write_json(target / "backup.json", {"selection": selection, "reason": reason, "files": original})
    return target


def approved(receipt: dict) -> None:
    # A generation is accepted by its own id (a build made here), or, for a player's own build of a
    # published release, by its mod sources: the exe is compiled on the player's machine, its inputs
    # (game, Recomp, toolchain) checked against the manifest by check_inputs.
    catalog = read_json(PC / "compat/releases.json")
    require(catalog["schema"] == 1, "unknown release catalog")
    require(receipt["id"] in catalog["qualified_generations"] or
            receipt["build"].get("mod_sources") in catalog.get("qualified_sources", []),
            "the candidate is staged and still requires in-game release acceptance")


def switch(root: Path, candidate: str, reason: str) -> dict:
    state = activate_state(root)
    if state["active"] == checked_id(candidate):
        return state
    receipt = verify(root, candidate)
    approved(receipt)
    if state["active"] is not None:
        current_dir = generation_dir(root, state["active"])
        current = read_receipt(current_dir, state["active"])["build"]["inputs"]
        next_inputs = receipt["build"]["inputs"]
        require(all(current[k] == next_inputs[k] for k in ("title", "game_version", "elf")),
                "automatic switching requires an unchanged guest save format")
    backup = backup_player(root, state, reason)
    result = {"schema": 1, "active": candidate, "previous": state["active"], "backup": backup.name}
    write_json(root / "selection.json", result)
    return result


def play(root: Path) -> int:
    candidate = activate_state(root)["active"]
    require(candidate is not None, "no accepted PC client is active")
    receipt = verify(root, candidate)
    approved(receipt)
    location = generation_dir(root, candidate)
    player = root / "Player"
    player.mkdir(exist_ok=True)
    regular_tree(player)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("RECOMP_", "NOVA_PC_"))}
    relative = Path("..") / "generations" / candidate
    assets = assets_path(root, location, receipt["build"]["inputs"]["filesystem"])
    env.update(RECOMP_MODULES=",".join((relative / (name + ".img")).as_posix() for name in MODULES),
               RECOMP_FS=Path(os.path.relpath(assets, player)).as_posix(), RECOMP_SAVE_ROOT=".",
               RECOMP_SETTINGS="settings.ini",
               RECOMP_TITLE=TITLE, RECOMP_GAME_NAME="Phantasy Star Nova PC",
               __GL_SHADER_DISK_CACHE_PATH=str(player / "nvidia-cache"))
    with (player / "session.log").open("ab") as log:
        args = [str(location / "game_host.exe"), (relative / "game.img").as_posix(),
                receipt["build"]["inputs"]["entry"], "100000000000"]
        return subprocess.run(args, cwd=player, env=env, stdout=log, stderr=subprocess.STDOUT,
                              stdin=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW).returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    stage = commands.add_parser("stage")
    stage.add_argument("build")
    stage.add_argument("--installation", type=Path, default=ROOT / "Recomp" / "Beta 4" if DEVELOPMENT else None,
                       required=not DEVELOPMENT)
    commands.add_parser("verify").add_argument("candidate")
    commands.add_parser("activate").add_argument("candidate")
    commands.add_parser("rollback")
    commands.add_parser("backup")
    commands.add_parser("status")
    commands.add_parser("play")
    args = parser.parse_args()
    try:
        if args.command == "status":
            print(json.dumps(activate_state(INSTALLS), indent=2))
            return 0
        with player_lock(INSTALLS):
            if args.command == "stage":
                print(prepare(INSTALLS, args.build, args.installation))
            elif args.command == "verify":
                print(json.dumps(verify(INSTALLS, args.candidate), indent=2))
            elif args.command == "activate":
                print(json.dumps(switch(INSTALLS, args.candidate, "activation"), indent=2))
            elif args.command == "rollback":
                previous = activate_state(INSTALLS)["previous"]
                require(previous is not None, "no accepted previous generation")
                print(json.dumps(switch(INSTALLS, previous, "rollback"), indent=2))
            elif args.command == "backup":
                print(backup_player(INSTALLS, activate_state(INSTALLS), "manual"))
            elif args.command == "play":
                return play(INSTALLS)
    except (KeyError, OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
