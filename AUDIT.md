# Daily-use pass, 2026-12-22

The browser was driven with real key presses and clicks on Fedora 45 (Xvfb, openbox), first unchanged (`6350ca7`),
then after each fix. "Test" names the automatic check; the ones marked * were seen to fail on the old build.

| Area | Bug | Fix | Test |
|------|-----|-----|------|
| Privacy | The new-tab page was an `about:blank` document, which shares the origin of the site that opened the tab. A site could open a tab and read the bookmarks and recent history shown in it. | The page has its own origin, `reed://newtab/`. Sites cannot fetch it, embed it or send a tab there. | `test-browser.py` * |
| Blocking | After going to another site, the first requests of the new web process could arrive before WebKit had said which tab it belongs to. They were allowed without asking the add-on, so uBlock Origin could miss them. | They wait (at most about a second) for the tab; the document itself is matched by address. | `test-browser.py` * |
| Blocking | When WebKit's compiled filter lists could not be loaded, "0 lists" was stored as the correct result: blocking stayed off, silently, until a list changed. | The lists are compiled again. | by hand * |
| Data loss | Any session save dropped restored tabs that had not been opened yet. | They keep their address and title. | `test-browser.py`, by hand * |
| Data loss | The session was deleted and rewritten without a transaction, and not saved on SIGTERM (logging out). | One transaction, saved one second after changes and on SIGTERM. | `store`, `test-browser.py` * |
| Extensions | A truncated package was installed over a working add-on. The old version was deleted before the new one was in place. | Damaged or oversized archives are refused; versions are swapped by renaming. | `extension-install` * |
| Address bar | A page that finished loading dropped the selection made by Ctrl+L, so the new address was typed behind the old one. | The selection is kept. | `test-browser.py` * |
| New tab | The search box said "or enter an address" but sent everything to the search engine. | Same rules as the address bar. | `test-browser.py` |
| Private tabs | View source opened a private address in a normal tab (and showed an error). | It shows the bytes already received, in the same kind of tab. | by hand * |
| Tabs | Clicking a restored tab neither loaded it nor updated the address bar. | `switch-page` is handled after GtkNotebook has switched. | by hand * |
| Keyboard | Alt+Left, Alt+Right and Alt+Home moved the tab instead (GtkNotebook uses these keys); typing after Ctrl+T went nowhere. | The window takes these keys first; a new tab focuses the address bar. | `test-browser.py` * |
| History | Pages were stored under their address instead of their title; downloads and failed pages were stored as visits. | Late titles are applied; only pages that were shown count. | `store`, by hand |

Also new: pages that explain a failed load or a crash, a live downloads window, dates in the history, questions before
clearing data or quitting during a download, `mailto:` and similar links, a tab menu, and menus without black corners
when no compositor runs.

## Known costs and limits

- Leaving the new-tab page now starts a new web process, and WebKit keeps two or three old ones ready for reuse:
  about 35 to 45 MB of private memory each. Measured with five small pages, whole process tree, after 20 s idle (PSS + swap,
  two runs): 616 and 703 MB, against 487 and 517 MB before. Not explained in full; worth reducing on a 5 to 6 GB laptop.
- An address that another program passes on still starts a second process for about 0.1 s (0.2 to 0.3 s before).

# Maintenance check, 2026-12-21

Each bug was reproduced with a small program or a ctest first; the new checks fail on the old code.

| Area | Bug | Fix |
|------|-----|-----|
| Extensions | Match patterns never matched a URL with a bare `%` (`/100%`, `?q=%zz`): content scripts, host access and `webRequest` listeners, including blocking ones, skipped such pages. Patterns containing `%20` never matched either. | Relaxed parsing; path and query are compared as written. |
| Extensions | Every match-pattern check leaked the lower-cased scheme (about 32 bytes per pattern and URL). | Lower-cased in place. |
| Address bar | Names that only start like a private address (`10.example.com`) were opened over plain `http`. | Only real IPv4 literals count as private. |
| Import | Tagged Firefox bookmarks were imported from the tag folder: no title, filed under "tags". | The tag copies are skipped. |
| Import | The copy of Firefox's `places.sqlite` (the whole history) sat in a predictable `/tmp` folder that other users could read or create first. | `g_dir_make_tmp`: random name, mode 0700. |
| Import | `&amp;lt;` in an HTML export was decoded twice. | `&amp;` is decoded last. |

`tools/test-importer.cpp` now makes its own sample files and runs in ctest.

# 0.7.0 audit

Done while porting uBlock Origin, Proton Pass, Bitwarden and Dark Reader. Each bug was reproduced first, then
fixed and re-checked in the running browser (Xvfb) or by a ctest.

## Bugs fixed

| # | Area | Bug | Fix |
|---|------|-----|-----|
| 1 | Filter lists | A cosmetic rule whose only domains were entities or regexes (`uploadrar.*##.fs-5, p, ul, li`) lost its domains and became **generic**: every `<p>`, `<ul>` and `<li>` on every site was hidden. Pages looked blank. | Such rules are dropped; the same for network `$domain=`. `abp-parser` ctest. |
| 2 | Filter lists | `$generichide` was treated as `$elemhide`, so sites with it also lost their own hiding rules (EasyList has a whole section of these). | Separate sets; `$generichide` only exempts generic rules. |
| 3 | Filter lists | `@@://127.0.0.1$generichide` (and the `://localhost:` forms EasyList uses) were ignored. | `host_of_anchor` understands `://host` and `\|scheme://host`. |
| 4 | Filter lists | Old compiled lists were never deleted: `webkit_user_content_filter_store_remove` was called with a NULL callback, which WebKit rejects. ~40 MB left behind per list update. | Pass a callback. |
| 5 | Filter lists | On start-up the first page could load before the compiled lists were attached, so it was shown unfiltered. | Main-frame loads wait for the lists (at most 4 s), as in Epiphany. |
| 6 | Frame bridge | A `WebKitFrame` outlives navigations: an extension iframe navigated to a website kept its key, so extension events would have been evaluated **in the website's JS context**. | Keys are dropped when the frame's window object is cleared, and every push re-checks that the document is still on the same extension origin. |
| 7 | Extensions | `runtime.sendMessage` queued during background start-up kept a raw pointer to the sender's context, which is freed if the tab closes first. | The sender is serialised when the message is queued. |
| 8 | Extensions | Always-present stubs for unimplemented namespaces defeated feature detection: Dark Reader's popup hung on `fontSettings`. | Namespaces exist only when the manifest asks for them; Chrome-only ones never. |
| 9 | Extensions | Extension pages reported WebKit's Safari UA, so Bitwarden took its Safari-app path and its popup never loaded. | Extension pages report a Firefox UA, as in Firefox. |
| 10 | Extensions | `MessageSender.origin` missing; Bitwarden ignores senders without it. | Added. |
| 11 | Extensions | `storage.<area>.onChanged`, `extension.isAllowedFileSchemeAccess`, `windows.onFocusChanged` missing (Bitwarden, Dark Reader). | Added. |
| 12 | Extensions | `executeScript` into a world without the content-script API (about:blank, pages loaded before the extension) failed with `chrome is not defined`. | The API is added on demand. |
| 13 | Diagnostics | Logged errors had no message (WebKit's `Error#stack` has frames only) and object rejections printed `[object Object]`. | Message added; objects printed as JSON. |
| 14 | Packaging | The RPM `%files` omitted files `%cmake_install` installs (desktop file, docs), which fails `rpmbuild`; the new web-process module was not packaged. | `%files` and BuildRequires fixed. Not built with rpmbuild here (no rpm tools in the container). |

uBlock Origin itself behaves correctly on `127.0.0.1`: EasyList turns generic hiding off for local addresses,
which first looked like a cosmetic-filtering bug.

## Pull requests and branches

No pull requests exist. `claude/modest-galileo-rxa7a1` has nothing that `main` lacks; `main` had one newer
commit (a README restyle), merged into this branch with this branch's README kept and its Fedora CI badge added.

## Known limitations

- `web_accessible_resources` is not enforced (random per-install UUIDs limit fingerprinting).
- A compromised web process could forge frame-bridge calls for an extension's pages; the bridge trusts the
  web-process module the same way content-script isolation trusts WebKit's script worlds.
- `filterResponseData`, native messaging, `onAuthRequired`, `runtime.onMessageExternal` delivery.
- Login, vault and autofill in Proton Pass and Bitwarden are untested (no accounts).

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

- Blocking `webRequest` is impossible without a WebKit web-process extension (done in 0.7.0).
- `sessions`, `idle`, `tabs.discard/hide` are stubs.
