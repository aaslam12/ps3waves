# ps3waves

A recreation of the PlayStation 3 XMB (XrossMediaBar) wave background, as a window or a live
Wayland wallpaper. The wave's motion, deformation and shading were worked out from the PS3's own
SPU and RSX shader programs; the colours, lookup tables and parameters are read from the PS3
firmware's resource file at runtime (or approximated if you don't supply it).

> Not affiliated with Sony. This is an independent, from-scratch program; it contains no Sony code
> or data. "PlayStation", "PS3" and "XrossMediaBar" are trademarks of their respective owners. See
> [NOTICE](NOTICE).

## Status

Tested only on **Hyprland** (Arch Linux, NVIDIA). The wallpaper uses the standard
`wlr-layer-shell-unstable-v1` protocol, so other wlroots-based compositors (sway, river, Wayfire)
should work, but they are untried. Window mode works on any system with OpenGL 3.3.

## Build

Dependencies: GLFW 3, GLEW, zlib, OpenGL 3.3, and (for the wallpaper) wayland-client, wayland-egl,
EGL, wayland-protocols and wayland-scanner.

- Arch: `pacman -S glfw glew zlib wayland wayland-protocols egl-wayland`

```sh
make
```

This produces `./ps3waves`.

## Run

```sh
./ps3waves                         # a window, current month and time of day
./ps3waves --month 8 --hour 21     # pick a month (1-12) and hour (0-24)
./ps3waves --fullscreen
./ps3waves --wallpaper             # run as a Wayland desktop wallpaper
./ps3waves --screenshot out.ppm --at 12   # render one frame at t = 12 s and exit
./ps3waves --help                  # all options, grouped
```

Window keys: **←/→** change month, **↑/↓** change hour, **F** fullscreen, **Esc** quit.

## Wallpaper

`--wallpaper` draws the wave as the desktop background on a wlroots-style Wayland compositor, one
layer-shell surface per output, behind all windows, with click-through input. Stop any other
wallpaper daemon on those outputs first.

On Hyprland, add to `hyprland.conf`:

```
exec-once = ps3waves --wallpaper
```

Other launch methods (Lua autostart, a systemd user unit) are in [`examples/`](examples/).

**Multiple monitors.** All outputs are laid out in millimetres (physical sizes from `wl_output`,
placed flush where they touch) and share one camera, so the wave is the same physical size on every
screen and a ribbon leaving one monitor continues on the next. All outputs draw the same instant
each frame.

## Configuration

Every option is also a config key in `~/.config/ps3waves/config` (or `--config FILE`). A command-line
flag overrides the file; the file overrides the built-in defaults. The wallpaper re-reads the file
within about half a second of saving, so edits apply live. A fully commented template is in
[`examples/config.example`](examples/config.example). A few of the keys:

```
colour = daily          # original | daily | daily-gradient | daily-flat | 1-12 (window default: original, wallpaper: daily)
colour_skip = 10,11     # month palettes to leave out of "daily" and "original"
fps = 60                # wallpaper frame cap (0 = the monitors' refresh rate)
extend = 0.6            # continue the wave past its ends, for wide desktops
msaa = 4                # anti-aliasing of the wave (0 = off)
fit_ribbon = 1          # 1: span the whole desk; 0: largest panel shows the exact PS3 picture
output DP-1 size_mm = 600 340   # correct a monitor's reported physical size
```

## Firmware data (optional)

For the exact PS3 colours and parameters, ps3waves can read the firmware resource file `lines.qrc`.
**This file is not distributed here** — you supply your own from a PS3 firmware image or an RPCS3
install, where it lives at `dev_flash/vsh/resource/qgl/lines.qrc`. Without it, ps3waves runs with
built-in approximations (the wave geometry itself needs no firmware data).

ps3waves looks for the file in this order:

1. `--qrc PATH`, or `qrc = PATH` in the config
2. `~/.local/share/ps3waves/lines.qrc` (`$XDG_DATA_HOME/ps3waves/lines.qrc`)
3. `firmware/lines.qrc` next to the executable

`make firmware QRC=/path/to/lines.qrc` copies your file into place (2).

From it the program takes the monthly day/night backgrounds, the background shader (translated from
the firmware's `.fpo` to GLSL at load time), the fresnel lookup table, and the brightness, HDR,
cloth and timing values. See [docs/REVERSE_ENGINEERING.md](docs/REVERSE_ENGINEERING.md) for the
format and what is still approximate.

## Install

```sh
sudo make install                 # PREFIX=/usr/local by default
sudo make install PREFIX=/usr     # system package layout
make uninstall
```

## Repository layout

- `src/` — the renderer (window + Wayland backends, firmware loader, shader translators)
- `examples/` — `config.example`, a systemd user unit, Hyprland autostart notes
- `tools/` — analysis tools used while reverse-engineering: `extract_qrc.py` unpacks a `.qrc`;
  `spu_disasm.py`, `rsx_fp_disasm.py`, `rsx_vp_disasm.py` disassemble the SPU program and the RSX
  `.fpo`/`.vpo` shaders; `rsx_capture/` reads RPCS3 RSX frame captures
- `docs/REVERSE_ENGINEERING.md` — how the wave was decoded

## Licence

GPL-3.0-or-later. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
