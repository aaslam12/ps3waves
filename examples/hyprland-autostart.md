# Running the ps3waves wallpaper under Hyprland

Options live in `~/.config/ps3waves/config` (see `config.example`), so the launch command can be
just `ps3waves --wallpaper`. Pick one of the methods below.

## hyprland.conf

Add an exec-once line to `~/.config/hypr/hyprland.conf`:

```
exec-once = ps3waves --wallpaper
```

## hyprlang Lua autostart (hyprland.lua / autostart.lua)

If you drive Hyprland from Lua, run it detached so it keeps going after the autostart script
returns:

```lua
hl.exec_cmd("ps3waves --wallpaper")
```

## systemd user service

See `ps3waves.service` in this directory for a unit that starts the wallpaper with the graphical
session and restarts it if it exits.

## Notes

- `ps3waves --wallpaper` needs a wlroots-style compositor (Hyprland qualifies): it uses the
  `zwlr_layer_shell_v1` background layer.
- If `ps3waves` is not on your `PATH`, use the full path to the binary.
- Multi-monitor layout (bezel gaps, physical sizes, which panel shows the PS3 picture) is tuned in
  the config file; see the `output ...`, `fit_ribbon`, `zoom` and `shift_mm` keys in
  `config.example`.
