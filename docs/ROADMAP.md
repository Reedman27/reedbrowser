# Roadmap after 0.6.0

1. Build and run on Fedora 45 on the real laptop (0.6.0 compiles and runs in an Ubuntu 24.04 container with WebKitGTK 2.52); test GPU/video; fix anything Fedora-specific.
2. Test against real store extensions: uBlock Origin Lite, Bitwarden, Proton Pass, Dark Reader, SponsorBlock, Return YouTube Dislike. File every missing API as an issue.
3. Blocking `webRequest` needs a WebKit web-process extension (a `.so` loaded into each web process). Prototype it; this is the single biggest gap versus Firefox.
4. Password manager and form autofill (native, libsecret-backed).
5. Extension auto-update from AMO.
6. Downloads popover with progress in the toolbar.
7. Reader mode (port Epiphany's readability approach, GPL-3.0+ compatible).
8. Tab discard after measuring WebKit lifecycle APIs; benchmark on the Ryzen 5 7520U / Radeon 610M / ~5 GB RAM target.
9. Sub-frame `webNavigation` events and `scripting` `allFrames`.
