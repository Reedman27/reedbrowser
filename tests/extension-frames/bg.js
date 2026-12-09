browser.runtime.onMessage.addListener((m, sender) => {
    if (m && m.kind === "frame-hello") return Promise.resolve({ pong: true, fromTab: sender.tab ? sender.tab.id : -1, url: sender.url });
});
