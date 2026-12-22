# Roadmap after 0.7.0

1. Use it in the real Window Maker session on the laptop; test GPU and video. (Built and tested on Fedora 45 under Xvfb.)
2. Log in to Proton Pass and Bitwarden with real accounts; fix whatever inline autofill needs (the frame bridge is in place).
3. More add-ons: SponsorBlock, Return YouTube Dislike, Privacy Badger, Multi-Account Containers (needs `contextualIdentities`).
4. `web_accessible_resources` enforcement in the `moz-extension://` scheme handler (check the requesting document's origin).
5. `filterResponseData` (would need response interception in the web process or a network-process hook).
6. `runtime.onMessageExternal` / `externally_connectable` delivery; `webRequest.onAuthRequired`.
7. Sub-frame `webNavigation` events and `scripting` `allFrames` (the web-process module can report frames).
8. Extension auto-update from AMO.
9. Reader mode (Epiphany's readability approach, GPL-3.0+ compatible).
10. A changeable download folder, XDG data directories, and an application icon.
