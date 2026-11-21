# texture-store

Offline texture conversion for T-44860 (NX2) on the PS5 port. The PS5's GPU reads BC formats but not
ASTC, so Lichii converts every ASTC texture while an area loads. This tool does that conversion ahead of time, at
the best quality BC7 allows.

Game files, and everything made from them, stay out of this repository: the tool only reads the unpacked game and
writes to a folder I name.

## Two routes

- **`store` (the one in use)**: the game keeps its ASTC files, so its own copy of each texture stays small. Each
  ASTC texture becomes one BC7 file named by the hash of the bytes the game hands the GPU; the emulator looks the
  hash up and uploads the BC7 as it is.
- **`convert` (set aside)**: a romfs mod that replaces the ASTC files with BC7 (BC5 for normal maps) and raises the
  game's resource size table to fit. The game accepts it on the console, but the textures then take about 1.8 times
  the memory inside the game, and the the forest load ran the console's pool dry.

`scan` reports exact duplicates and flat-colour textures. It changes nothing.

## The store

`<store>/<key>.bc7`, key = 16 lower-case hex digits of CityHash64 (the emulator's own `src/common/cityhash.cpp`,
compiled into the tool) over the texture's guest bytes: its data in the BNTX from the first byte of the base level
of layer 0, block-linear as stored, `CalculateGuestSizeInBytes` long. That length is computed after the emulator's
code and equals the file's image size for all 11,739 ASTC textures of the game.

Little endian:

| Field | |
|---|---|
| `char magic[8]` | `PS5BC7T1` |
| `u32 width, height, depth, layers, levels` | of the base level, as the ASTC source |
| `u32 guest_bytes` | the length hashed |
| `u64 guest_hash` | the key |
| `levels` x (`u64 offset`, `u64 size`) | from the start of the file; a level holds all its layers, one after another |
| data | per layer of each level: 4x4 BC7 blocks row by row, no swizzle, no padding |

- The decoded RGBA keeps ASTC's channel layout (a normal map stays X in red, Y in alpha), so the game's channel
  mapping applies unchanged. Nothing is converted between sRGB and linear.
- Channels the shader cannot see cost nothing: the channel selector of the BNTX says which are read; unread alpha
  is stored opaque and unread colour channels copy red. Where alpha is read, a fully opaque block decodes to
  exactly 255.
- Textures with the same guest bytes share one file, encoded for every channel any of them is read through.
- Each level and layer is decoded from its own ASTC data (ARM astcenc) and encoded by bc7e at "very slow" with
  plain mean-square error (on this game it measured better than "slowest").
- Before a file is written, every level is decoded back with a different decoder (texture2ddecoder) and compared
  with the decoded source. The PSNR goes to the log `<store>.jsonl`; under 25 dB counts as a failure.
- Restartable: a file that exists with the right header and length is skipped; delete a file to redo it.

## Setup

Python 3.14 (`compression.zstd`) with `numpy`, `astc-encoder-py` and `texture2ddecoder`; `ispc` and `g++` for the
encoder library.

```sh
./build.sh    # fetches bc7enc_rdo (pinned, checksum verified) into ~/.cache/texture-store and builds libbc7tex.so
```

## Use

```sh
texture_store.py store   --game <romfs> --out <mods>/ps5-bc7-store                  # every ASTC texture
texture_store.py store   --game <romfs> --out <mods>/ps5-bc7-store --first the forest Player_Child   # those files first
texture_store.py store   --game <romfs> --out <mods>/ps5-bc7-store --only MaterialAlb Tex/Foo_Nrm.bntx.zs @list.txt
texture_store.py scan    --game <romfs> --report <somewhere outside a repository>/scan.json
texture_store.py convert --game <romfs> --out <mods>/ps5-bc7/romfs [--only ...] [--untouched]
```

On the console the store lives at `/data/lichii-new/data/lichii/texture-store/<title id>/`.

## The romfs mod, for the record

`convert` rewrites each ASTC file: BC7, or BC5 for normal maps (told apart by channel use: the selector reads red,
alpha, 0, 1; 4,892 textures, 4,845 of them named `_Nrm`), block-linear again for 4x4 blocks, with every size and
offset that depends on it fixed. Outputs are plain zstd frames at level 22 with the window capped at 8 MiB (the
largest the game's own files use). `--untouched` also recompresses the files without ASTC, which gains 0.06%: the
game's files are already packed about as hard as zstd goes. Lichii lays the mod over the game from
`/data/lichii-new/data/lichii/load/<title id>/<mod name>/romfs/`.
