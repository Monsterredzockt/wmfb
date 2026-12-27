# wmfb

A native file browser for Window Maker, built with C and WINGs in the same style as `wmdconfigurator`.

## Features (MVP)

- **Native Window Maker UI**: Uses standard WINGs widgets, system gray reliefs (`WRSunken`, `WRRaised`, `WRGroove`), and your configured WPrefs/WMGLOBAL fonts and colors.
- **Navigation**: Back, Forward, Up, Home, Refresh, editable path bar with `~` expansion, resizable layout, and optional start directory argument (`./wmfb /path`).
- **Places sidebar**: Automatically discovers `Home`, standard user directories (`Desktop`, `Dokumente`/`Documents`, `Downloads`, `Bilder`/`Pictures`, `Musik`/`Music`, `Videos`), `/`, `/tmp`, and mount points under `/mnt`, `/media`, `/media/$USER`, and `/run/media/$USER`.
- **Sorting & visibility**: Directories grouped first, sort by name/size/date/type, toggle hidden files (dotfiles).
- **File operations**: Open files via detached `xdg-open`, create folder, rename, copy, cut & paste (move with cross-device fallback), delete (with symlink-safe confirmation), and a properties dialog (`Info`).
- **No AI-generated icons**: Uses clean Unix/NeXTSTEP-style text markers (`[DIR]`, `[LNK]`, `[EXE]`) without any generated image assets.

## Build

Requires `gcc`, `make`, `pkg-config`, `libwings-dev`, `libx11-dev`, and `xdg-utils` (at runtime for opening files).

```sh
make
./wmfb
```

You can also pass a starting directory:

```sh
./wmfb ~/Downloads
```

To remove build artifacts:

```sh
make clean
```

## Keyboard Shortcuts

| Shortcut | Action |
| --- | --- |
| `Alt+Left` / `Alt+Right` | Back / Forward |
| `Alt+Up` / `BackSpace` | Parent directory |
| `Ctrl+L` | Focus path bar |
| `Ctrl+H` | Toggle hidden files |
| `Ctrl+R` / `F5` | Refresh directory and places |
| `Ctrl+Shift+N` | New folder |
| `F2` | Rename selected entry |
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` | Copy / Cut / Paste |
| `Delete` | Delete selected entry |
| `Ctrl+I` | Properties dialog |
| `Return` | Open selected entry / navigate to path bar |

## Project Layout

- `src/main.c` — WINGs interface, layout resizing, event handlers, dialogs, and shortcuts
- `src/fs_ops.{h,c}` — Directory reading, sorting, path utilities, file operations, detached `xdg-open`, and formatting helpers
- `src/history.{h,c}` — Back/Forward navigation history stack
- `src/places.{h,c}` — Sidebar places and mount point discovery
