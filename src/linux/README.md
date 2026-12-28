# Ombra for Linux

Instant replay and recording on Linux, using the Windows version's buffer, MP4 writer, markers and
JSON (`src/ombra/`) and its whole overlay (`src/ombra-ui/`), all unchanged. `compat/` and `ui-port/`
implement the Windows calls those files make, so a change to the overlay reaches both systems; the
rest of this folder is Linux's own.

| Part | File |
|---|---|
| Screen, without a dialog (Hyprland, Sway, niri, COSMIC) | `capture_wayland.cpp`, ext-image-copy-capture-v1 |
| Screen, through the desktop's picker (GNOME, KDE) | `capture_portal.cpp`, xdg-desktop-portal and PipeWire |
| Sound | `audio.cpp`, PipeWire |
| Encoding: NVENC, VAAPI, x264 | `encoder.cpp`, FFmpeg's libavcodec |
| Constant frame rate, rebuilding after faults | `pipeline.cpp` |
| Clips, recordings, crash recovery | `engine.cpp` |
| Control socket, `protocol.h`'s public API | `server.cpp` |
| What the overlay asks of the engine | `engine_overlay.cpp` |
| Which game runs, and its folder | `games.cpp`, `desktop.cpp` |
| Shortcuts (Hyprland) | `hotkeys.cpp` |
| Notifications | `toast.cpp`, drawn by `ombra-ui --toast` |
| The `ombra` command | `main.cpp` |
| Direct2D, DirectWrite and DirectComposition over Cairo and Pango | `compat/gfx.cpp` |
| The overlay's window, over GTK 4 and layer-shell | `ui-port/winhost.cpp` |
| Clip player, frame-exact trim, thumbnails | `ui-port/` |

## Build

Arch: `sudo pacman -S --needed base-devel cmake ninja ffmpeg libpipewire wayland wayland-protocols gtk4 gtk4-layer-shell librsvg`

```sh
cmake -B build/linux -G Ninja -DCMAKE_INSTALL_PREFIX=$HOME/.local
cmake --build build/linux
build/linux/src/linux/ombra-tests     # needs no screen, sound or GPU
cmake --install build/linux
```

`-DOMBRA_UI=OFF` leaves out the overlay, and GTK with it.

## Use

```sh
ombra start                 # or: systemctl --user enable --now ombra
ombra clip                  # save the replay
ombra record toggle         # start or stop a recording
ombra status
ombra screenshot
ombra-ui                    # the overlay
```

`ombra help` lists the rest. On Hyprland the engine binds the shortcuts chosen in Settings >
Shortcuts while it runs. Elsewhere, bind these commands in the desktop's own settings, as in:

```
bind = ALT, F10, exec, ombra clip
bind = ALT, F9, exec, ombra record toggle
bind = ALT, Z, exec, ombra-ui --toggle
```

Settings are in `~/.config/ombra/config.json`, with the Windows version's keys where both have them
(`settings.h`). The log is `~/.local/state/ombra/ombra.log`. `OMBRA_HOME=<folder>` runs a separate
instance with everything in that folder.

## Not there yet

- Add-ons, HDR, a tray icon, Auto-Tune, the update check. Crash reports are never sent.
- The overlay shows in recordings of the screen it is on.
- Shortcuts bind themselves on Hyprland only.
- Without layer-shell (GNOME) the overlay is an ordinary fullscreen window, and notifications are the
  desktop's own.
- Recording one window, or only the game's, needs Hyprland. Games are recognised on Hyprland and Sway
  only; elsewhere clips go to the Desktop folder.
- Frames pass through system memory, which costs more CPU than the Windows version. Handing the
  compositor's DMA-BUFs to the encoder would avoid it.
- A rotated monitor is recorded unrotated.

Tested on Hyprland with an NVIDIA GPU. The portal route and VAAPI (AMD, Intel) are written but
have not been run on real hardware yet.
