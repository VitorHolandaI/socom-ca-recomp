# Performance work and what each step gave

SOCOM: Combined Assault runs at **30 FPS by design**. On an Intel Core Ultra 5 225H
(14 threads, integrated GPU) a firefight savestate went from **6 to 8 FPS** with the
plain build to **30 FPS** with the optimized runner, measured without a window.

## How the gains were reached
The same loop every time:
1. Profile a repeatable scene (savestate, no window) and take the biggest block.
2. Remove that cost: translate ahead of time, rewrite a hot routine natively, move
   work to another thread or the GPU, or stop doing work nobody needs.
3. Compare the new path with the interpreter and run the tests.
4. Measure alternated old/new pairs. No gain, or a wrong result, means it is dropped.

## How to read the numbers
- **The gains do not add up.** Each row was measured on its own date, scene and
  baseline, usually with everything before it already on.
- Runs vary a lot (one scene can read 17 to 29). Only alternated A/B pairs count.
- "Capped" means the result hit the game's 30 FPS limit, so the real gain is hidden.
- "Target 60" raises the game's own frame target (guest `0x6A1078`) to see headroom.
  Below 60 delivered frames the game runs in slow motion, so it is a test tool only.
- Every translated or native path was compared against the interpreter in-game
  (`PS2X_VU1_AOT_CHECK`, `PS2X_VU0_AOT_CHECK`, `PS2X_VU0_NATIVE_CHECK`) where the row
  says "0 mismatches". That checks against our interpreter, not against real hardware.

## VU1: vertex processing
| Step | Switch or option | Measured | Checked |
| --- | --- | --- | --- |
| Compile the microprograms ahead of time, plus texture hashing and flag shortcuts | `PS2X_VU1_AOT` and related | static scene, old meter: about 9.5 to 28.9 (see note) | 847k runs, 0 mismatches |
| Skip flags nobody reads | `PS2X_VU1_SKIP_UNREAD_FLAGS` | 19.7 to 23.5 FPS (+19%) | first version had mismatches, fixed afterwards |
| Four-lane FMAC math | `--fmac-lanes` | 25.5 to 28.4 FPS (+11%, 12 pairs) | 0 mismatches |
| Keep compiled blocks running while an EFU result is pending | `--pending-p-blocks` | firefight 26.9 to 30.0 FPS, capped | 0 mismatches, identical pictures |
| Translate MAC flag reads | `--lift-mac-reads` | close combat 24.6 to 27.0 FPS (+10%, 9 pairs) | 0 mismatches |
| Common vertex commands written in C++ | `PS2X_VU1_NATIVE` | target 60: 29.6 to 37.2 FPS (+26%, 8 pairs) | 0 mismatches |
| Extra passes (`58`, `46`) in C++ | same | target 60: 31.8 to 38.1 FPS (+20%, 8 pairs) | 0 mismatches |
| Triangle clipping moved to the GPU | `PS2X_VU1_GPU_CLIP` | firefight 24.0 to 27.0 FPS; target 60: 29.5 to 42.7 | picture compared |

Note on the first row: the meter of that date counted GS `FINISH` events, two per
game frame, so only the ratio is meaningful.

## Threads and CPU placement
| Step | Switch | Measured |
| --- | --- | --- |
| VU1 and GS work on their own thread | `PS2X_VU_GS_THREAD` | static scene 15.4 to 17.2 FPS (about +12%) |
| Third thread for the GS side, deeper queue | `PS2X_GS_THREAD`, `PS2X_VU_GS_QUEUE=4096` | not isolated |
| Pin to the performance cores on hybrid CPUs | `PS2X_PIN_PCORES` | less run-to-run swing; not isolated |

## VU0 and the game CPU thread (EE)
| Step | Switch or option | Measured | Checked |
| --- | --- | --- | --- |
| Compile the VU0 microprograms | `PS2X_VU0_AOT` | static scene 17.5 to 19.8 FPS (about +13%) | 9.9M calls, 0 mismatches |
| Four-lane math for VU0 | `generate_vu0.py --fmac-lanes` | target 60: 33.4 to 34.6 FPS (+4%, 3 pairs) | 9M+ calls per scene, 0 mismatches |
| One VU0 routine in plain C++ (point transform) | `PS2X_VU0_NATIVE`, **off by default** | target 60: 33.0 to 34.2 FPS (+3%, inside the noise) | 24.6M calls, 0 mismatches |
| Cache the next IOP timer deadline; keep the write watch off the hot path | always on | those functions left the profile (IOP share 10-12% to 6-7%); FPS inconclusive | unit tests |
| Keep the branch dispatcher's debug probes out of the hot path (one atomic add per guest branch was unconditional) | always on | dispatcher 6.0% to 2.2% of EE samples; target 60, median 50.2 to 52.0 FPS (8 pairs, ahead in 5); the GIF_STAT slot cache did not help, `advanceEeTimers` stayed near 5% | dispatch switch test; other memory-suite results unchanged |
| One scheduler reset per VU0 call; set the rounding mode directly instead of through libc | always on | rounding plus reset about 7% to 3% of EE samples; target 60, median 47.8 to 53.0 FPS (6 pairs, noisy: ahead in 4) | VU, scheduler, interrupt and vblank tests (147) |
| Skip the event mutex when the scheduler has nothing pending | always on | scheduler, timers and locks about 18% to 13% of EE samples; target 60, CPU-bound runs 41.7 to 47.2 FPS (3 pairs), all runs 45.0 to 46.0 (5 pairs) | scheduler, interrupt, vblank and VU tests (145) |
| VU0 routines generated as plain C++ on the EE registers | `generate_vu0.py --direct`, `PS2X_VU0_DIRECT` | target 60, Ryzen 5 5500X3D. Calm view after the fight: median 40.0 to 56.3 FPS (10 pairs). First 90 s with the fight: mean 34.4 to 47.4 FPS (+38%, 4 pairs) | 50.5M calls, 0 mismatches, identical pictures |
| Profile-guided optimization of the runtime and IOP | `scripts/optimize_socom.sh` | firefight 24.3 to 30.0 FPS, capped | |
| Profile-guided optimization of the **recompiled game code** | `PGO_GAME_CODE=1`, **off by default** | game code 28.6% to 18.9% of EE samples; target 60, CPU-bound runs 31.5 to 36.7 FPS (3 runs each), all runs 37.6 to 38.8 (5 pairs) | not yet played by a person |

## Graphics
The OpenGL renderer (`PS2X_GS_BACKEND=gl`) draws on the GPU and allows higher
internal resolution. Full HD (`PS2X_GL_SCALE=3`) costs little on the machine above:
firefight median 29.6 FPS against 30.0 at native resolution, with a lower minimum
(19.4 against 25.8).

Texture hashing was redone on every palette load, even with video memory untouched,
and the GL command list lost its capacity every frame. With both fixed, the GS
thread went from 12.3 to about 9.1 ms per frame (2 runs each) and four dumped
frames are identical. FPS did not move (8 pairs, median 54.3 before and 53.1
after): the EE thread was the limit.

## Frame pacing
Late vblanks were replayed after a heavy stretch, so the game sped up (33 to 49 FPS
after a 5 s freeze). It now stays at 30 (`include/runtime/ps2_vblank_pacing.h`).

## Tried and not worth keeping
- Training PGO on another scene: 27.5 against 27.2, noise.
- Committing VU1 pipelines only when something is due: 26.7 against 28.5, slower.
- Palette textures (T8/T4) resolved on the GPU: 28.56 against 28.44.
- Batching VU1 thread commands: 25.8 without against 24.7 with.
- Per-instruction flag templates: noise, code removed.
- `-march=native` with PGO: 5% slower.
- LTO on top of PGO (GCC 16): 14 pairs at target 60, mean 51.53 without against
  51.57 with, 7 wins each.

## Where it stands for 60 FPS
Latest measurement (firefight savestate, target 60, no window, 2026-12-11): median
**53 FPS** over 6 runs, from 49 to 57. About 13% short of 60 in this scene.

One scene only, and numbers drift between sessions (the same build has read 37 to
42 FPS on one day), so compare only runs made together.

### Map of 2026-12-11: threads and GPU
One 10 s sample per mode, so treat it as a picture, not a benchmark. Milliseconds of
CPU per frame:

| | Native resolution, 56 FPS | Full HD, 51 FPS |
| --- | --- | --- |
| VU1 thread | 15.4 | 15.5 |
| GS thread | 15.4 | 14.0 |
| EE thread | 10.2 | 17.8 |
| GPU busy | 15% | 41% |

The limit is no longer only the EE thread. None of these gains is measured yet:
1. **GS:** done on 2026-12-11 (see Graphics). Per-page VRAM generations are still
   possible, but the thread now has headroom.
2. **VU1:** wider SIMD in the native vertex passes.
3. **EE:** branch dispatch, timers, the rest of VU0, and the IOP on its own thread.
4. **GPU:** it has room. Moving vertex work into shaders is the big, expensive step.

## Measuring again
Tools are in [`tools/medicao/`](tools/medicao/). Run the checker before trusting any speed number, and make sure no
forgotten headless game is still running.
