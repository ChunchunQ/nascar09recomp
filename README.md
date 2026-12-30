# NASCAR 09 PC

![Platform](https://img.shields.io/badge/platform-Windows%20x64-blue)

### NASCAR 09 (Xbox 360) on PC, running natively, with its online races back.

**[⬇ Download](https://nobkonline.com/nascar09/)** · **[GitHub Releases](https://github.com/ChunchunQ/nascar09recomp/releases/latest)** · **[Report a problem](https://nobkonline.com/forums/)**

NASCAR 09 never came out on PC. This port translates the Xbox 360 game code to native PC code with the
[ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) and draws it with a D3D12 renderer based on
[ReGPU](https://github.com/braaap-stututu/ReGPU). It is not an emulator.

**No game files are included:** you need your own Xbox 360 copy of NASCAR 09.

![NASCAR 09 title screen running on PC](docs/images/main-menu.jpg)

## Highlights

| | |
|---|---|
| **Native PC port**: no emulator setup, point it at your own disc image or game folder | **Online again** on the free [NOBK.Online](https://nobkonline.com) servers: custom races, room search, friends, invites, parties, leaderboards, direct connections (P2P) for less lag |
| **Any resolution**, frame rate up to **240 fps** (race speed stays the same), MSAA, anisotropic filtering | **Stats on the web**: lap times, results, monthly standings and driver pages at [nobkonline.com/nascar09](https://nobkonline.com/nascar09/) |
| **DLSS / FSR** upscaling and frame generation | **In-game panel (F1)**: settings, friends, party and server status without leaving the game |
| The game's own **graphics settings** (shadows, car detail, particles, ...), all changeable live | **Controller or keyboard**, Xbox or PlayStation button prompts, **DualSense** adaptive triggers, light bar and rumble |
| **Skip intros**, crash reports, in-game updates | Online rooms take up to **16 drivers** today; full 43-car grids are being worked on |

## Which version you need

| | |
|---|---|
| Game | NASCAR 09 (Xbox 360, Europe) |
| Title ID | `45410879` |
| `default.xex` SHA-256 | `0FBB43E48872BA4E3406363C35DE973CFA8BE451B5212647520C55AE607846C5` |

A disc image (`.iso`) works too.

## Getting started

1. Download the latest version from [nobkonline.com/nascar09](https://nobkonline.com/nascar09/) or from
   [Releases](https://github.com/ChunchunQ/nascar09recomp/releases/latest) (the same zip) and unzip it.
2. Start `nascar09.exe` and pick your game files (disc image or folder) in the first window.
3. Sign in with a free [NOBK.Online](https://nobkonline.com/register/) account to play online, or play offline.

Requirements: Windows 10 or 11 (64-bit), a DirectX 12 graphics card, a controller or keyboard.

## Problems

Post your `run.log` and `crash.txt` (next to `nascar09.exe`) in the NASCAR 09 section of the
[NOBK.Online forums](https://nobkonline.com/forums/). That is how most crashes have been fixed so far.

## Build it yourself

The zip under Releases is the full port: online play through NOBK.Online, the first-start window, the settings panel
(F1) and in-game updates. **This repository is the port without those parts**, so what you build from it runs offline:
the whole game from your own disc, with the renderer, the frame rate, the graphics settings and the fixes of the
release. See [BUILDING.md](BUILDING.md).

| Path | What |
|---|---|
| `src/` | the app, hooks and fixes (`nascar_hooks.h`), graphics switches (`nascar_gfx.h`), DualSense effects, crash reports; `src/offline/` paths and settings; `src/boot/` the boot screen's pictures, cut out of your own game files |
| `config/`, `nascar09_manifest.toml` | ReXGlue codegen configuration |
| `regpu/` | the renderer plugin for this game: boot screen, button pictures, shader list, overlay, DLSS 5 bridge |
| `third_party/ReGPU/` | ReGPU (Direct3D 12) with the changes the port needs |
| `f1-panel/` | the source of the release's settings panel, to read (not part of this build) |
| `tools/` | build scripts and helpers for disc images |

## Legal

Not affiliated with or endorsed by Electronic Arts or NASCAR. NASCAR 09 and all related marks belong to their owners.
This project contains no game code or assets. The code here is MIT licensed (see [LICENSE](LICENSE)), except
`src/boot/nascar_vp6.*`, a port of FFmpeg's VP6 decoder, which is under the LGPL 2.1 or later. Third-party parts keep
their own licences ([docs/licenses](docs/licenses)).
