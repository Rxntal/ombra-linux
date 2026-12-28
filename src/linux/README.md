# Ombra for Linux

Instant replay and recording on Linux, using the Windows version's buffer, MP4 writer, markers and
JSON (`src/ombra/`) unchanged. `compat/` implements the few Win32 calls those files make; the rest
of this folder is Linux's own.

| Part | File |
|---|---|
| Screen, without a dialog (Hyprland, Sway, niri, COSMIC) | `capture_wayland.cpp`, ext-image-copy-capture-v1 |
| Screen, through the desktop's picker (GNOME, KDE) | `capture_portal.cpp`, xdg-desktop-portal and PipeWire |
| Sound | `audio.cpp`, PipeWire |
| Encoding: NVENC, VAAPI, x264 | `encoder.cpp`, FFmpeg's libavcodec |
| Constant frame rate, rebuilding after faults | `pipeline.cpp` |
| Clips, recordings, crash recovery | `engine.cpp` |
| Control socket, `protocol.h`'s public API | `server.cpp` |
| The `ombra` command | `main.cpp` |
| The window, `ombra-ui` | `ui/`, GTK 4 and libadwaita |

## Build

Arch: `sudo pacman -S --needed base-devel cmake ninja ffmpeg libpipewire wayland wayland-protocols libadwaita`

```sh
cmake -B build/linux -G Ninja -DCMAKE_INSTALL_PREFIX=$HOME/.local
cmake --build build/linux
build/linux/src/linux/ombra-tests     # needs no screen, sound or GPU
cmake --install build/linux
```

`-DOMBRA_UI=OFF` leaves out the window, and GTK with it.

## Use

```sh
ombra start                 # or: systemctl --user enable --now ombra
ombra clip                  # save the replay
ombra record toggle         # start or stop a recording
ombra status
ombra-ui                    # the window
```

`ombra help` lists the rest. Hotkeys are the desktop's to bind; in Hyprland:

```
bind = ALT, F10, exec, ombra clip
bind = ALT, F9, exec, ombra record toggle
bind = ALT, Z, exec, ombra-ui --toggle
```

Settings are in `~/.config/ombra/config.json`, with the Windows version's keys where both have them
(`settings.h`). The log is `~/.local/state/ombra/ombra.log`. `OMBRA_HOME=<folder>` runs a separate
instance with everything in that folder.

## Not there yet

- Add-ons, the in-game overlay, sound per app, recording a single window or only games, HDR, a tray icon.
- Frames pass through system memory, which costs more CPU than the Windows version. Handing the
  compositor's DMA-BUFs to the encoder would avoid it.
- Games are recognised on Hyprland and Sway only; elsewhere clips go to the Desktop folder.
- A rotated monitor is recorded unrotated.

Tested on Hyprland with an NVIDIA GPU. The portal route and VAAPI (AMD, Intel) are written but
have not been run on real hardware yet.
