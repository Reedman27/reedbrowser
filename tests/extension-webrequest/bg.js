// Blocking webRequest regression test. Load site/index.html from 127.0.0.1:8099 (tools/echo-server.py).
const seen = [];
browser.webRequest.onBeforeRequest.addListener((d) => {
    seen.push(d.type + " " + new URL(d.url).pathname);
    if (d.url.includes("/blockme")) return { cancel: true };
    if (d.url.includes("/redirme")) return { redirectUrl: browser.runtime.getURL("web/noop.js") };
    if (d.url.includes("/asyncblock")) return new Promise((r) => setTimeout(() => r({ cancel: true }), 20));
    return {};
}, { urls: ["http://127.0.0.1/*"] }, ["blocking"]);
browser.webRequest.onBeforeSendHeaders.addListener((d) => {
    if (!d.url.includes("/echo")) return {};
    const h = d.requestHeaders.filter((x) => x.name.toLowerCase() !== "user-agent");
    h.push({ name: "X-Reed-Test", value: "yes" }, { name: "User-Agent", value: "ReedTestAgent" });
    return { requestHeaders: h };
}, { urls: ["http://127.0.0.1/*"] }, ["blocking", "requestHeaders"]);
browser.webRequest.onCompleted.addListener((d) => {
    if (d.url.endsWith("/done")) console.error("RESULT types " + JSON.stringify(seen));
}, { urls: ["http://127.0.0.1/*"] });
