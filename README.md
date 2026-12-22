# ReedBrowser

> **If you are reading this on Forgejo, you cannot commit or do anything here, as these repositories are mirrors. Go to [https://github.com/Reedman27/reedbrowser](https://github.com/Reedman27/reedbrowser) instead.**

[![Fedora 45 build](https://github.com/Reedman27/reedbrowser/actions/workflows/fedora-build.yml/badge.svg)](https://github.com/Reedman27/reedbrowser/actions/workflows/fedora-build.yml)
[![License: AGPL-3.0](https://img.shields.io/badge/license-AGPL--3.0--only-blue.svg)](LICENSE)
[![Version](https://img.shields.io/badge/version-0.7.0-8A63D2)](packaging/reedbrowser.spec)
[![GTK 4](https://img.shields.io/badge/GTK-4.14%2B-4A86CF?logo=gtk&logoColor=white)](https://gtk.org)
[![WebKitGTK 6.0](https://img.shields.io/badge/WebKitGTK-6.0-1F6FEB)](https://webkitgtk.org)
[![Platform: Linux](https://img.shields.io/badge/platform-Linux-FCC624?logo=linux&logoColor=black)](docs/FEDORA-45.md)

**ReedBrowser is a fast, quiet Linux browser built on GTK 4 and WebKitGTK that
runs Firefox add-ons.** It has vertical tabs, a dark UI, its own WebExtensions
runtime, native ad and tracker blocking, and a footprint that suits modest
hardware. Think Orion, but native on Linux and open source.

You can **build it and use it** as your daily browser, **install add-ons**
straight from addons.mozilla.org, or **build on it**: it is one small C++
codebase with no Chromium and no Gecko.

| | |
|---|---|
| **Use it** | [Build on Fedora or Ubuntu](#building) in a couple of minutes, then run `./build/reedbrowser`. |
| **Extend it** | Click *Add to Firefox* on [addons.mozilla.org](https://addons.mozilla.org), or `reedbrowser --install-extension <url>`. [What works →](docs/EXTENSIONS.md) |
| **Build on it** | [Architecture](docs/ARCHITECTURE.md) · [Roadmap](docs/ROADMAP.md) · [Audit](AUDIT.md) · [Build status](BUILD-STATUS.md) |

<p align="center"><img src="docs/screenshots/home.png" alt="ReedBrowser new-tab page in dark mode" width="900"></p>

<table>
<tr>
<td width="50%"><img src="docs/screenshots/page.png" alt="Browsing with vertical tabs and the bookmarks bar"><br><sub>Vertical tabs, bookmarks bar, starred page</sub></td>
<td width="50%"><img src="docs/screenshots/manager.png" alt="Bookmark manager"><br><sub>Bookmark manager with search, edit and import</sub></td>
</tr>
</table>

---

## Features

### Browsing
- **Native and light.** One WebKit view per tab inside a GTK 4 window. WebKit handles rendering, GPU compositing and process isolation.
- **Vertical tabs** with favicons, a speaker button to mute noisy tabs (Ctrl+M), drag to reorder, a right-click menu, middle-click to close, and reopen closed tab.
- **Real popups.** `target=_blank` and `window.open()` open as tabs with `window.opener` intact, so OAuth and payment sign-ins work; `window.close()` closes the tab.
- **Smart address bar.** Suggestions from bookmarks and history as you type (↑/↓/Enter), a padlock for secure sites, and a choice of search engine: DuckDuckGo, Startpage, Brave, Google, Bing, Ecosia, Kagi or Mojeek.
- **Link behaviour you expect.** Middle-click or Ctrl+click opens a background tab, Shift+click a foreground one, and hovering a link shows its address.
- **Per-site zoom** that is remembered, find in page, print, view source, full screen (video full screen hides the browser chrome), and Web Inspector (F12).
- **Session restore** (optional) with lazy loading of background tabs. The session is saved while you browse, so a crash does not lose it.

### Privacy and security
- **Native ad and tracker blocking** with EasyList, EasyPrivacy and the uBlock lists, compiled to WebKit content rules. Add your own filters, or switch blocking off per site.
- **Site permission bar.** Camera, microphone, location, notifications and more ask with *Allow* / *Block* / *Remember*. Remembered answers are listed in Settings and can be removed.
- **Private tabs** use an ephemeral session that is thrown away when the last one closes, never store permission answers, and never run extensions.
- Intelligent Tracking Prevention, a local-only new-tab page that makes no requests and that websites cannot read, a clear TLS error page, and *Clear browsing data*.

### Firefox add-ons
- **Install from AMO** with the real *Add to Firefox* button, a fallback *Install in ReedBrowser* button, or the command line.
- Background pages **and MV3 service workers**, content scripts, popups, options pages, toolbar buttons with badges, context menus and **keyboard commands**.
- **The real uBlock Origin blocks ads**: blocking `webRequest` runs through a WebKit web-process module. `declarativeNetRequest` works too (uBlock Origin Lite).
- **Password managers and more**: Proton Pass, Bitwarden and Dark Reader start and their popups work, and extension iframes inside websites (inline autofill menus) get the full API.
- Permissions are **enforced**, and optional permissions go through a consent prompt, as in Firefox.

### Your data
- **Bookmarks that behave.** Star with Ctrl+D, bookmarks bar with Ctrl+Shift+B, a manager with search and edit (Ctrl+Shift+O). Import from Firefox, Chrome, Chromium, Brave or an HTML export.
- History by day (Ctrl+H) and downloads with progress and cancel (Ctrl+J), all stored locally in SQLite.
- **Make it yours.** Dark, light or system theme, accent colours and UI density.

---

## Firefox extension support

ReedBrowser implements the WebExtensions API itself on top of WebKitGTK: a
native bridge in `src/extensions.cpp` plus a `browser.*` / `chrome.*` shim in
`src/ext/api.js`.

| API | Status |
|---|---|
| `runtime`, `storage` (local/sync/session), `i18n`, `alarms` | ✅ |
| `tabs` (query, create, update, move, duplicate, zoom, executeScript, insertCSS, connect, captureVisibleTab, mute) | ✅ |
| `windows`, `scripting`, `contentScripts` | ✅ |
| `action` / `browserAction` / `pageAction` (popup, badge, title) | ✅ |
| `menus` / `contextMenus` | ✅ page context menu |
| `declarativeNetRequest` (static, dynamic, session rules) | ✅ block / allow / upgradeScheme |
| `permissions` (request with consent prompt, contains, remove) | ✅ |
| `commands` (shortcuts, `_execute_action`, update/reset) | ✅ |
| `notifications`, `downloads`, `bookmarks`, `history`, `search` | ✅ |
| `cookies`, `webNavigation` | ✅ top frame |
| Extension pages in iframes, `world: "MAIN"` scripts | ✅ |
| `webRequest` incl. `webRequestBlocking` | ✅ cancel, redirect, request headers ([how](docs/EXTENSIONS.md#blocking-webrequest)) |
| `sessions`, `idle` | ⚠️ stubs |
| Native messaging, `filterResponseData`, `dns` | ❌ |

```bash
reedbrowser --install-extension https://addons.mozilla.org/firefox/addon/ublock-origin/
reedbrowser --install-extension amo:darkreader              # AMO slug
reedbrowser --install-extension /path/to/addon.xpi --yes    # also .zip or an unpacked folder; --yes skips the prompt
reedbrowser --list-extensions
reedbrowser --remove-extension <id-or-name>
```

**Tested with real add-ons from AMO:** uBlock Origin (network blocking,
cosmetic filtering, cold start), Proton Pass, Bitwarden and Dark Reader. Logging
in to the password managers was not tested (no accounts), and
`filterResponseData`, native messaging and `web_accessible_resources`
enforcement are still missing. Want to hack on uBO itself? `tools/ublock/build.sh`
builds it from source. Full details: **[docs/EXTENSIONS.md](docs/EXTENSIONS.md)**.

---

## Building

### Fedora

```bash
sudo dnf install gcc-c++ cmake make pkgconf-pkg-config gtk4-devel webkitgtk6.0-devel sqlite-devel json-glib-devel libarchive-devel libcurl-devel
```

### Ubuntu / Debian

```bash
sudo apt install g++ cmake pkg-config libgtk-4-dev libwebkitgtk-6.0-dev libsqlite3-dev libjson-glib-dev libarchive-dev libcurl4-openssl-dev
```

### Build, test, run

```bash
./build.sh
```

```bash
ctest --test-dir build --output-on-failure
```

```bash
./build/reedbrowser
```

`build.sh` uses two parallel jobs so it does not exhaust low-memory machines;
override with `JOBS=1` or `JOBS=4`. Install system-wide with
`sudo cmake --install build --prefix /usr/local`.

### Fedora RPM

```bash
mkdir -p ~/rpmbuild/SOURCES
```

```bash
tar -czf ~/rpmbuild/SOURCES/reedbrowser-0.7.0.tar.gz --transform 's,^\.,reedbrowser-0.7.0,' --exclude=./build --exclude=./.git .
```

```bash
rpmbuild -ba packaging/reedbrowser.spec
```

### Data locations

- Profile, database and extensions: `~/.local/share/reedbrowser/`
- WebKit cache: `~/.cache/reedbrowser/`
- Downloads: the XDG Downloads folder

---

## Keyboard shortcuts

| Shortcut | Action |
|---|---|
| Ctrl+T / Ctrl+W / Ctrl+F4 | New tab / close tab |
| Ctrl+Shift+N | New private tab |
| Ctrl+Shift+T | Reopen closed tab |
| Ctrl+Tab / Ctrl+Shift+Tab, Ctrl+PageDown / Ctrl+PageUp | Next / previous tab |
| Ctrl+1…9 / Alt+1…9 | Jump to tab |
| Ctrl+L / Alt+D | Focus address bar |
| Ctrl+R / F5 | Reload |
| Ctrl+Shift+R / Ctrl+F5 | Reload, bypassing the cache |
| Alt+Left / Alt+Right / Alt+Home | Back / forward / new-tab page |
| Ctrl+D | Bookmark this page |
| Ctrl+Shift+B / Ctrl+Shift+O | Bookmarks bar / bookmark manager |
| Ctrl+H | History |
| Ctrl+J / Ctrl+Shift+Y | Downloads |
| Ctrl+Shift+A | Extensions |
| Ctrl+, | Settings |
| Ctrl+F, F3 / Ctrl+G, Ctrl+Shift+G | Find, next, previous |
| Ctrl++ / Ctrl+- / Ctrl+0 | Zoom in / out / reset (remembered per site) |
| Ctrl+M | Mute tab |
| Ctrl+P / Ctrl+U | Print / view source |
| Ctrl+Q | Quit |
| F11 | Full screen |
| F12 / Ctrl+Shift+I | Web Inspector |
| Esc | Stop loading, close the find bar or suggestions |

Extensions can claim any shortcut except the core tab and window keys.

---

## How it works

```mermaid
flowchart LR
    ui["GTK 4 window<br/>main.cpp"] --> views["WebKitWebView<br/>one per tab"]
    views --> wp(["WebKit web processes"])
    ui <--> db[("SQLite<br/>bookmarks, history,<br/>site permissions")]
    ui --> filters["Content blocker<br/>filters.cpp + abp.hpp"]
    filters --> views
    ext["Extension runtime<br/>extensions.cpp"] <--> ui
    ext --> bg["Hidden background<br/>WebViews"]
    ext -- "isolated JS world" --> views
    ext -- "DNR → content rules<br/>dnr.hpp" --> views
    wpm["web-process module<br/>webprocess/"] -- "blocking webRequest<br/>(socket)" --> ext
    wp --- wpm
    bg <-- "browser.* bridge<br/>ext/api.js" --> ext
    amo(["addons.mozilla.org"]) -- ".xpi" --> ext
```

Every tab is a WebKit view. Normal tabs share one persistent network session
and private tabs share an ephemeral one. Each extension gets a hidden
background view, and its content scripts run in an isolated JavaScript world
that web pages cannot see. Ad-block lists and `declarativeNetRequest` rules are
both compiled to WebKit content rule lists. A small module loaded into WebKit's
web processes hooks every request, so extensions such as uBlock Origin can
block or rewrite it, and gives extension iframes inside websites their API. More:
**[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)**.

**Tech stack:** C++17, GTK 4, WebKitGTK 6.0, SQLite, json-glib, libarchive,
libcurl, CMake, plus vanilla JavaScript for the extension shim. No Electron,
no Chromium, no Gecko.

---

## Development & AI Assistance

ReedBrowser was developed with substantial assistance from Anthropic's Claude
AI models, Claude Opus (including Opus 5.6) and Claude Sonnet 5.5.

These models assisted with software architecture, implementation, debugging,
code reviews, testing, documentation, and ongoing development.

The project is maintained by Reedman27, who directs development, makes project
decisions and reviews changes.

AI-assisted development is an important part of the project's workflow, with
changes subject to testing and review.

*ReedBrowser is an independent project. It is not affiliated with, sponsored
by, or endorsed by Anthropic, Mozilla, Kagi or the WebKit project. "Firefox" is
a trademark of the Mozilla Foundation and is used here only to describe add-on
compatibility.*

---

## Contributing

Bug reports, ideas and pull requests are welcome. Build with `./build.sh`, make
sure `ctest --test-dir build` passes, and for extension work run the test
add-ons in `tests/extension-mv3/` and `tests/extension-apis/`. After changes to
tabs, navigation or blocking, run `tools/test-browser.py build/reedbrowser` (needs
Xvfb, dbus-daemon and libXtst; it uses a throwaway profile). Keep new code
AGPL-3.0 compatible.

## Bugs and support

- **Found a bug or have an idea?** [Open an issue](https://github.com/Reedman27/reedbrowser/issues/new).
- **An add-on doesn't work?** Include its AMO link and the `[ext]` lines from the terminal.
- ReedBrowser is a personal project maintained in spare time. Help is best-effort.

## Project status

ReedBrowser is in **active early development (0.7.0)**. It builds
and runs on Fedora 45, and `ctest` passes there; earlier versions were driven end
to end on Ubuntu 24.04 with WebKitGTK 2.52. It has **not** been tested with real
GPU video. The engineering audits (0.7.0: a filter-list bug that hid every
paragraph on the web, an extension-iframe event leak, and more) are in
[AUDIT.md](AUDIT.md). Exactly what was and wasn't tested is in
[BUILD-STATUS.md](BUILD-STATUS.md).

## License and credits

ReedBrowser is released under the [GNU Affero General Public License v3.0 only](LICENSE). © 2026 Reedman27.

- Rendering by [WebKitGTK](https://webkitgtk.org) (LGPL-2.1 / BSD); UI by [GTK](https://gtk.org) (LGPL-2.1+).
- Some behaviour ported from [GNOME Web (Epiphany)](https://gitlab.gnome.org/GNOME/epiphany) (GPL-3.0-or-later, combined under AGPL-3.0 section 13). See [docs/EPIPHANY-REUSE.md](docs/EPIPHANY-REUSE.md).
- Filter lists from [EasyList](https://easylist.to) and [uBlock Origin](https://github.com/uBlockOrigin/uAssets) are downloaded at runtime under their own licences.
