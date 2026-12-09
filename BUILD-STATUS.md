# Build status — 0.6.0

## Verified in this release

Built and run on **Ubuntu 24.04, GTK 4.14, WebKitGTK 2.52 (webkitgtk-6.0), GCC 13**, driven under Xvfb with xdotool and screenshots.

- `ctest`: 4/4 pass (release-validation, dnr-conversion, url-and-match-patterns, extension-api-js-syntax).
- `target=_blank` and `window.open()` open real tabs with `window.opener` set; `window.close()` closes the tab.
- Site permission bar (Allow / Block / Remember) appears, and remembered answers are stored per origin.
- Middle-click and Ctrl+click open background tabs; link hover shows in the status bar.
- Address bar suggestions (bookmarks + history), keyboard selection, and session restore.
- `tests/extension-apis/`: 22/23 API calls succeed and the 23rd (`captureVisibleTab` without `<all_urls>`) is correctly refused. Extension command shortcut fires.
- `tests/extension-mv3/` re-run after the match-pattern fix: content scripts, scripting, cookies and tabs.connect now work on matching sites (they were silently denied before).

## Not verified

- Fedora 45 build/run (spec updated, not built).
- Geolocation permission flow (no GeoClue/DBus in the container); notification permission was used to test the same code path.
- Real GPU, video playback, DRM (EME is enabled but needs a CDM).
- Real AMO extensions end to end.

See [`AUDIT.md`](AUDIT.md) for the bugs found and fixed.
