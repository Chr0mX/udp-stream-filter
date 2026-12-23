# Colour — OBS UDP Stream Filter

OBS Studio filter that captures a (optionally cropped / downscaled) region of a
source, JPEG-encodes it on a background thread, and sends it over UDP using a
chunked wire protocol compatible with Axiom’s `udp_receiver.py`.

One plugin (**Colour**, one installer `Colour-<version>-installer.exe`) with **one
filter**, **UDP Stream (Colour)**. It sends the 320/640 inference crop stream
and, optionally, a second **HUD / OCR** crop stream (for Axiom's V1 OCR) from
the same filter.

Since 1.4.0 the separate ColourHUD plugin and installer no longer exist and the
HUD stream is a section inside the filter, not a second filter. The Colour
installer removes an old ColourHUD folder.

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

## Stream-only effects

Tick **Stream-only effects** in the filter settings to process the copy that is
sent over UDP. The OBS preview, recording and live stream are not changed.

| Setting | Range | Neutral |
|---|---|---|
| Sharpen | 0 to 2 | 0 |
| Brightness | -0.5 to 0.5 | 0 |
| Contrast | 0.5 to 2 | 1 |
| Saturation | 0 to 2 | 1 |
| Gamma (above 1 lifts mid tones) | 0.5 to 2.5 | 1 |

The pass runs on the GPU before readback. With the group unticked, or every
value neutral, it is skipped entirely. It applies to the main stream only, not
the HUD / OCR stream. Colour changes affect what Axiom's colour detection sees.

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

## HUD / OCR stream (inside UDP Stream (Colour))

At the bottom of the **UDP Stream (Colour)** settings. It does not change the
main 320/640 stream; both streams are sent from the same filter and the original
video always passes through untouched.

**Settings**: it shares Target Host, JPEG Quality, UDP Payload Size and the
**Apply Target Address** button with the main stream. Its own settings are
**Enable HUD / OCR stream**, **HUD Target Port**, the crop (X1/Y1/X2/Y2) and
**HUD Max FPS**.

- **HUD / OCR stream** (for Axiom's V1 OCR, default port **5602**, off by
  default): crop `X1=1500, Y1=954, X2=1869, Y2=1057` (source pixels, 1080p
  reference), default 2 FPS. Invalid or inverted coordinates fall back to that
  default. If the source is smaller than the crop, the crop is clamped/shifted
  to fit.
- Scenes saved with the old 1.3.5 **UDP Hud (Colour)** filter still load and
  stream (that filter id stays registered but is hidden from the Add menu).
  For new scenes use the HUD / OCR section instead.

### Diagnostics (OBS log)

Each stage logs on its own, so you can check them independently:

- `[xudp:ocr] status: ... fps, ... kbps`
  every ~5 s while streaming: per-stream FPS, bitrate, drops, errors.

In Axiom: Capture → UDP Stream → **OCR UDP Stream** with the same port.
