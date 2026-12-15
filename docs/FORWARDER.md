# Starting a game from the home screen

A game can have a tile of its own on the PS5's home screen, with its name and cover, that starts
it directly, as a PS5 game starts: no launcher on the way, and back to the home screen when the
game ends. While it plays, the console shows the shortcut as the running game, so closing the
shortcut from the home screen closes the game. Its loading screen is the chosen theme's (with the
Switch theme, the console's own game start).

## Making a shortcut

1. In the **Library**, press Triangle on a game.
2. Choose **Home screen shortcut** and press Cross (**Make shortcut**).
3. Close ProsperoEden. The tile appears on the home screen a moment later.

It needs:

- **[ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) 1.7 or later**, with its API
  turned on (`api_enabled=1`, the default). ShadowMountPlus puts the tile on the home screen: it
  installs it once no game runs, which is why the tile appears only after ProsperoEden is closed.
- A jailbreak that lets homebrew apps read `/data` (ProsperoEden's log then says
  `elevation=existing`), for the game to run inside the shortcut. Without it, the shortcut hands the
  launch to ProsperoEden's own title through the **ELF loader on TCP port 9021**, which ProsperoEden
  already needs, and the console shows ProsperoEden as the running game (see
  [How it works](#how-it-works)).
- Filesystem access (ProsperoEden says when it has none), since the tile is written to
  `/data/homebrew`.

A game that is only on a download source has no shortcut until it is downloaded. The shortcut
starts the game's file in `roms/` of the game files folder in use, so it keeps working when the
game files folder moves, as long as the game is in `roms/` there under the same name.

## Removing a shortcut

In the same place, press Cross on **Remove shortcut**, then Cross again. ShadowMountPlus cannot
uninstall a title while a game runs, and ProsperoEden is one: the tile leaves the home screen once
ProsperoEden is closed. A shortcut made in the same session, not yet on the home screen, is removed
at once. Making the shortcut again before ProsperoEden is closed takes the removal back.

Remove shortcuts here, not with the home screen's **Delete**: ShadowMountPlus installs every folder
in `/data/homebrew` again, so a tile deleted from the home screen comes back while its folder is
there. Deleting the folder by hand while the tile is installed leaves a tile that starts nothing;
such a tile can then be deleted from the home screen.

## How it works

A shortcut is a title of its own, `/data/homebrew/PPSA998xx` (ids `PPSA99800` to `PPSA99899` are
kept for shortcuts), made from the package's `forwarder/` folder:

| File | What it is |
| --- | --- |
| `eboot.bin` | The tile's app (`headless/forwarder/tile.c`). |
| `launch.elf` | The launch payload (`headless/forwarder/launch.c`), for when the game cannot run inside the shortcut. |
| `sce_sys/param.json`, `sce_sys/icon0.png` | The tile's id, name and icon (the game's cover, 512 x 512), and ProsperoEden's own memory and display settings. |
| `forward.txt` | The arguments ProsperoEden gets, one a line (see [Arguments](#arguments)). |
| `shortcut.json` | Which game it is, for the Library. A folder without it is never changed or removed by ProsperoEden. |

The tile runs ProsperoEden inside its own app: `sceSystemServiceLoadExec` puts ProsperoEden's
`eboot.bin` (`/data/homebrew/PPSA99008`, else its ShadowMountPlus mount) in the tile's process with
the arguments in `forward.txt`. The console still sees the shortcut's title, so it is the shortcut
that shows as running and that the home screen closes. ProsperoEden finds its own files outside the
shortcut's folder (which it tells apart by its `forward.txt`), and its settings, saves and shader
caches are the same as when it is opened on its own.

When that cannot be done (ProsperoEden's eboot cannot be read from the shortcut, or the system does
not take it within ten seconds), the tile falls back to its earlier way: a title cannot start another
title, so it writes its own id into the payload, sends it to the ELF loader on port 9021 and closes.
The payload waits for the tile to close, then starts ProsperoEden (`PPSA99008`) with the same
arguments. Each writes what it did to `tile.log` and `launch.log` in the shortcut's folder.

Each time the launcher opens, and each time a shortcut starts ProsperoEden through the payload,
shortcuts made by an earlier version get this version's app, payload and `param.json`
(`[shortcuts] refresh` in `stderr.log`).

A removal that has to wait is marked with `remove.pending` in the shortcut's folder. ProsperoEden
sends the same payload with its own id: it waits for ProsperoEden to close, then, for each marked
shortcut, moves its folder out of `/data/homebrew` (to `/data/prosperoeden/shortcuts-removing`, so
ShadowMountPlus cannot install it again), asks ShadowMountPlus to uninstall it and deletes the folder
(`/data/prosperoeden/logs/shortcuts.log`). When the uninstall is refused, the folder goes back, and
the marker left behind is picked up the next time ProsperoEden opens.

The tile and its payload are adapted from the Game Forwarder of Mihawk's
[PS5 RetroArch](https://github.com/mihawk-99/PS5_RetroArch).

## Arguments

Any forwarder can start ProsperoEden (`PPSA99008`) with these launch arguments, and ProsperoEden
then starts that game directly instead of opening its launcher.

| Argument | Meaning |
| --- | --- |
| `--rom <file>` or `--rom=<file>` | The game to start. An absolute path (`/mnt/usb0/eden/roms/Game.nsp`), or a path inside the game files folder's `roms/` (`Game.nsp`, `rpg/Game.xci`). A relative path may not contain `..`. |
| `--exit-after-game` | When that game ends normally, close ProsperoEden so the console returns to the home screen. Without it, the library opens. |

Unknown arguments are ignored. Parsing is in `headless/forwarded_launch.h`; `headless/main.cpp`
uses it after filesystem access is set up, so `roms/` resolves against the folder chosen in
**Settings > Game files**.

## Behaviour

- The forwarded game starts once. Quitting it (Touchpad + L1) opens the library, or, with
  `--exit-after-game`, ends ProsperoEden.
- If the file is missing (or filesystem access was not granted, so the path cannot be read), the
  launcher opens and shows `Forwarded game not found: <path>`.
- After a crash, ProsperoEden restarts without arguments and shows the crash notice; the
  forwarded game is not started again.
- Arguments only reach a new ProsperoEden process. If ProsperoEden is already running, the
  system brings it to the front and `main` does not run again; a forwarder should close it
  first. Opening a shortcut's tile closes ProsperoEden as opening any other game does.
- A game started without the launcher (from a shortcut or any forwarder) shows the chosen theme's
  loading screen, read from the theme without starting it.
