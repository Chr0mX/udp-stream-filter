# Colour — OBS UDP Stream Filter

OBS Studio filter that captures a (optionally cropped / downscaled) region of a
source, JPEG-encodes it on a background thread, and sends it over UDP using a
chunked wire protocol compatible with Axiom’s `udp_receiver.py`.

Two separate plugins, each with its own installer and DLL (install either or both):

- **Colour** (`Colour-<version>-installer.exe`): filter **UDP Stream (Colour)**,
  the 320/640 inference crop stream. Unchanged from 1.2.0.
- **ColourHUD** (`ColourHUD-<version>-installer.exe`): filter **UDP Hud (Colour)**,
  the OCR crop stream, optional game ROI stream and weapon detector.

## Features

- Enable/disable streaming without removing the filter
- Target host as IPv4, IPv6, or hostname (Apply button applies address changes
  without recreating the socket on every keystroke)
- Configurable UDP payload size (Wi‑Fi-safe 1200 through LAN 60000)
- JPEG quality + Max FPS cap (default 120)
- Crop presets: 160 / 320 / 416 / 512 / 640, or custom size + anchor
- Optional encode-time downscale after crop
- Green crop overlay on the OBS preview
- Measured FPS / bitrate / drop / error stats (Refresh button; also logged
  every ~5s while streaming)
- Optional XUDP timestamp trailer after JPEG EOI (backward-compatible with
  receivers that only `imdecode` the assembled bytes)

## Install (Windows)

1. Download the installer from a [release](https://github.com/Chr0mX/udp-stream-filter/releases)
   or a CI artifact.
2. Run the installer (installs into
   `%ProgramData%\obs-studio\plugins\Colour\`, with `Colour.dll` directly in
   that folder and resources in `data\` — the current OBS plugin layout; the
   old `bin\64bit` layout is flagged Legacy by newer OBS versions. The
   installer also removes files from older layouts.)
3. Restart OBS Studio.
4. On a source: **Filters → + → UDP Stream (Colour)**.

Portable OBS installs ignore ProgramData; copy the same `Colour` folder to
`<obs root>\plugins\Colour\` (containing `Colour.dll` and `data\`).

## Typical setup with Axiom

1. On the receiving machine, start Axiom’s UDP capture on port **5600**.
2. In the filter: set **Target Host** to that machine’s IP/hostname, port
   `5600`, click **Apply Target Address**.
3. Pick a crop preset (or custom crop) matching your detection input size.
4. Enable **Show Crop Overlay** to position the region on the preview.
5. Tick **Enable UDP Streaming**.
6. Use **Refresh Stream Stats** to confirm FPS / bitrate / errors.

## Wire protocol

Each UDP datagram:

| Field | Size | Endian | Meaning |
|---|---|---|---|
| `frame_id` | 4 | BE | Increments per source frame |
| `total_size` | 4 | BE | Total payload bytes across chunks |
| `chunk_index` | 2 | BE | 0-based chunk index |
| `total_chunks` | 2 | BE | Chunks in this frame |
| `chunk_size` | 2 | BE | Payload bytes in this packet |
| payload | `chunk_size` | — | JPEG bytes (+ optional trailer) |

Optional **XUDP** trailer (14 bytes) may follow the JPEG EOI inside the
assembled payload: magic `XUDP`, version `1`, flags `0`, unix-ms timestamp
(uint64 BE). JPEG decoders stop at EOI, so older receivers remain compatible.

## Build

See the [OBS Plugin Template wiki](https://github.com/obsproject/obs-plugintemplate/wiki)
for toolchain setup. This project additionally needs OpenCV (`core`,
`imgproc`, `imgcodecs` with JPEG):

- **Windows CI / local**: vcpkg manifest (`vcpkg.json`), static triplet
  `x64-windows-static`
- **Ubuntu**: `libopencv-dev`
- **macOS**: Homebrew `opencv`

```bash
# Unit tests (no OBS/OpenCV required)
g++ -std=c++17 -o udp_stream_tests tests/test_udp_stream_util.cpp
./udp_stream_tests
```

## Versioning

`buildspec.json` `version` is the single source of truth for the plugin DLL,
archives, and installer. Release tags of the form `1.2.3` overwrite that field
in CI before packaging.

## UDP Hud (Colour) filter (ColourHUD plugin)

A second filter, in its own plugin (ColourHUD, Windows and Linux) (**Filters → + → UDP Hud (Colour)**).
It does not change **UDP Stream (Colour)** or its 320/640 streams; use both on
the same source if you want the aim stream and the HUD streams together.

One filter sends up to two independent JPEG-over-UDP streams (same wire
format as above) and runs the weapon detector. The original video always
passes through untouched.

**Shared settings** (one set for everything below): Target Host, JPEG Quality,
UDP Payload Size and the **Apply Target Address** button. Only the ports and
FPS caps are per stream, because Axiom listens on a different port for each.

- **OCR stream** (for Axiom's V1 OCR, default port **5602**): fixed crop
  `X1=1500, Y1=954, X2=1869, Y2=1057` (source pixels, 1080p reference), default
  2 FPS. Invalid or inverted coordinates fall back to that default. If the
  source is smaller than the crop, the crop is clamped/shifted to fit.
- **ROI stream** (optional, off by default; default port **5601**, the port of
  Axiom's HUD V2 receiver): pick a game from the dropdown, own FPS cap
  (default 10). Native pixels only, no colour processing. A game with no ROI
  keeps the stream off and logs a line.
- Frame rate is gated per stream inside the render callback without blocking,
  so neither stream delays the other or OBS video.

### game.json (ROI presets)

A flat JSON object: game name → `"x1,y1,x2,y2"` in source pixels, or `""` for a
game with no ROI. See `examples/game.json`.

```json
{
  "Apex Legends": "1490,900,1870,1080",
  "Valorant": "",
  "Example Game": "100,200,500,400"
}
```

Built in: Apex Legends and Valorant. A file entry with the same name replaces
the built-in one; a missing or invalid file only logs a warning.

### Weapon, scope and attachment detection

The plugin has no OCR engine. Axiom reads the weapon text and sends it back as
plain-text UDP lines to the **Detector Listen Port** (default **5604**, enable
it in the filter):

```
ocr1: R-301 Carbine | 2x HCOG Bruiser | Extended Mag, Stock
ocr2: VK-47 Flatline
```

Format: `ocr1:` or `ocr2:`, then `weapon | scope | attachment, attachment`.
Scope and attachments are optional. Detection is separate from the frame loop
(`src/weapon_detect.h`): each text is matched to a catalogue by name, ignoring
case and punctuation, or by fuzzy match with a confidence score.

- Matches below **Min Match Confidence** are ignored; the last good state stays.
- A *different* weapon must repeat **Confirmations Before Weapon Switch** times
  before the state changes, so one misread cannot flip the aim lead.
- After **Forget State After** seconds without a usable line the state becomes
  unknown and the aim lead falls back to "unknown".

### Aim lead inputs (weapon_profiles.json)

The catalogue and the numbers come straight from **Axiom's
`weapon_profiles.json`** (Auto Weapon Profile): point **Weapon profiles file**
at it. See `examples/weapon_profiles.json`.

```json
{
  "weapons": { "Kraber": { "projectile_speed_mps": null, "gravity_mps2": null } },
  "optics":  { "2x HCOG Bruiser": 2, "4x-8x Variable Sniper": 8 }
}
```

`compute_aim_lead()` (`src/aim_lead.h`) maps the detected state to
`projectile_speed_mps`, `gravity_mps2` (both `null` when unknown, so Axiom keeps
using its manual settings) and `zoom` (from the detected optic, 1 if unknown).
ocr1 is wired first and ocr2 uses the identical function. Enable **Send aim
lead to target host** to send `AIMLEAD ocr1 ...` text datagrams (on change, and
once a second) to the shared host, port **5603** by default; the text is
identical to what the OBS log shows. Attachments are detected and logged but
`weapon_profiles.json` has no attachment data, so they do not change the lead.

### Diagnostics (OBS log)

Each stage logs on its own, so you can check them independently:

- `[weapon-hud:ocr] status: ... fps, ... kbps` and `[weapon-hud:roi] status: ...`
  every ~5 s while streaming: per-stream FPS, bitrate, drops, errors.
- `[weapon-hud] detected: ocr1 valid=1 weapon=R-301 Carbine (conf 1.00) scope=2x HCOG Bruiser ...
  -> projectile_speed_mps=null gravity_mps2=null zoom=2.0 source=weapon:R-301 Carbine` whenever the detected
  state changes.
- `[weapon-hud] diag: listener port=5604 observe=NNus | ocr1 ... | ocr2 ...`
  every 5 s: detector timing (microseconds per observation), the current
  ocr1/ocr2 state with confidence and age, and the resulting aim lead.

In Axiom: Capture → UDP Stream → **OCR UDP Stream** (needs *Weapon Detection*
set to V1 OCR) with the same port.
