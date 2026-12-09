# ReedBrowser WebExtensions runtime

WebKitGTK only parses manifests. Match patterns are matched by `src/matchpattern.hpp`, because `webkit_web_extension_match_pattern_matches_url` returns false for every URL on WebKitGTK 2.52 (before 0.6.0 this silently denied all host permissions). Everything else is `src/extensions.cpp` + `src/ext/api.js`.

## Installing from Firefox Add-ons (AMO)
Open addons.mozilla.org in ReedBrowser. The browser identifies as Firefox to that site only and provides `navigator.mozAddonManager`, so the real **Add to Firefox** button starts a native install. A blue **Install in ReedBrowser** button is also injected on every add-on page as a fallback, and any `.xpi` link or `application/x-xpinstall` response is intercepted. The package is downloaded over HTTPS in the background, a consent dialog is shown, and the extension starts immediately (reload open tabs so content scripts attach). The CLI (`--install-extension <AMO URL|amo:slug|file>`) is unchanged. The web flow has **not** been verified against the live site; it was written against AMO's documented install API.

## How it works
- Extensions live in `~/.local/share/reedbrowser/extensions/<id>/`; registry in `registry.json`; storage in `extension-data/<uuid>/`.
- `moz-extension://<uuid>/...` served by a custom URI scheme (path traversal blocked).
- Each extension with a background script gets a hidden WebView (own content manager, no page access).
- Content scripts/CSS are injected into an isolated JS world `reed-ext-<uuid>` limited by match patterns. Websites cannot see the bridge: only per-extension handlers registered in that world exist on tabs.
- Extensions do not run in private tabs. Install shows requested permissions and asks consent; zip path traversal is rejected.
- Messages and events queue until the background page has loaded.
- A small **web-process module** (`src/webprocess/`, loaded into every WebKit web process) provides what the
  UI-process API cannot: blocking webRequest (below) and the **frame bridge** for extension pages that live
  inside a tab (Proton Pass / Bitwarden inline menus are `moz-extension://` iframes in the website; a tab can
  also show an extension page). The module defines `__reedFrameSend` only in `moz-extension://` documents and
  stamps every call with the frame's URL; the UI resolves the extension from that URL's UUID. Pushes back
  (events, port messages) are only evaluated in a document of the same extension origin, so an extension
  iframe that navigates to a website stops receiving them.
- Extension pages (background, popup, options) report a Firefox `navigator.userAgent`, as they do in
  Firefox: add-ons choose their Firefox/Chrome/Safari code paths from it.
- Namespaces ReedBrowser does not implement are `undefined` unless the manifest asks for them (then a stub
  reports their use); Chrome-only namespaces are never present. This keeps add-ons' feature detection
  (`if (chrome.fontSettings)`) working.

## Supported
runtime (id, getURL, getManifest, sendMessage, onMessage, **connect/onConnect ports**, openOptionsPage, onInstalled, onStartup, getPlatformInfo), storage (local/sync/session + onChanged, per-area `onChanged`), tabs (query/get/create/update/reload/remove/sendMessage/**connect/executeScript/insertCSS/removeCSS** + events), **scripting** (executeScript with func/files, insertCSS/removeCSS, register/unregister/update/getRegisteredContentScripts), **contentScripts.register**, **declarativeNetRequest** (static rulesets, dynamic and session rules, enable/disable rulesets), **webRequest including `webRequestBlocking`** (onBeforeRequest cancel/redirect, onBeforeSendHeaders header rewrite, onSendHeaders, onHeadersReceived, onResponseStarted, onCompleted, onErrorOccurred; see below), **cookies** (get/getAll/set/remove, needs the `cookies` permission), **webNavigation** (top-frame onBeforeNavigate/onCommitted/onDOMContentLoaded/onCompleted), i18n, alarms, **permissions (getAll/contains/request with a consent prompt/remove, persisted)**, **commands (manifest shortcuts, `_execute_action`, getAll/update/reset)**, **notifications (desktop notifications, onClicked/onClosed)**, **downloads (download incl. blob:/data:, search, erase, cancel, open, show, onCreated/onChanged)**, **bookmarks, history and search** (backed by the browser database), tabs extras (move, duplicate, goBack/goForward, get/setZoom, captureVisibleTab, muted/audible), windows.create, windows.onFocusChanged, idle (stub), sessions (stub), action/browserAction/pageAction (**toolbar button, badge, title, popup**), **options page window**. MV3 service workers get `importScripts`, `self.registration`, `clients` and `skipWaiting` shims. Unsupported APIs are rejected and reported, not silently ignored.

## Blocking webRequest

WebKitGTK has no request-blocking API for the UI process, so blocking runs in the web process:

1. `src/webprocess/reed-webprocess.cpp` connects to `WebKitWebPage::send-request`, which fires for every
   subresource and navigation (cross-origin included) before it is sent. `Sec-Fetch-Dest` gives the exact
   resource type.
2. Only URLs matching a blocking listener's `filter.urls` (published by the extension) leave the web process.
   They go to the browser over a per-session Unix socket (`$XDG_RUNTIME_DIR/reedbrowser-<pid>/`, mode 0700,
   added to the bubblewrap sandbox) as one JSON line; the reply cancels the request, redirects it, or replaces
   its request headers. A request waits at most 10 s (12 s for documents) and then proceeds.
3. The browser runs every enabled extension that holds `webRequestBlocking` and host access, in order: the first
   cancel/redirect wins; header changes are passed along. Listeners may return Promises.
4. Start-up, as in Firefox's "primed" listeners: the URL patterns are saved, and until an extension's background
   page has registered its listeners again requests matching them wait (up to 8 s). uBlock Origin registers late
   (top-level await) and suspends requests until its lists load; both are honoured.

Not available: `filterResponseData` (stream filters), `onAuthRequired` (accepted, never fired), `onBeforeRedirect`,
`responseHeaders` changes in `onHeadersReceived`, sub-frame `frameId`s (always 0 / -1).
`REED_DEBUG_WEBREQUEST=1` logs every decision.

### declarativeNetRequest
Rules are converted to WebKit content rule lists (`src/dnr.hpp`). Supported: block, allow, allowAllRequests (as "ignore on these sites"), upgradeScheme, urlFilter (`||`, `|`, `*`, `^`), regexFilter limited to WebKit's regex subset, requestDomains, initiator domains, resource types (main/sub frame via `load-context`), domainType, case sensitivity, priorities. Skipped and logged: redirect, modifyHeaders, regex with alternation or `{n}`, requestMethods, tabIds, excludedRequestDomains on block rules. Extensions do not affect private tabs.

## Not supported yet
1. `web_accessible_resources` is not enforced: any page that knows an extension's random per-install UUID can
   load its files. (Firefox's UUIDs are random for the same reason.)
2. `filterResponseData`, `dns`, native messaging (`connectNative`/`sendNativeMessage`), `cookies.onChanged`, sub-frame `webNavigation` events, `sessions` (stub), `tabs.discard/hide` (no-ops).
3. Extension auto-update. Required manifest permissions are granted at install; optional ones need `permissions.request()`.
4. Popup/options pages can message the background and the background can message open popup/options pages. Page-to-page messages (popup to options) are not delivered.
5. scripting `allFrames`/frame targeting: injection is top frame only. MV3 service-worker lifecycle: the background runs as a persistent page.
6. `runtime.onMessageExternal` / `onConnectExternal` exist but nothing is delivered to them yet.

## Tested
### Real add-ons from addons.mozilla.org (WebKitGTK 2.52, Ubuntu, Xvfb)

| Add-on | Result |
|---|---|
| **uBlock Origin** 1.77.4 (AMO build, and a build from source via `tools/ublock/build.sh`) | Blocks AdSense, GPT, gtag and Twitter ads (requests only uBO blocks) on a cold start and afterwards; generic cosmetic filtering (DOM surveyor) and specific hiding work; scriptlets register; popup and dashboard open. |
| **Proton Pass** | Installs and starts without errors; popup ("Welcome to Proton Pass") renders and sizes itself; *Sign in with Proton* opens account.proton.me. Login, vault and autofill **not tested** (needs an account). |
| **Bitwarden** | Background starts; popup welcome carousel and *Log in* form work. Vault and autofill **not tested** (needs an account). Native messaging (desktop-app unlock) is unsupported. |
| **Dark Reader** | Darkens pages; popup loads with all controls; switching Dark/Light restyles the open page live. |

The fixes they needed are all generic (no patched add-ons): see the commit history for details.

### Test extensions
`tests/extension-webrequest/` (blocking webRequest: cancel, async cancel, redirect to an extension file, header
rewrite, exact resource types; serve `tests/extension-webrequest/site/` on 127.0.0.1:8098 with
`tools/echo-server.py`) and `tests/extension-frames/` (frame bridge + `world: "MAIN"`). Debug switches:
`REED_DEBUG_EXTENSIONS=1` (every API call, `console.warn` from extension pages), `REED_DEBUG_WEBREQUEST=1`.

`tests/extension/` (MV2 basics) and `tests/extension-mv3/` (popup, options, ports both ways, scripting.executeScript, tabs.executeScript, insertCSS, registerContentScripts, static + dynamic declarativeNetRequest blocking, badge, background-to-popup messages, page context-menu items) under Xvfb on Ubuntu with WebKitGTK 2.52. `tests/extension-apis/` (MV3 service worker: permissions.request/remove, commands, notifications, downloads, bookmarks, history, search, tab move/duplicate/zoom, captureVisibleTab denial; prints `RESULT` lines to stdout, 23 checks). Run the MV3 one with the files in `tests/extension-mv3/site/` served on 127.0.0.1:8099. Not tested on Fedora 45 or with real store extensions.

## Permissions (enforced at runtime)

- API namespaces need their manifest permission (`storage`, `cookies`, `menus`/`contextMenus`, `scripting`, `webRequest`, `declarativeNetRequest*`); otherwise the call is refused and logged.
- `tabs.query/get` and tab events only include `url`/`title` for extensions with the `tabs` permission, host access to that page, or an `activeTab` grant.
- `scripting.*` / `tabs.executeScript` / `insertCSS` need host access (or `activeTab`) for the target tab; `cookies.*` need host access for the cookie's site.
- `activeTab` is granted when the user clicks the toolbar button, opens the popup or uses a context-menu item, and ends when that tab navigates or closes.
- `optional_permissions` (and optional host permissions) are granted only through `permissions.request()`, which must come from a user gesture context and shows a consent prompt; grants are saved in the registry and can be dropped with `permissions.remove()`. `downloads`, `notifications`, `bookmarks`, `history`, `search` need their permission; `tabs.captureVisibleTab` needs `<all_urls>` or `activeTab`.
- A command shortcut grants `activeTab` for the current tab, like a toolbar click. Browser shortcuts Ctrl+T/W/L/N/Q and tab switching cannot be taken by extensions.
- Disabling or removing an extension stops its background page, closes its popup/options pages and removes its scripts, styles, handlers and network rules from open tabs immediately. Installing attaches to open tabs without a restart.
- Every file path named by a manifest or by `scripting.*` goes through one resolver that rejects `..`, absolute paths and symlinks leaving the extension directory.

## Ad & tracker blocking (native)

Besides running uBlock Origin itself, ReedBrowser has a built-in blocker that needs no extension: `src/filters.cpp` downloads EasyList, EasyPrivacy and the uBlock filter lists (Settings >
Privacy), `src/abp.hpp` converts Adblock Plus/uBlock syntax into WebKit content rules (network filters,
exceptions, element hiding, `$third-party`, `$domain=`, resource types, `$badfilter`, ...), and WebKit compiles
them. Compiled rules are cached on disk; lists refresh every few days. "My filters" accepts your own rules,
and the main menu can switch blocking off for the current site. On start-up, pages wait (at most 4 s) for the
compiled lists so the first page is not shown unfiltered. Rules whose only domains are entities (`site.*`) or
regexes are dropped rather than applied everywhere; `$generichide` (including EasyList's `://127.0.0.1` form)
turns off generic hiding only. Not supported: `$redirect`, `$removeparam`,
`$csp`, procedural cosmetics (`:has-text` ...), HTML filtering.
