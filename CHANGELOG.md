# Changelog

## 1.5.0
### Added
- Stream-only effects for the main UDP stream: sharpen, brightness, contrast,
  saturation and gamma, run on the GPU. OBS preview and output are unchanged.

## 1.4.1
### Fixed
- The OBS render thread no longer waits on the network. DNS lookup and socket
  setup moved to the encode thread, and frames are sent without holding a lock.
- HUD / OCR port changes take effect at once (no Apply needed).
- A frame captured before streaming was switched off is no longer sent when it is
  switched back on.

### Changed
- The render thread only copies the captured pixels. Colour conversion, resize
  and JPEG encode run on the encode thread.
- One-slot "latest frame wins" handoff with reused buffers, so a steady stream
  no longer allocates per frame on either thread.
- GPU staging surfaces are freed after 5 seconds with streaming off.
- Apply Target Address now resolves in the background; use Refresh Stream Stats
  to see the result.

## 1.4.0
### Changed
- **ColourHUD is merged into Colour, as one filter.** One plugin (`Colour`, one
  DLL, one installer) with the single filter **UDP Stream (Colour)**. The HUD /
  OCR crop stream (default port 5602, off by default) is now a section in that
  filter's settings, with its own port, crop and FPS cap, and shares Target
  Host, JPEG Quality and Payload Size with the main stream. The main filter id
  and its settings are unchanged. The old **UDP Hud (Colour)** filter id stays
  registered but hidden, so scenes saved with it keep working. The `ColourHUD`
  installer is discontinued; installing Colour removes an old `ColourHUD` plugin
  folder. An old "UDP Hud (Colour)" Add/Remove Programs entry may remain and can
  be uninstalled.

## 1.3.0
### Added
- New plugin **ColourHUD** with the filter **UDP Hud (Colour)**, installed next
  to **Colour** (own DLL, own folder, own installer
  `ColourHUD-<version>-installer.exe`): OCR crop stream (default port 5602)
  with its own FPS cap, target host, JPEG quality and payload size.
- Status log lines.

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
