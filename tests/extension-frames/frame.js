(async () => {
    let r;
    try { r = await browser.runtime.sendMessage({ kind: "frame-hello" }); }
    catch (e) { r = { error: String(e && e.message || e) }; }
    const s = await browser.storage.local.set({ x: 1 }).then(() => "storage-ok", (e) => "storage-err " + e.message);
    document.getElementById("s").textContent = JSON.stringify(r) + " " + s;
    parent.postMessage({ reedFrameTest: { reply: r, storage: s, api: typeof browser } }, "*");
})();
