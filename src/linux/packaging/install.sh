#!/bin/sh
# Installs Ombra for this user, under ~/.local. No root. `./install.sh --remove` takes it out again
# and leaves clips and settings alone.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
prefix="$HOME/.local"
id=io.github.zyrecx.Ombra
bin="$prefix/bin"
apps="$prefix/share/applications"
icons="$prefix/share/icons/hicolor"
units="$prefix/share/systemd/user"

refresh() {
    systemctl --user daemon-reload 2>/dev/null || true
    if [ -e "$icons/icon-theme.cache" ]; then gtk4-update-icon-cache -q -f -t "$icons" 2>/dev/null || true; fi
}

if [ "${1:-}" = "--remove" ]; then
    systemctl --user disable --now ombra 2>/dev/null || true
    [ -x "$bin/ombra" ] && "$bin/ombra" stop >/dev/null 2>&1 || true
    rm -f "$bin/ombra" "$bin/ombra-ui" "$apps/$id.desktop" "$icons/scalable/apps/$id.svg" "$units/ombra.service"
    refresh
    echo "Ombra is removed. Clips and settings were kept."
    exit 0
fi

missing=$( { ldd "$here/ombra"; ldd "$here/ombra-ui"; } 2>&1 | grep -E 'not found' | sort -u || true)
if [ -n "$missing" ]; then
    echo "These libraries are missing, or are another version than this build needs:" >&2
    echo "$missing" >&2
    echo "On Arch, CachyOS and the like, update the system, then:" >&2
    echo "  sudo pacman -S --needed ffmpeg libpipewire wayland gtk4 gtk4-layer-shell librsvg" >&2
    echo "On other systems, build it from source: src/linux/README.md in the repository." >&2
    exit 1
fi

mkdir -p "$bin" "$apps" "$icons/scalable/apps" "$units"
install -m755 "$here/ombra" "$here/ombra-ui" "$bin/"
sed "s#@CMAKE_INSTALL_FULL_BINDIR@#$bin#" "$here/$id.desktop.in" > "$apps/$id.desktop"
sed "s#@CMAKE_INSTALL_FULL_BINDIR@#$bin#" "$here/ombra.service.in" > "$units/ombra.service"
install -m644 "$here/$id.svg" "$icons/scalable/apps/$id.svg"
refresh
echo "Ombra is installed. Open it from the app menu, or run: $bin/ombra-ui"
echo "To start it at login: systemctl --user enable --now ombra"
