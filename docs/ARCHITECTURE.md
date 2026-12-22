# ReedBrowser architecture

## Process and rendering model

```text
ReedBrowser GTK4 application
  ├── Tab A: WebKitWebView ─┐
  ├── Tab B: WebKitWebView ─┼── shared persistent WebKitNetworkSession
  └── Tab C: WebKitWebView ─┘
                           │
                 WebKit-managed network process
                 WebKit-managed web-content processes
                 WebKit GPU/compositing path

Private tabs: WebKitWebViews ── shared ephemeral WebKitNetworkSession (destroyed when last private tab closes)
```

Every web-content process also loads `libreed-webprocess.so` (`src/webprocess/`, installed under
`<libdir>/reedbrowser/web-process-extensions`). It does two things the UI-process API cannot:

- **Blocking webRequest.** `WebKitWebPage::send-request` sees every request before it is sent. Requests that
  match a blocking listener's URL filter are sent over a Unix socket (`$XDG_RUNTIME_DIR/reedbrowser-<pid>/`,
  0700, added to the bubblewrap sandbox) to the UI process, which runs the extensions' listeners and answers
  cancel / redirect / new headers. Filter patterns are pushed to all web processes when they change.
- **Frame bridge.** Extension pages inside a tab (`moz-extension://` iframes, or a tab showing one) get a
  `__reedFrameSend` function; calls and replies travel as `WebKitUserMessage`s between the page and its view.

The application deliberately does not try to force all tabs into one renderer. Modern WebKitGTK 6.0 uses `WebKitNetworkSession` instead of the old WebKitWebContext/WebsiteDataManager networking setup. Multiple views can use the same session. WebKit's process model and cross-site process swaps remain in control.

## Internal pages

The new-tab page is served from `reed://newtab/`, error pages from another `reed://` address. They must never go back to
`about:blank` or `load_html` without a base address: such a document takes over the origin of the site that opened the
tab, which can then read it. The scheme is display-isolated, and `on_decide_policy` only lets a tab go there when the
browser itself asked for it. Buttons on these pages are `reed://` links carrying a random per-run token.

## Session

`save_session()` writes all normal tabs in one SQLite transaction, one second after the last change and on
SIGTERM. A restored tab keeps its address in `Tab::uri` with `needs_load` set; code that lists tabs must use that field,
because the WebKit view of such a tab has no address yet.

## Memory strategy

- Avoid a separate ReedBrowser process for each tab.
- Avoid offscreen rendering and per-frame shared-memory copies.
- Reuse one normal network session across normal tabs.
- Create background tabs without immediately navigating them during session restore.
- Keep the new-tab page local and script-free.
- Let WebKit manage renderer lifetime and site isolation rather than inventing a less secure single-renderer mode.

A low application-process count does not imply one web process or lower total memory in every workload. Measure the whole process tree and PSS/RSS on the target Fedora laptop.

## Epiphany-derived architectural lessons

The uploaded Epiphany source demonstrates the value of keeping a browser view per tab while sharing browser-wide state and WebKit infrastructure. ReedBrowser reuses that high-level design but intentionally avoids importing GNOME/libadwaita UI dependencies. The extension subsystem is not copied: it is a separate, incomplete Epiphany feature with its own integration and security work.

## Privacy boundary

All private tabs in the current window share a single ephemeral session so cookies and sign-ins work across private tabs. When the last private tab closes, ReedBrowser releases that session; the next private tab receives a fresh ephemeral session. Private tabs do not contribute to persistent history or session restore.
