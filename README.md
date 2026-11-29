# x11-display-properties

A standalone X11 monitor configuration tool, forked from the display
capplet of [mate-control-center](https://github.com/mate-desktop/mate-control-center)
(itself derived from the GNOME Control Center display preferences).

## Why this fork

The original capplet depended on MATE libraries and the MATE desktop stack
for monitor handling. This fork exists to provide a reliable X11 monitor
configuration app that does not rely on any desktop environment or
desktop-environment libraries.

It talks directly to the X server through Xlib and XRandR and uses GTK only
for the user interface. It builds and runs on any X11 desktop, window
manager, or bare session.

## Features

- Visual monitor layout with drag-and-drop placement and edge snapping
- Resolution, refresh rate, and rotation per output
- Enable or disable individual monitors
- Mirror screens (clone mode)
- Primary output selection
- Automatic handling of hotplugged monitors
- Saved layouts in `~/.config/x11-display-properties/monitors.xml`
- On-screen labels identifying each output

## Dependencies

- GTK 3.22 or newer
- GLib 2.64 or newer and GIO
- Xlib and XRandR
- Meson 0.57 or newer and Ninja

No MATE, GNOME, or other desktop-environment libraries are required.

## Build

```sh
meson setup build --prefix=/usr
ninja -C build
```

Run from the build directory:

```sh
./build/src/x11-display-properties
```

Install:

```sh
sudo ninja -C build install
```

## License

GNU General Public License, version 2 or later. See [COPYING](COPYING).
