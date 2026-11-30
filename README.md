# Monivo

A compact, keyboard-oriented privacy browser built with GTK 3 and WebKitGTK 4.1. The browser core remains native C; configuration is now edited in the running application and saved between launches.

## Interface

Monivo copies qutebrowser's layout and nothing more: a thin tab bar, the page, and one status bar.

- **Tab bar** – flat tabs labelled `1: title` with a favicon and a load indicator on the left edge (blue while loading, green when done, red on error). Click selects a tab, middle-click closes it. Tabs share the width equally and the bar scrolls when there are too many.
- **Status bar** – the left side shows messages and the link under the mouse; pressing `:` turns it into the command prompt. The right side shows load/download progress, the URL (green for `https://`, red for plain `http://`), the scroll position (`[top]`, `[42%]`, `[bot]`, `[all]`) and the tab position `[1/3]`. In NoScript Strict mode scripts are off, so the scroll position shows `[--]`.

There is no address field. Press `:` in normal mode to open the command prompt and `Esc` to leave it. Supported commands are `:open URL`, `:tab-open [URL]`, `:tab-close`, `:back`, `:forward`, `:reload`, `:stop`, `:home`, `:settings`, `:disown`, `:help` and `:quit`. `Ctrl+L` opens the prompt with `open ` prefilled. Search terms after `:open` go to the configured default search engine.

`:disown` ignores terminal hangup signals and redirects standard input/output/error to `/dev/null`, allowing the GUI to remain open after its launching terminal closes. The same behavior can be requested at launch with `monivo --disown [URL]`.

| Shortcut | Action |
| --- | --- |
| `Ctrl+L` | Open command prompt with `open ` prefilled |
| `Ctrl+H` | Home page |
| `Ctrl+T` | New tab |
| `Ctrl+W` | Close tab |
| `Ctrl+Tab` / `Ctrl+Shift+<` / `Ctrl+Shift+>` | Cycle tabs |
| `Alt+Left` / `Alt+Right` | Back / forward |
| `Ctrl+R` / `F5` | Reload |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom in / out / reset |
| `Ctrl+,` | Settings |
| `:` | Open command prompt |
| `Ctrl+Q` | Quit |

NoScript and theme controls live in the settings window; the browser chrome is only the tab bar and the status bar.

## Runtime settings

Open settings with `:settings` or `Ctrl+,`. **Apply** writes the preferences and applies them immediately; no browser rebuild is needed. Timezone overrides take full effect after restarting Monivo. Preferences are stored in `$XDG_CONFIG_HOME/monivo/config.ini` (normally `~/.config/monivo/config.ini`).

The settings dialog provides:

- Search engines and the default search engine (`%s` is replaced by the query).
- Download folder and window size. Downloads ask for a save location by default; enable **Always use this path** to skip the per-download dialog and save directly into the configured folder.
- Ad blocking and multiple ABP/EasyList-style filter-file paths (one per line).
- **Adblock update** – downloads EasyList and EasyPrivacy into `~/.config/monivo/filters/`, adds them to the filter paths and applies them immediately (open tabs reload). The button is greyed out while NoScript Strict mode is on, because Strict switches JavaScript off and ads need it. To use different lists, edit `sources` in `src/adblock_update.c`.
- NoScript-style protection, with Standard and Strict modes.
- Reported timezone, preferred languages and canvas readback protection.
- Optional custom User-Agent (disabled by default; it can make fingerprinting easier).
- GTK, Qt-style, Dark, AMOLED and Light appearance presets.

**Theme note:** Monivo is still a GTK application. The Qt preset gives GTK widgets a compact Qt/Fusion-inspired appearance; it does not replace GTK with Qt.

On first launch, Monivo copies `filters/default.txt` to `$XDG_CONFIG_HOME/monivo/filters.txt` (normally `~/.config/monivo/filters.txt`). The settings dialog accepts multiple filter paths, one per line, so the files downloaded by `tools/update-lists.sh` can be enabled together. The built-in converter supports common network/domain rules, resource-type options and simple cosmetic selectors. Unsupported ABP extensions are skipped rather than executed.

## Privacy and engine hardening

- WebKit keeps its normal browser profile so regular site sessions remain usable; Intelligent Tracking Prevention (ITP) is enabled to restrict tracking-related third-party cookie use.
- Persistent HTTP-authentication credential storage is disabled.
- TLS certificate errors are not bypassed.
- WebKit subprocess sandboxing is explicitly enabled on Linux where WebKitGTK supports it.
- Site permissions (camera, microphone, location, notifications and device permissions) are denied by default.
- WebRTC, WebGL, Java, plugins, encrypted media, media capture, local storage, IndexedDB, offline app cache, modal dialogs, hyperlink auditing, DNS prefetching and page cache are disabled through WebKitGTK settings.
- File-URL cross-origin access and automatic JavaScript popups are disabled; media playback requires a user gesture.
- Canvas protection can block or perturb canvas readback; it is not an engine-level anti-fingerprinting patch and can be bypassed by some techniques.

Monivo does not embed a separately maintained WebKit fork or backport engine CVE fixes. Actual WebKit security patches come from the WebKitGTK package supplied by the operating system. Keep that package and its system libraries updated. The runtime settings above are additional hardening, not a substitute for engine updates or an OS sandbox.

## Build

Requirements: a C compiler, `pkg-config`, GTK 3, WebKitGTK 4.1 (2.38 or newer for the timezone override), libsoup 3 and GStreamer runtime plugins for media playback. Lua is no longer needed.

```sh
make build              # compile ./monivo
make run                # compile and run from the source tree
make install PREFIX="$HOME/.local"
```

For a development build, run `./monivo` from the project directory so it can find `assets/` and `filters/`. Installed builds load those assets from `${PREFIX}/share/monivo`. To launch already detached from a terminal, use `monivo --disown [URL]`; otherwise enter `:disown` while the browser is running.

## Nix / NixOS

```sh
nix build && ./result/bin/monivo
nix-build && ./result/bin/monivo
```

The Nix package tracks the system WebKitGTK package from nixpkgs, so rebuild/update the package regularly to receive engine security updates.

## Limits

WebKitGTK does not support browser WebExtensions. Ad blocking is implemented with WebKit content rules; it is not a full uBlock Origin engine. NoScript modes are global rather than per-site. The settings dialog applies browser preferences without recompiling, but changes to C source code still require a rebuild.


Inspirations and Credits

[Sakihanii](https://github.com/sakihanii/monivo-browser) for making the original browser

Qutebrowser for interface inspiration

Dillo for lightweight design and philosophy

Tor for security and privacy philosophy
