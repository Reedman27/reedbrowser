# uBlock Origin for ReedBrowser

ReedBrowser runs the **full** uBlock Origin (the Firefox MV2 build, not uBO Lite),
including its blocking `webRequest` engine, through the web-process module in
`src/webprocess/` (see [docs/EXTENSIONS.md](../../docs/EXTENSIONS.md#blocking-webrequest)).

There are two ways to get it:

1. **Recommended:** Settings → Extensions → *Recommended add-ons* → **Install**
   (or `reedbrowser --install-extension amo:ublock-origin`). This installs the
   official, Mozilla-signed build from addons.mozilla.org and keeps it current there.
2. **Build our fork from source:** `tools/ublock/build.sh` clones upstream
   [gorhill/uBlock](https://github.com/gorhill/uBlock) at a pinned tag
   (`UBO_TAG`, default `1.77.4`), applies `patches/*.patch`, and produces
   `dist/uBlock0_<tag>.reedbrowser.xpi`.

## Patches

`patches/` is empty on purpose: as of 1.77.4 **upstream uBlock Origin runs
unmodified**. Every incompatibility found while porting was a bug or a gap in
ReedBrowser and was fixed there, so all Firefox add-ons benefit:

| Problem seen with uBO | Fixed in ReedBrowser |
|---|---|
| Nothing could be blocked | Blocking `webRequest` via `WebKitWebPage::send-request` in a web-process module |
| Wrong `$script` / `$image` matching | Resource `type` taken from WebKit's `Sec-Fetch-Dest`, not guessed |
| Every request cancelled | `moz-extension://` URL patterns were treated as "match all" in `api.js` |
| Ads slipped through at startup | Primed listeners: requests wait for the background page to re-register (top-level `await` in uBO's modules registers late) |
| Per-tab state missing after launch | Events sent to a loading background page are queued, not lost |
| Scriptlets never unregistered | `contentScripts.register()` handles no longer need the `scripting` permission |
| Feature detection picked a dead path | `webRequest.filterResponseData` is absent rather than throwing |

If a future uBO release needs a ReedBrowser-specific change, put it here as a
`git format-patch` file and explain why in the commit message.

## Licence

uBlock Origin is © Raymond Hill and contributors, GPL-3.0-or-later. Built
packages carry upstream's licence; nothing from uBO is vendored into this
repository.
