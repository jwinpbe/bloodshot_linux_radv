<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/brand/bloodshot-dark.svg">
    <img alt="Bloodshot" src="docs/brand/bloodshot-light.svg" width="400">
  </picture>

**Bloodshot for Linux · AMD RADV**

[Build](#build-from-source) · [Linux support](#linux-support) · [Benchmark](#benchmark) · [Example films](docs/films.md) · [Docs](docs/)

</div>

Bloodshot compiles a film written in [Blood](https://github.com/anomalyco/blood) into a native
executable. You can ask it for a single frame, change the lighting without recompiling, or
render the whole film with sound.

This unofficial fork extends the Linux Vulkan path tracer in [Bloodshot](https://github.com/anomalyco/bloodshot).
On a Radeon 8060S, [frame 57 of Celadon](#benchmark) took 1.75 seconds to render with this fork
and 2.75 seconds with [upstream `778c7fd`](https://github.com/anomalyco/bloodshot/commit/778c7fd).
Both builds produced the same PNG.

The fork ships as source only. Anomaly doesn't maintain, endorse, or support it.
[Check where to report a problem](CONTRIBUTING.md) before opening an upstream issue.

## What changes on Linux

- When you're adjusting a small part of a shot, `--crop` and `--session` can trace just
  that region on either the CPU or GPU. [Some effects need the whole frame](#when-a-crop-still-takes-as-long-as-a-frame).
- You can use `--pick` to see how much each light contributes to a pixel and where the
  reflection ray lands. [Try it on the cup](#inspect-the-lighting).
- Upstream renders `SphereCloud3D` on the CPU. This fork also handles plain, moving,
  stretched and tinted spheres on the GPU. The [multi-mesh support](THIRD-PARTY-NOTICES.md)
  adapted from `lolwierd/bloodshot` lets one pose update move several `DynamicMesh3D` meshes.
- At a silhouette, `Air3D` applies haze in proportion to how much of the pixel the object covers.
- Bloodshot checks that the GPU finished each pass. If a pass goes missing, the render
  stops with an error so pixels from an earlier pass can't slip into the frame.

The [Linux renderer notes](ARCHITECTURE.md#linux-path-tracer) explain how the shaders,
ray traversal and recovery work, including the batch limits inherited from upstream for
integrated GPUs.

## Build from source

The official installer, Homebrew, the AUR package and `bloodshot update` all install
upstream Bloodshot. To build this fork on Linux x86_64, install the
[system packages and `wgpu-native`](docs/setup.md#linux-headless), then run these commands
from the root of this checkout.

```sh
./scripts/bloodshot setup
./scripts/bloodshot build celadon
./target/celadon --still target/cup.png --at f57
```

Open `target/cup.png`. It's frame 57 of Celadon, a two-second camera move around the rim of a
glazed ceramic cup. Use `./scripts/bloodshot render celadon` for the full film at 1080p60.

> [!NOTE]
> Bloodshot `0.1.0` targets Blood `0.0.23`. Expect breaking changes before `1.0`.
> [Setup](docs/setup.md) installs the [pinned compiler](scripts/BLOOD_SHA) locally.

<details>
<summary>Toolchain and other platforms</summary>

[install-toolchain.sh](scripts/install-toolchain.sh) supports `linux-x86_64`, `linux-arm64`
and `macos-arm64`. See [Building the standalone CLI](docs/setup.md#standalone-cli-macos-arm64-and-linux-x86_64)
if you want the CLI outside this checkout. The upstream [macOS](docs/setup.md) and
[Windows](docs/setup.md#windows-x64-headless) instructions are unchanged. Neither platform
has been tested on this fork.

</details>

### Inspect the lighting

Suppose you want a highlight in the middle of the cup. Where should you put the light?

```sh
./target/celadon --pick 960,540 --at f57 --json
```

The CPU tracer estimates that the key light supplies about 82% of the luminance at that
pixel. The glaze reflects the curved backdrop there (`reflection_hit`, instance 2).
Look at `aim_highlight` for three positions where a light would reflect into the camera.

[Celadon](src/examples/flagship/celadon.blood) exposes the roughness of the clear coat as
`glaze`. To see how a rougher glaze and a wider key light change the shot, rerender the
same frame without rebuilding. This replaces `target/cup.png`.

```sh
./target/celadon --still target/cup.png --at f57 --set glaze=0.4 --set key_width=4.8
```

<details>
<summary>How Celadon assigns the glaze to the cup</summary>

The film revolves a profile to form the cup, then applies this OpenPBR material to the mesh.

```blood
let clay = bloodshot.Material3D {
    albedo: v(0.219, 0.415, 0.36), roughness: 0.4, base_ior: 1.46
    clearcoat: 0.36, coat_roughness: table.settings.glaze, coat_ior: 1.49
}
s.instance(table.bowl, bloodshot.Transform3D {}, clay)
```

</details>

## Linux support

By default, `BLOODSHOT_TRACE=auto` uses the GPU when it can render the scene. If the scene
needs the CPU, Bloodshot tells you why and switches automatically. Set `BLOODSHOT_TRACE=wgpu`
to require Vulkan or `BLOODSHOT_TRACE=cpu` to use the CPU throughout.

| Where it runs | `Scene3D` features |
| --- | --- |
| CPU and GPU | Core path tracing and `SphereCloud3D` (plain, moving, stretched or tinted spheres) |
| CPU only | `Material3D` masks, weathering, `triplanar_scale`, `weave`, `dielectric_priority` and `specular_aa` |
| CPU and GPU | Rough glass and nested glass with equal priorities |
| CPU only | `SphereCloud3D` texture maps and per-sphere rotations |
| CPU only | `Vol3D`, `Medium3D`, `alpha_map`, `holdout`, matte and light-group AOVs |
| Requires MetalRT on macOS | `pass_reveal`, cryo fields, plume exclusion boxes and extended plume controls |
| Requires MetalRT on macOS | Camera `cats_eye`, `anamorphic_squeeze`, tilt and shift |
| Requires MetalRT on macOS | `sun_caustics` with photons, `trace_detail 2` and `temporal_merge` |

On Linux, Bloodshot warns and skips unsupported camera controls. Other MetalRT-only
features can stop the render.

### When a crop still takes as long as a frame

Celadon uses bloom, so light outside the crop can affect pixels inside it. Bloodshot renders
the whole frame first, then cuts out the requested area. Halation, lens effects, layers and
custom shaders can do the same. Look for `post_reads_full_plate` in the `--session` response.
Flat 2D shots and temporal 3D renders also use the full frame.

### Limits and known issues

- [`--pick`](skills/bloodshot/references/iteration.md#inspect-a-detail) uses the CPU. Its light
  breakdown excludes flame, fog, mist and photon caustics. It can't inspect scenes with
  `Medium3D`, `SphereCloud3D`, `alpha_map`, `holdout`, active `pass_reveal`,
  `dielectric_priority` or rough transmissive glass.
- Transparent shadows can come out too dark where glass objects overlap. Both this fork
  and upstream `778c7fd` fail the same [absorption test](src/host/tests/pathtrace_optics_tests.blood#L204)
  on Linux.
- If the driver reports a lost GPU device, Bloodshot can create a fresh one on the next
  render. If the loss happens while `wgpu-native` submits work or checks for completion,
  the process can abort. In that case, restart the render.

## Benchmark

We rendered frame 57 of Celadon at 1920×1080 with 48 samples per pixel on the Vulkan
backend. The first row includes process startup. The second measures another render
with the scene already loaded. Both rows show medians.

| Render | Upstream `778c7fd` | This fork | Speedup |
| --- | ---: | ---: | ---: |
| New process (`--still`) | 2750 ms | 1754 ms | 1.57× |
| Open session (`--session`) | 2595 ms | 1615 ms | 1.61× |

All 26 timed PNGs matched byte for byte. These numbers cover one frame on one machine.
Other Linux GPUs and Mesa versions haven't been tested.

| Component | Test system |
| --- | --- |
| OS | Arch/CachyOS Linux x86_64 (kernel `7.3.9-2-cachyos`) |
| CPU and GPU | Ryzen AI MAX+ 395 with Radeon 8060S (`RADV STRIX_HALO`) |
| Driver and wgpu | Mesa `26.3.2-arch3.2`, `wgpu-native` `v29.0.1.1` |
| Compiler | Blood `0.0.23` (`f3fc22cb0`) |

<details>
<summary>Reproduce the benchmark</summary>

Clone upstream beside this checkout and select the same revision.

```sh
git clone https://github.com/anomalyco/bloodshot ../bloodshot-stock
git -C ../bloodshot-stock checkout 778c7fd
```

Run `./scripts/bloodshot setup && ./scripts/bloodshot build celadon` in both checkouts.
Keep the GPU free of other workloads. Celadon sets 48 samples per pixel. Forcing `wgpu`
prevents a fallback to the CPU.

For the first row, run the command below once in each checkout to warm the caches.
Discard those times. Then time seven pairs, switching which build goes first each time.
Use the median wall time for each build.

```sh
time BLOODSHOT_TRACE=wgpu ./target/celadon --still target/cup.png --at f57 --size 1920x1080 --scale 1
```

For the second row, run the following session twice per build, alternating between builds.
Ignore the first render in each session and take the median of the remaining six
`elapsed_ms` values per build.

```sh
printf '%s\n' \
  '{"cmd":"render","at":"f57","out":"target/s0.png"}' \
  '{"cmd":"render","at":"f57","out":"target/s1.png"}' \
  '{"cmd":"render","at":"f57","out":"target/s2.png"}' \
  '{"cmd":"render","at":"f57","out":"target/s3.png"}' \
  '{"cmd":"quit"}' \
  | BLOODSHOT_TRACE=wgpu ./target/celadon --session --size 1920x1080 --scale 1
```

Compare the PNGs across checkouts with `cmp` or `sha256sum`.

</details>

<details>
<summary>Comparing CPU and GPU output</summary>

Bloodshot renders frames independently, so you can split a job or render frames out of order.
For matching pixels, keep the same backend and GPU throughout. Audio is deterministic.
On this same frame, the Linux CPU and wgpu renders differed at 1,290 of 2,073,600 pixels
(81.40 dB PSNR).

</details>

## Writing a film

[Copper Relay](src/examples/flagship/copper_relay.blood) runs for 2.5 seconds. A pin
touches a socket on beat 3. You hear a tick as the lamp begins its 64 ms fade up.
The pin, the sound and the lamp all use the same 120 BPM clock.

Run `./scripts/bloodshot render copper_relay` to see and hear it. The
[first-film guide](skills/bloodshot/references/first-film.md) walks through both examples.

<details>
<summary>Timing the lamp in Blood</summary>

This simplified version of [the lamp cue](skills/bloodshot/examples/copper_relay.blood)
returns the brightness at a given time.

```blood
fn brightness(t_ns: u64) -> f32 {
    let grid = bloodshot.BeatGrid.new(120.0)
    let contact = grid.beat_ns(3)
    bloodshot.ramp(t_ns, contact, bloodshot.ms(64))
}
```

</details>

<details>
<summary>What else can you do in Bloodshot?</summary>

These are engine capabilities across platforms. See [Linux support](#linux-support) for
the limits of the Linux path tracers.

| Task | Tools |
| --- | --- |
| Build a model | Import and export glTF/GLB, or build meshes with lathes, sweeps, lofts, splines and subdivision. Sculpt sparse SDFs up to `1024³` and bake 16-bit PBR textures and HDR environments. |
| Light and shade a shot | OpenPBR materials, dispersion, subsurface scattering, wetness, hair fibers, depth of field and shutter motion blur. Apple Silicon supports MetalRT and optional Open Image Denoise. |
| Animate a scene | Simulate water, fire, smoke, fracture and particles. Grow foliage, groom hair or rig characters with lip-sync visemes. |
| Composite and grade | Track points and planes, combine type and linear EXR plates with masks and mattes, write GPU shaders and grade with AgX or OCIO. |
| Edit and deliver | The `project` CLI supports a multitrack timeline, cuts, speed ramps and LUTs. Export H.264, HEVC, ProRes or EXR. |
| Mix audio | Synthesize foley and music, trigger samples, duck music under dialogue and master to a BS.1770-4 loudness target. |
| Check a shot | Check for clipping, overlaps and pops on the CPU before rendering. Search the API with `catalog`, inspect renders with `measure` and `qa`, and adjust exposed parameters with `--set`. |

A compiled film is typically around 5 MB. On macOS it uses system frameworks with optional
OIDN. Linux and Windows builds use `wgpu-native`, FFmpeg and system media and font libraries.

</details>

[Example films](docs/films.md) · [Filmmaking guide](skills/bloodshot/SKILL.md) · [Editing](docs/editing.md) · [Engine reference](docs/) · [Architecture](ARCHITECTURE.md) · [Glossary](docs/GLOSSARY.md) · [Style](docs/style.md) · [Rules for agents](AGENTS.md)

[MIT license](LICENSE) · [Third-party notices](THIRD-PARTY-NOTICES.md) · [Security policy](.github/SECURITY.md)
