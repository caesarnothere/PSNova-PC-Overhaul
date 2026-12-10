"""Prepare a local icon cache from the verified Nova installation."""

import csv
import json
from pathlib import Path
import re
import struct
import sys
from tempfile import TemporaryDirectory


HUD_ASSETS = "nova-hud.bin"

# Nova's own field HUD art in UI_Field.aif (1024 x 512, the update copy the game loads), by
# pixel rectangle. The order is the sprite id the overlay uses (nova_hud_assets.inc NovaSprite).
FIELD_SPRITES = (
    (297, 219, 335, 257),  # 0 cell frame: blue rim, dark lined plate (the sub palette cell)
    (804, 459, 855, 510),  # 1 plain dark plate with a light rim
    (338, 219, 366, 248),  # 2 page diamond 1
    (367, 219, 395, 248),  # 3 page diamond 2
    (396, 219, 424, 248),  # 4 page diamond 3
    *((x0, 363, x1, 378) for x0, x1 in ((2, 16), (21, 31), (36, 50), (53, 68), (69, 85),
                                          (87, 101), (104, 118), (121, 135), (138, 153), (155, 170))),  # 5..14 digits 0-9
    (811, 400, 863, 452),  # 15 solid white rounded mask (tinted shades and fills)
    (867, 421, 899, 453),  # 16 glowing outline square (the pressed cell)
    (480, 192, 772, 243),  # 17 the sub palette's five-cell strip: cell centres at x 36 + 55 n, y 24
    (2, 191, 276, 215),    # 18 name bar: dark plate with a light rim (the PC's own buttons)
    (776, 2, 946, 145),    # 19 window panel: lined blue plate, light rim, notched corners (HUD panels)
)


def build_atlas(output: Path, tools: Path, app0: Path) -> None:
    sys.path.insert(0, str(tools))
    try:
        from aiftex import FMT, decode, info
        from cpk import Cpk, read_entry
        from PIL import Image
        from rmdlib import read_mdic
    finally:
        sys.path.pop(0)

    english = json.loads((tools / "messages.json").read_bytes())
    archives = []
    try:
        for archive in ("NOVA_FileList_Vita.cpk", "NOVA_FileList_Vita_patch.cpk"):
            archives.append(Cpk(app0 / archive))
        files = {Path(entry["path"]).name.lower(): (arc, entry)
                 for arc in archives for entry in arc.entries}

        with TemporaryDirectory(prefix=".hud-", dir=output.parent) as scratch:
            directory = Path(scratch)
            dictionary = directory / "nova.mdic"
            dictionary.write_bytes(read_entry(*files["novamessagedictionary.mdic"]))
            japanese, _ = read_mdic(dictionary)
            source = read_entry(*files["item_weapon.csv"]).decode("cp932").splitlines()
            weapons = {int(row[7]): int(row[4][3:], 16) for row in csv.reader(source)
                       if len(row) > 7 and re.fullmatch(r"ico[0-9a-f]{8}", row[4], re.IGNORECASE)
                       and row[7].isdecimal()}
            icons = {int(name[3:11], 16): entry for name, entry in files.items()
                     if re.fullmatch(r"ico[0-9a-f]{8}\.aif", name)}

            temporary = directory / output.name
            with temporary.open("wb") as atlas:
                atlas.write(struct.pack("<4sIII", b"NVA2", len(weapons), len(icons), len(FIELD_SPRITES)))
                for message, icon in sorted(weapons.items()):
                    jp = japanese.get(message, "")
                    en = (english.get(str(message)) or [""])[0] or jp
                    atlas.write(struct.pack("<II128s128s", message, icon, title_bytes(jp), title_bytes(en)))
                for number, entry in sorted(icons.items()):
                    image = read_entry(*entry)
                    width, height, fmt, _ = info(image)
                    if fmt not in FMT:
                        raise ValueError(f"unsupported HUD icon format for {entry[1]['path']}")
                    pixels = decode(image[0x1e0:], width, height, fmt)
                    if (width, height) != (64, 64):
                        pixels = Image.fromarray(pixels).resize((64, 64), Image.Resampling.LANCZOS)
                    atlas.write(struct.pack("<I", number))
                    atlas.write(pixels.tobytes())
                field = read_entry(*files["ui_field.aif"])
                width, height, fmt, _ = info(field)
                if (width, height) != (1024, 512) or fmt not in FMT:
                    raise ValueError("unexpected UI_Field.aif layout")
                sheet = Image.fromarray(decode(field[0x1e0:], width, height, fmt)).convert("RGBA")
                for box in FIELD_SPRITES:
                    sprite = sheet.crop(box)
                    if not sprite.getbbox():
                        raise ValueError(f"empty HUD sprite at {box}")
                    atlas.write(struct.pack("<II", *sprite.size))
                    atlas.write(sprite.tobytes())
            temporary.replace(output)
    finally:
        for archive in archives:
            archive.close()


def title_bytes(title: str) -> bytes:
    return " ".join(title.split()).encode("utf-8")[:127].decode("utf-8", errors="ignore").encode("utf-8")
