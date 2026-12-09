// world: "MAIN" runs in the page's own JS context (no extension APIs), before the page's scripts.
window.__reedMainWorld = typeof browser === "undefined" ? "main-ok" : "leaked-api";
