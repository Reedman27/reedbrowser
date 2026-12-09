# 0.6.0 audit

A pass over the whole tree before adding features. Each item was reproduced first, then fixed and re-checked.

## Bugs fixed

| # | Area | Bug | Fix |
|---|------|-----|-----|
| 1 | Extensions | `webkit_web_extension_match_pattern_matches_url` returns false for every URL on WebKitGTK 2.52, so **all host permissions were denied**: content-script-adjacent APIs, cookies, `scripting`, `insertCSS`, `tabs.connect` and `webNavigation` silently failed. Confirmed on the pre-change build. | New `src/matchpattern.hpp` implementing MDN match-pattern rules; covered by `test-urlutil`. |
| 2 | Extensions | `runtime.onStartup` fired on the same run as `onInstalled`. | Only fire on later launches. |
| 3 | Extensions | Generated background page did not escape script `src` values. | Escape attributes. |
| 4 | Extensions | `tabs.Tab.index` was always 0; `audible`, `mutedInfo`, `status` were missing. | Report real values. |
| 5 | Menu | A loop bound of `i<15` hid the last main-menu item. | Menu rebuilt from a `kMenu` table. |
| 6 | Import wizard | Use-after-free of the wizard state on close, plus a leak; copy claimed browsers were "found" without checking. | Owned lifetime, honest wording. |
| 7 | Address bar | Navigation events overwrote what the user was typing; closing a tab could leave its URL in the bar. | `address_dirty` flag set on edit, cleared on navigate / tab switch / Escape. |
| 8 | Keyboard | Escape was always consumed, breaking page shortcuts. | Only consumed when it did something. |
| 9 | Keyboard | Built-in Ctrl+Shift+Y swallowed extension commands with the same key. | Extension commands first, except reserved browser keys. |
| 10 | Popups | `target=_blank` / `window.open` loaded in the same tab or lost `window.opener`. | Related views via WebKit `related-view`, opened as tabs. |
| 11 | Styling | A new `GtkCssProvider` was added on every accent/badge change (unbounded growth). | One reusable provider each. |
| 12 | Files | Opening files from the desktop replaced whatever was in the current tab. | Only reuse an untouched new-tab page. |
| 13 | Versioning | `REEDBROWSER_VERSION` said 0.5.0 while the package was 0.5.2; AMO User-Agent and README tarball name were stale. | All set to 0.6.0. |

## Pull requests

The repository had no open or closed pull requests and no branches besides `main`, so there was nothing to merge. Code reuse came from Epiphany (GPL-3.0-or-later, compatible with AGPL-3.0 under section 13): the middle-click / Ctrl+click → background tab rule and the extension API grouping. See `docs/EPIPHANY-REUSE.md`.

## Known limitations (not bugs)

- Blocking `webRequest` is impossible without a WebKit web-process extension.
- `sessions`, `idle`, `tabs.discard/hide` are stubs.
