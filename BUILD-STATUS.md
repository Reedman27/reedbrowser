# Build status — after 0.7.0 (2026-12-22)

Built and run on the target laptop: **Fedora 45**, a clean checkout with `JOBS=2 ./build.sh`, no compiler warnings.

- `ctest`: 8/8. New: `store`, `extension-install`. The JavaScript syntax check now reports "skipped" without Node.js
  instead of passing.
- `tools/test-browser.py build/reedbrowser`: 15/15, twice. It drives the real browser with key presses on its own X
  server and a throwaway profile. Not part of the default `ctest` run; configure with `-DREED_UI_TESTS=ON`.
- Looked at by hand under Xvfb with openbox and no compositor: certificate warning, failed page, downloads and cancel,
  history, menus, private tab, permission question, `mailto:` link, changing the theme with unopened tabs, switching blocking off in
  a private tab (nothing is stored), tabs on the left and on top.
- `rpmbuild -bb packaging/reedbrowser.spec` succeeds (built, not installed).

## Not verified

- The page shown after a **crash** of a web process, and the crash handling of background tabs.
- A real Window Maker session (openbox was used), GPU rendering, video, DRM.
- Real add-ons since these changes (uBlock Origin, Proton Pass, Bitwarden, Dark Reader); only the small test add-on.
- The new tests in CI.

# Build status — 0.7.0

## Verified in this release

Ubuntu 24.04, GTK 4.14, WebKitGTK 2.52, GCC 13, under Xvfb (xdotool + screenshots). The 0.6.0 tree also built and
passed ctest on **Fedora 45** in GitHub Actions (`.github/workflows/fedora-build.yml`); this release is checked
there on push.

- `ctest`: 5/5 (adds `abp-parser`).
- **uBlock Origin 1.77.4** (AMO build and a source build): AdSense, GPT, gtag and Twitter ads blocked on a cold
  start and later; jQuery still loads; generic cosmetic filtering on a non-local host; specific hiding.
- `tests/extension-webrequest/`: cancel, Promise cancel, redirect, request-header rewrite, exact resource types.
- `tests/extension-frames/`: extension iframe in a website reaches the background (`sender.tab` set) and storage;
  `world: "MAIN"` script runs in the page without extension APIs.
- **Proton Pass**: starts cleanly, popup renders, sign-in opens account.proton.me.
- **Bitwarden**: background starts, popup welcome and log-in form render.
- **Dark Reader**: pages darkened, popup works, Light/Dark switch applies live.
- Built-in blocker: paragraphs render again (bug 1 in AUDIT.md); first page waits for lists.

## Not verified

- Proton Pass / Bitwarden login, vault, autofill (no accounts).
- `rpmbuild` of the updated spec.
- Real GPU, video, DRM; Fedora 45 on the target laptop.


## 0.6.0

### Verified

Built and run on **Ubuntu 24.04, GTK 4.14, WebKitGTK 2.52 (webkitgtk-6.0), GCC 13**, driven under Xvfb with xdotool and screenshots.

- `ctest`: 4/4 pass (release-validation, dnr-conversion, url-and-match-patterns, extension-api-js-syntax).
- `target=_blank` and `window.open()` open real tabs with `window.opener` set; `window.close()` closes the tab.
- Site permission bar (Allow / Block / Remember) appears, and remembered answers are stored per origin.
- Middle-click and Ctrl+click open background tabs; link hover shows in the status bar.
- Address bar suggestions (bookmarks + history), keyboard selection, and session restore.
- `tests/extension-apis/`: 22/23 API calls succeed and the 23rd (`captureVisibleTab` without `<all_urls>`) is correctly refused. Extension command shortcut fires.
- `tests/extension-mv3/` re-run after the match-pattern fix: content scripts, scripting, cookies and tabs.connect now work on matching sites (they were silently denied before).

### Not verified

- Fedora 45 build/run (spec updated, not built).
- Geolocation permission flow (no GeoClue/DBus in the container); notification permission was used to test the same code path.
- Real GPU, video playback, DRM (EME is enabled but needs a CDM).
- Real AMO extensions end to end.

See [`AUDIT.md`](AUDIT.md) for the bugs found and fixed.
