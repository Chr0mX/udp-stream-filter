# Changelog

## 1.3.0
### Added
- New plugin **ColourHUD** with the filter **UDP Hud (Colour)**, installed next
  to **Colour** (own DLL, own folder, own installer
  `ColourHUD-<version>-installer.exe`): OCR crop stream (default port 5602) and
  optional game ROI stream (default port 5601, presets from `game.json`), each
  with its own FPS cap and one shared target host, JPEG quality and payload size.
- Weapon / scope / attachment detector fed by `ocr1:` / `ocr2:` text lines from
  Axiom, with confidence, confirm-before-switch and stale fallback.
- Aim-lead inputs (projectile speed, gravity, optic zoom) read from Axiom's
  `weapon_profiles.json`, shared by ocr1 and ocr2; optional `AIMLEAD` output.
- Per-stream status log lines and a detector diagnostics line.

### Changed
- **Colour** (filter **UDP Stream (Colour)**) is the same as 1.2.0.
- macOS CI builds all three unit-test programs.

## 1.2.0 - 2026-11-22

### Changed
- Windows: adopt the current OBS plugin layout
  (`%ProgramData%\obs-studio\plugins\Colour\Colour.dll` with `data\` beside
  it). The old `bin\64bit` layout is flagged Legacy by newer OBS versions and
  will stop loading. See
  <https://obsproject.com/kb/legacy-plugin-developer-info>.
- Windows installer removes files left by older layouts when installing.
- README documents the new install location and portable-mode installs.

## 1.1.0
- Previous release.
