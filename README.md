# PSNova PC Overhaul Mod

**Native PC controls and UI for Phantasy Star Nova:** full keyboard and mouse in the field, a PC HUD drawn
with the game's own art, and the mouse in every menu, shop and conversation. A mod for
[Phantasy Star Nova Recomp](https://github.com/aggc01/phantasy-star-nova-recomp) by aggc01, the Windows
recompilation of the PS Vita game, built on [Project Nativ](https://github.com/TheLostPantheon/nativ).

> **Version 0.1.0 beta, for Phantasy Star Nova Recomp 0.1.0 Beta 4 only** (see [Compatibility](#compatibility)).
>
> **Made for single player.** Everything was played and tested in single player; co-op and online play
> have not been tried at all.
>
> This is the first public build. It has been played through the base with all its shops and counters, the
> menus and field combat, but not every screen of the game. Please report anything that does not work
> (see [Reporting bugs](#reporting-bugs)).

![Combat with the mouse camera, lock-on, the PC HUD and the weapon wheel](docs/media/combat-1.gif)

**[Download the latest release](../../releases/latest)** · [Install](#install) · [Default controls](#default-controls)

This mod contains **no game data and no part of Recomp**. Your computer builds the modded client from your
own Recomp installation and your own copy of the game. Nothing in your Recomp folder is changed.

## Highlights

- **Mouse camera** that follows the mouse exactly, in the Normal and the over-the-shoulder view.
- **Weapon actions on left mouse, right mouse, Q and E**, with hold and charge as on the pad.
- **Weapon wheel on Tab:** the game pauses, you point at a weapon with the mouse and release or click to
  equip it.
- **The whole subpalette on the keyboard:** 1–5 and F1–F5 for the ten slots of a page, **R** for the next
  page.
- **Lock-on on the middle mouse button**; the mouse wheel switches between targets.
- **The mouse everywhere outside the field:** the main menu and all its screens, every shop and counter of
  the base (Weapon Shop with weapon creation, Shield Shop, Item Shop, Makeover Shop, cooking, Class Counter
  with its Skill Board, storage, Crew Assignment, Promise Orders, the quest gate), conversations, prompts
  and settings. Hover moves the focus, left click selects, right click goes back, the wheel scrolls.
- **A PC HUD** with the game's own art: the key of every slot on the subpalette and weapon panels, and
  short key hints for the field and the menus. The menus' button pictures show your keyboard keys.
- **Every key can be rebound** in F10 → Controls. A gamepad keeps working, and the HUD follows the device
  you used last.
- **Any window:** any size and aspect, fullscreen, any DPI scale and every Recomp picture mode.

## Screenshots

**Weapon wheel** (hold Tab): the game pauses while you pick a weapon with the mouse; release to equip it.

<p align="center"><img src="docs/media/weapon-wheel.gif" width="520" alt="Weapon wheel with the game paused"></p>

**The PC HUD:** the subpalette with the key of every slot, its pages switched with R (or a click on the R
plate), the weapon set on the mouse, Q and E, and the key hints of the field and the menus.

![Subpalette pages switching on the PC HUD](docs/media/hud-pages.gif)

![Field and menu key hints](docs/media/hud-key-hints.png)

**Conversations and Promise Orders:** clicking through a conversation and taking an order with the mouse.

![Conversation and Promise Orders](docs/media/dialogue-orders.gif)

**Menus:** the main menu and its screens with the mouse.

![Main menu with the mouse](docs/media/menus.gif)

**Weapon Shop and equipment:** creating weapons, the weapon list and equipping.

![Weapon Shop and equipment](docs/media/weapons.gif)

**Class Counter:** class change and the Skill Board.

![Class Counter and Skill Board](docs/media/class-counter.gif)

**Item Shop, items and the subpalette:** buying, the item pack and the Subpalette Menu.

![Item Shop, items and the subpalette](docs/media/items-subpalette.gif)

## What it adds

**In the field**

- Direct mouse camera in both the Normal and the over-the-shoulder view, no smoothing or lag added.
- The four weapon actions on **left mouse, right mouse, Q and E**, with press and hold passed to the game
  as they are (charged techniques and charged Gran Arts work by holding).
- The whole subpalette on the keyboard: **1–5** and **F1–F5** for the ten slots of the current page,
  **R** for the next page.
- **Tab** weapon wheel: hold, point with the mouse, release or click to equip. The game pauses while the
  wheel is open.
- Lock-on on the **middle mouse button**; the mouse wheel steps between targets while locked.
- A **PC HUD** drawn with the game's own art: subpalette and weapon panels with the bound key on every
  cell, item counts, cooldowns and the current page, and two short hint lines for the field and menu keys.
  The PS Vita touch palettes are hidden while you play with keyboard and mouse and come back with a gamepad.
- Key labels are the physical keys in Latin letters, whatever keyboard layout Windows uses.

**In menus**

- The game's button pictures show the keys you press (Enter, Esc, W A S D, Q/E, R, F, Tab) while you use
  keyboard and mouse, and switch back to the gamepad pictures when you pick up a controller.
- Mouse in every common kind of window: lists with categories and pages, tabs, the main menu, settings
  rows with values, Button Settings, Yes/No and amount prompts (− / + and the mouse wheel), pop-up action
  menus, every shop and counter of the base (Weapon Shop with weapon creation, Shield Shop, Item Shop,
  Makeover Shop, cooking, Class Counter with the Skill Board, storage, Crew Assignment, Promise Orders, the
  quest gate), Equipment and Equip Gran Arts, and the button hints at the bottom of the screen. Hovering moves the focus, a click selects.
- **Right click is "back"** outside the field: back, "No", skip a scene.
- Dialogue and story scenes advance with a click anywhere, Enter or the confirm button. Cutscenes skip
  with Esc or right click, movies with Esc, Enter, left click or Tab.
- Character creation and the Makeover Shop: drag with the left button on an empty part of the screen to
  turn the model and move the camera; Q/E zoom, Tab resets the camera.
- A blue ring cursor instead of the Windows arrow.

**Any window shape**

The HUD, the hints and every mouse click are measured on the game picture itself, not on the window. They
stay correct in a window of any size and aspect, in fullscreen, at any DPI scale, and in each of Recomp's
picture modes (fit with black bars, stretch, fill).

## Compatibility

| Mod | Phantasy Star Nova Recomp | Game |
| --- | --- | --- |
| 0.1.0 beta | [0.1.0 Beta 4](https://github.com/aggc01/phantasy-star-nova-recomp/releases) | PS Vita, Japan, `PCSG00351`, update 1.05 |

The mod is built into the Recomp engine's sources, so every Recomp release needs a matching mod release.
The installer checks the Recomp version and refuses any other one, changing nothing. When Recomp has a newer
release, keep your Recomp 0.1.0 Beta 4 folder for the mod until a mod release for the new version is out.

## Requirements

- Windows 10 or 11, 64-bit.
- **Phantasy Star Nova Recomp 0.1.0 Beta 4** ([releases](https://github.com/aggc01/phantasy-star-nova-recomp/releases)), installed with its
  Setup, with the game imported and playable from `Phantasy Star Nova.exe`. Follow its own guide first: this mod starts
  from a working Recomp installation. Other Recomp versions are refused by the installer.
- Your own copy of **Phantasy Star Nova** as Recomp requires it: PS Vita, Japan, `PCSG00351`, update 1.05.
  The installer checks the Recomp engine, its compiler, the system modules and every game file against the
  manifest in `compat`. If anything differs, it stops and changes nothing.
- About **7 GB** of free disk space in the folder you install to: a 1.5 GB build folder and a 4.6 GB copy of
  the game's assets for the separate PC client.

## Install

1. Download the release archive (`psnova-pc-overhaul-0.1.0-beta.zip`) from [Releases](../../releases)
   and unpack it into a folder of its own, for example `C:\Games\psnova-pc`. Do not unpack it into the Recomp folder.
2. Open PowerShell in that folder and run, with the path of your Recomp folder (the one with
   `Phantasy Star Nova.exe`):

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\install.ps1 -Recomp 'C:\Games\Phantasy Star Nova' -ImportSaves
   ```

   `-ImportSaves` copies your Recomp saves into the PC client once. Leave it out to start fresh. After the
   copy the two clients keep separate progress.
3. The installer checks the inputs, builds the client (a few minutes, using the compiler that came with
   Recomp), makes the HUD art file from your own game files, prepares the client with its own save folder
   (`client\Player`) and turns the PC profile on.

To uninstall, delete the folder. Your Recomp installation and its saves are not touched.

## Play

```powershell
powershell -ExecutionPolicy Bypass -File .\play.ps1
```

**F10** opens the Recomp menu. Under **Controls**, *Nova PC profile* turns the PC controls on or off, and
every action can be rebound there. Before the client switches to another version, it backs up the save
folder under `client\backups`.

## Default controls

One action has one key. Every key can be changed in F10 → Controls.

| Field | Key |
| --- | --- |
| Move | W A S D |
| Camera | Mouse |
| Weapon actions 1 / 2 / 3 / 4 | Left mouse / Right mouse / Q / E |
| Jump | Space |
| Dodge | Left Shift |
| Talk, terminals, gates (Access) | F |
| Autorun | G |
| Lock on (toggle; hold mode in the settings) | Middle mouse button |
| Previous / next target while locked | Mouse wheel |
| Normal / over-the-shoulder view | Left Ctrl |
| Center the camera | V |
| Subpalette slots 1–5 / 6–10 | 1–5 / F1–F5 |
| Next subpalette page | R |
| Weapon wheel (hold; release or click to equip, Esc, right click or the centre to cancel) | Tab |
| Map | M |
| Items / Equipment / Story / Status | I / P / J / K |
| Main menu | Esc |
| Free cursor (click the HUD or a radio window) | Alt (hold) |
| Recomp menu (pauses the game) | F10 |

| Menus | Key |
| --- | --- |
| Move the focus | W A S D |
| Previous / next tab or page | Q / E |
| Confirm / back | Enter / Esc |
| The screen's □ action (for example lock an item) | F |
| The screen's △ action (switch details) | R |
| Sort (SELECT) | Tab |
| Point, select, scroll | Mouse, left click, mouse wheel |
| Back, "No", skip a scene | Right click |

In menus the field keys do nothing, and in the field the menu keys do nothing. Arrow keys, Space and C are
not used in menus. A gamepad keeps working as before; the HUD and the button pictures follow the device
you used last.

## Known limits

- **Made for single player.** Co-op, the network room and joining another player's Gigantes Blast have not
  been tested at all and are not supported.
- Not every screen has been checked yet: quest result windows, the radio and scenes of every mission, the
  world map arrows, the colour picker slider and the memo strip. A screen the mod does not know still gets
  your clicks as touches of the Vita screen, so it answers the way the game answers touch.
- Recomp versions other than 0.1.0 Beta 4 and game versions other than JP 1.05 are not supported.
- **F8** is Recomp's Mouse aim switch (Direct or Stick, also in F10 → Controls). Keep it on Direct: the
  camera follows the mouse exactly. A screen recorder that uses F8 as its own hotkey switches it too.

## Reporting bugs

Open an issue on this repository with:

- what you did, what you expected and what happened;
- the mod version (the `VERSION` file) and your window mode (window or fullscreen, picture mode);
- the log of the session, `client\Player\session.log`. It may contain folder names from your
  computer: check it and remove anything personal before you attach it.

Please do not attach saves, game files or anything from the Recomp folder.

## How it works

The mod is a set of C sources (`src/PCSG00351`) and a build script (`tools/build.py`)
that adds them to the Recomp engine sources of your installation and compiles the client with Recomp's own
compiler. `client.py` keeps the built client in a separate folder with its own saves and settings, so the
original Recomp client stays as it was. The HUD art file `nova-hud.bin` is made on your machine from your
game's own files by `hud_assets.py`; it is never distributed.

## Credits

- [Phantasy Star Nova Recomp](https://github.com/aggc01/phantasy-star-nova-recomp) by aggc01: the recompiled game, its engine and the
  English localization this mod builds on.
- [Project Nativ](https://github.com/TheLostPantheon/nativ) by TheLostPantheon: the recompiler Phantasy Star Nova Recomp is a fork of.

Report problems with this mod here, not to the Recomp authors, unless they also happen without the mod.

## License

The mod is released under the GNU General Public License, version 2 (see [LICENSE](LICENSE)), the license of
Phantasy Star Nova Recomp, whose engine sources the mod is built into.

## Disclaimer

This is an unofficial fan project. It is not affiliated with or endorsed by SEGA, the authors of
Phantasy Star Nova Recomp or the authors of Project Nativ. Phantasy Star Nova is a trademark of SEGA.
You need your own legally obtained copy of the game.
