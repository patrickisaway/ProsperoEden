# Performance overlay and frame generation

Built and linked for the PS5 on 2026-11-18. **Neither has run on the console yet**: both are off by default until
they have.

## Performance overlay

Settings > Graphics > Performance Overlay (`perf_overlay`), or Touchpad + R1 in a game. One line in the corner, as
ProsperoEden draws it:

    VLK 4K F30 S100 W41     backend, output size, game frames a second, emulation speed %, the last second's
                            longest frame in ms
    4K F30 G30 S100 W41     with frame generation: G, the frames a second it adds

- The figures: `EmuWindowPS5::OnFrameDisplayed` (`ps5/src/main.cpp`), on the GPU thread once a game frame.
- The drawing: `WindowAdaptPass::Draw`, after the layers, with `perf_overlay.vert/.frag` and the 3x5 glyph table in
  `renderer_vulkan/present/perf_overlay.h`. No font, no texture. It is drawn into screenshots too.
- It shows no memory figure; that stays in the log.

## Frame generation

Lichii's own frame generation path (`ENABLE_LSFG`, off in the PS5 build until now) compiles for the PS5 as it is.
It brings the pacer that fills up to a target rate, and a built-in generator (optical flow interpolation).

Settings > Graphics:

| Row | Setting | On the console |
|---|---|---|
| Enable Frame Generation | `frame_gen` | Off by default |
| Frame Generation Type | `frame_gen_type` | MihawkGen (neural), the default, or Optical Flow Interpolation (built-in). Lossless Scaling's and NVIDIA's are not offered |
| Target Frame Rate | `frame_gen_target_rate` | 60 by default; the row steps 0, 60, 120. 0 fills by the multiplier instead |
| Frame Generation Multiplier | `frame_gen_multiplier` | 2 to 4, used when the target is 0 |

### MihawkGen

- Built from a `PS5_MihawkGen` checkout beside this repository, unmodified, at the revision `ps5/tools/build.sh`
  pins (`c57232a`). Without that checkout the title builds with the built-in generator only.
- Its sources call Vulkan through volk; `mihawkgen_bridge.cpp` loads volk's pointers from the renderer's driver
  entry and is the only unit that sees both. `MihawkGenChain` keeps the last two presented frames in R8G8B8A8,
  has the network write the frame between them, and blits it into the present frame.
- The network's weights (`network.fgw`, 1.7 MB) are copied into the title's folder (`mihawkgen/`) at link time.
  If they are missing or the network cannot be made, the built-in generator is used and the log says so.

## To check on the console

1. The overlay draws, in the right place, at 1080 and 2160 lines, and its figures agree with the log's.
2. Frame generation on with the built-in type: the picture is right and the overlay's G is above 0.
3. The MihawkGen type: the log's "MihawkGen: the network is ready" line, the picture, and what a generated frame
   costs. Lichii runs the field at about 24 fps, so a 60 fps target means one or two generated frames for each
   real one, each at the output size.
4. Memory: four generated images and two kept frames at the output size, plus the network's own, in a pool with
   1.5-2 GB free.
