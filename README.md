<!--
# SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-License-Identifier: GPL-2.0-or-later
-->

![Important warning](docs/ps5/important-warning.png)

## PS5 Lichii is a passion project, not a piracy project.

It exists so you can play the games you own on the console you own.

- **Piracy is not condoned.**
- **No games, console firmware, decryption keys or saves are included, and they never will be.**
- **Use only legally obtained backups of games you own**, made yourself from your own cartridges or digital purchases.
- **Use only firmware and keys dumped from hardware you own.**
- **Requests for, or links to, games, firmware or keys are not welcome** in this project's issues or discussions.

## About this port

PS5_Lichii is a port of [Lichii](https://github.com/zortos293/Lichii) to the PlayStation 5, as a native homebrew
title for consoles that run homebrew, made by Mihawk. Lichii is the project and gets the credit; this port follows
it: upstream is merged in rather than rebased onto, and the console's changes are marked `__PROSPERO__` or live in
`ps5/`. Notes on the port are in [docs/ps5](docs/ps5/README.md).

### Installing

For a jailbroken PlayStation 5 that runs PPSA homebrew. Three folders are involved; only the first comes from a
build.

| Folder on the console | What it is |
|---|---|
| `/data/homebrew/PPSA99010/` | The app: the `PPSA99010` folder of a build |
| `/data/lichii/` | Your game files. You make it; the app only reads it |
| `/data/lichii-new/` | The app's own data, saves and caches. The app makes it on first launch |

1. Copy the `PPSA99010` folder to `/data/homebrew/` over FTP, so that `/data/homebrew/PPSA99010/eboot.bin` exists.
   Replace the whole folder when updating.
2. Fill `/data/lichii/` (next section).
3. Install or launch it the way you run other PPSA homebrew on your console.

### Where your game backups go

Everything here comes from hardware and games you own.

```text
/data/lichii/keys/prod.keys     your console's keys
/data/lichii/keys/title.keys    if you have one
/data/lichii/firmware/          your console's firmware files
/data/lichii/roms/              your games: .nup, .nsp or .xci
/data/lichii/updates/           updates and DLC (optional)
```

A game can sit in `roms/` directly or in a folder of its own, such as `/data/lichii/roms/game/game.nup`.

### Saves, shaders and caches

All of it is under `/data/lichii-new/`, made by the app:

| Path under `/data/lichii-new/` | What it holds |
|---|---|
| `data/lichii/nand/user/save/0000000000000000/<user>/<title id>/` | Your saves. Back up `data/lichii/nand/` before replacing builds |
| `data/lichii/log/eden_log.txt` | The log of the last session; send it with a problem report |
| `config/` | Settings (`config.ini` and per-game files) |
| `cache/lichii/` | The emulator's shader and pipeline cache, built as you play |
| `cache/lichii/jit/` | The game code each core ran last time, prepared at the next launch |
| `cache/mesa/` | The GPU driver's shader cache |
| `cache/swap/` | The SSD swap: 8 GiB `store.bin`, so keep about 9 GB free |
| `data/lichii/texture-store/<title id>/` | Textures converted on a PC (next section; optional) |

Shaders need nothing from you: both caches fill on the console as a game runs, so the first launch of a game is
the slowest. Deleting `cache/` while the app is closed is always safe; the next launch rebuilds it.

### Converting textures on a PC (optional, title `0400486024DEC000`)

The PS5's GPU cannot read the NX2's ASTC textures, so the emulator converts them while an area loads. The
`texture-store` tool does that conversion ahead of time on a PC, at BC7 quality; the console then reads the
converted files from its SSD, which shortens loads and saves memory. Without a store the game runs normally.

The store is made from your own dump and is never distributed. On Linux, with Python 3.14, `numpy`,
`astc-encoder-py`, `texture2ddecoder`, `ispc` and `g++`:

```sh
cd ps5/tools/texture-store
./build.sh                                              # once: builds the BC7 encoder library
python3 texture_store.py store --game <romfs> --out <store>   # every ASTC texture of the game
```

`<romfs>` is the game's unpacked romfs from your own dump, and `<store>` a folder outside this repository. The run
can be stopped and started again; finished files are skipped. Then copy the `.bc7` files to the console:

```text
/data/lichii-new/data/lichii/texture-store/0400486024DEC000/<16 hex digits>.bc7
```

The format and the tool's other modes are in [ps5/tools/texture-store/README.md](ps5/tools/texture-store/README.md).

### In the app

- Touchpad + L1 in a game: back to the menu.
- Touchpad + R1 in a game: show or hide the performance overlay.
- Settings > Graphics has the performance overlay and frame generation (MihawkGen or optical flow, 60 or 120
  target). Settings apply to the next game you start.

### Building

On Linux, with the sibling checkouts PS5_PayloadSDK, PS5_Vulkan and PS5_Mesa next to this repository:

```sh
ps5/tools/build.sh
```

It fetches the pinned payload SDK and the console's FFmpeg, OpenSSL and zlib, builds Lichii with
`ps5/cmake/ps5-toolchain.cmake` and lays out the title folder in `dist/PPSA99010`. RADV is linked from
`.deps/radv-release`; the header of [ps5/tools/build.sh](ps5/tools/build.sh) says how to build it.

Everything below is Lichii's own README.

---

<h2 align="center">⚠️ Lichii has no official website ⚠️</h2>

> [!CAUTION]
> **Lichii has no official website.** The only site run by this project is the **game compatibility website, [lichii.zortos.me](https://lichii.zortos.me)**, for compatibility reports only. Download Lichii **only** from this repository's [releases page](https://github.com/zortos293/Lichii/releases). Any other "Lichii" website or download (such as lichii.org) is not ours and may contain malware ([#545](https://github.com/zortos293/Lichii/issues/545)).

<p align="center">
  <img src="dist/branding/lichii_icon_with_logo.png" alt="Lichii" width="600">
</p>

# Lichii

[![Total downloads](https://img.shields.io/github/downloads/zortos293/Lichii/total)](https://github.com/zortos293/Lichii/releases) [![Latest release downloads](https://img.shields.io/github/downloads/zortos293/Lichii/latest/total)](https://github.com/zortos293/Lichii/releases) [![Latest release](https://img.shields.io/github/v/release/zortos293/Lichii)](https://github.com/zortos293/Lichii/releases)

Lichii is an experimental, open-source NX1 and NX2 emulator written in C++. It builds on Eglantine, Eden, yuzu and Sudachi, preserving their contributions while developing this fork's game compatibility and renderer fixes.

This is an independent fork, not an official release of those upstream projects. Lichii is not affiliated with the console maker.

Visit the [Lichii game compatibility website](https://lichii.zortos.me) to find games and compare community compatibility reports.

## Downloads and setup

Download Lichii only from this repository's [releases page](https://github.com/zortos293/Lichii/releases). Lichii has no other download site: archives offered elsewhere, such as lichii.org, are not built by this project, and one has been reported to install malware ([#545](https://github.com/zortos293/Lichii/issues/545)).

On Windows, extract the entire build archive and run **lichii.exe**. Use homebrew you have permission to run, or your own games and system files dumped from a console you own, where permitted by applicable law. Games, keys and firmware are not included. The project does not provide download sources for them. Owning a console or game does not by itself establish permission to bypass access controls or redistribute its files.

### Existing saves and settings

Lichii uses its own profile: `%APPDATA%\lichii` on Windows, and the `lichii` directories under `$XDG_DATA_HOME`, `$XDG_CONFIG_HOME` and `$XDG_CACHE_HOME` on Linux and macOS. Without XDG overrides, these are `~/.local/share/lichii`, `~/.config/lichii` and `~/.cache/lichii`. An existing portable `user/` directory still takes priority and is not imported or changed by the wizard.

On the first non-portable GUI launch, Lichii offers to import Eden and other detected emulator profiles. Back up `%APPDATA%\eden` first on Windows, or the old data, config and cache directories on Unix, and close the source emulator. Choose **Keep Old Data** to copy without changing the source, then check your saves and relaunch. Existing destination data is retained in backup directories rather than merged. Move also retains a source backup until you remove it yourself; Link deliberately shares settings and saves. Paths outside the imported data root remain shared and unchanged. An interrupted import offers recovery on the next launch. `eden-cli`, including `--help` and `--version`, refuses to initialize configuration until you import or explicitly choose **Start fresh** in the GUI.

## Compatibility and issue reports

Compatibility and performance vary by game, hardware and driver. Rendering errors, stutters and crashes remain possible. Passing automated tests does not establish that a game renders correctly, and this project makes no universal frame-rate guarantee.

Browse [community compatibility reports](https://lichii.zortos.me/reports) for results with each player's build and setup.

Desktop reporting requires a build containing [PR #303](https://github.com/zortos293/Lichii/pull/303) and is not available in build 88. In builds that include it, play and stop a NX2 game, then right-click that game and choose **Submit compatibility report**. Only the latest session in the current Lichii process is eligible.

Confirm the matching website catalog entry and review the editable machine, game, setup, and enabled add-on details prefilled where available. Check the public preview and give explicit consent before submitting. Nothing uploads automatically, and the native v1 reporter does not read or upload logs or files.

When [reporting an issue](https://github.com/zortos293/Eglantine/issues), include:

- The exact build, game version, CPU, GPU and driver version.
- Relevant settings and steps to reproduce the problem.
- A screenshot and the log from the affected session, after checking it for personal information.

Do not upload game files, keys, firmware or private account information. Bug bundles, GPU traces, shader dumps, pipeline caches and crash dumps can also contain game data. Do not attach them to public reports; ask a maintainer for handling instructions before sharing them. Plain-text logs should be checked for sensitive information before posting.

## Building and contributing

See the [build guide](docs/Build.md), [user documentation](docs/user/README.md) and [coding guidelines](docs/Coding.md). Some inherited documentation and internal build target names still use upstream names. The GUI build target is `lichii`; its output is `lichii.exe` on Windows and `lichii` on other desktop platforms.

Keep changes focused and distinguish code-level checks from actual gameplay testing.

## Artwork
Art created by YOB (yobslab)
The supplied Lichii logo, icon and library artwork are in [dist/branding](dist/branding). Windows, Linux and macOS icon resources are generated from that artwork by [Generate-LichiiIcons.ps1](tools/Generate-LichiiIcons.ps1).

## Support Lichii

Lichii is free and stays free. If you want to help, you can donate in crypto. Donations help pay for the AI tools and build machines used to develop this open-source project faster.

**Solana (SOL)**
```text
JepEjfyWjGjhJvHSrqj52KtLjcbbbmUh1iGqerYBF4w
```

**Ethereum (ETH)**
```text
0x055ABa1b80Bc35C836Ce7E9F47c2b3d6C75b5534
```

**Bitcoin (BTC)**
```text
bc1qcvxdpf4qvdhqp8ee4s355cjmxrzsphsdwpl8w4
```

**BNB Smart Chain (BNB)**
```text
0x055ABa1b80Bc35C836Ce7E9F47c2b3d6C75b5534
```

**Polygon**
```text
0x055ABa1b80Bc35C836Ce7E9F47c2b3d6C75b5534
```

Send each coin on its matching network. Coins sent on the wrong network can't be recovered.

> [!NOTE]
> Donations are voluntary gifts and are non-refundable. A donation does not buy any product, service, perk, early access, exclusive build, priority support or say in the project. Every release stays free and public for everyone.

## Credits and license

Lichii inherits the work of the Eglantine, Eden, yuzu and Sudachi projects and their contributors, including Eglantine's original developer Camille LaVey. Upstream attribution and third-party license obligations continue to apply.

See [LICENSE.txt](LICENSE.txt) and the source files for applicable license terms.
