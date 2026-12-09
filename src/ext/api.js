// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 ReedBrowser contributors
//
// In-page implementation of the `browser.*` / `chrome.*` WebExtensions API.
// Injected into the extension background page and into each extension's isolated
// content-script world. It is wrapped as `(function(__cfg){ ... })(cfg)` by the
// native side. __cfg = {ctx, id, uuid, handler, baseUrl, manifest, messages, version}.
"use strict";
if (self.__reedInstalled) return;
Object.defineProperty(self, "__reedInstalled", { value: true });

const { ctx, handler, baseUrl, manifest, messages } = __cfg;
const isBg = ctx === "background";
const NO_RECEIVER = "Could not establish connection. Receiving end does not exist.";

// ---- native bridge -------------------------------------------------------
// Extension pages inside a tab ("frame") have no script-message handler (it would be visible to the website);
// the web-process module gives them __reedFrameSend instead (see src/webprocess/).
const viaFrame = ctx === "frame";
function post(op, args) {
    const msg = { op, args: args || {}, url: location.href, top: window === window.top };
    const sent = viaFrame
        ? new Promise((resolve, reject) => {
            if (typeof self.__reedFrameSend !== "function") { reject(new Error("extension bridge unavailable")); return; }
            self.__reedFrameSend(JSON.stringify(msg), (env) => { try { resolve(JSON.parse(env)); } catch (e) { reject(e); } });
        })
        : window.webkit.messageHandlers[handler].postMessage(msg);
    return sent
        .then((env) => {
            if (env && env.ok) return env.value;
            throw new Error((env && env.error) || "extension bridge error");
        });
}
const reported = new Set();
function report(path) {
    if (reported.has(path)) return;
    reported.add(path);
    post("log", { msg: "unsupported API used: " + path }).catch(() => {});
}

// Surface uncaught errors from extension pages in the browser's stderr; otherwise a
// page that dies during start-up (a blank popup, say) leaves no trace at all.
if (ctx !== "content") {
    const send = (m) => { try { post("log", { msg: "[" + ctx + "] " + m }).catch(() => {}); } catch (_) {} };
    addEventListener("error", (ev) => {
        // A cross-origin script's error is sanitized to "Script error." with no location; nothing more is knowable.
        if (ev.message === "Script error." && !ev.filename && !ev.error) return;
        send("error: " + ev.message + " (" + (ev.filename || "").split("/").slice(-2).join("/") + ":" + ev.lineno + ")" +
             (ev.error && ev.error.stack ? "\n" + ev.error.stack : ""));
    });
    const describe = (r) => {
        if (r && r.message) return String(r.message);
        if (r && typeof r === "object") { try { return JSON.stringify(r).slice(0, 300); } catch (e) { /* cyclic */ } }
        return String(r);
    };
    addEventListener("unhandledrejection", (ev) => send("unhandled rejection: " + describe(ev.reason) + " " + ((ev.reason && ev.reason.stack) || "")));
    const ce = console.error.bind(console);
    // WebKit's Error#stack has frames only (no "Name: message" line as in Firefox/V8): add it back
    const fmt = (x) => (x instanceof Error ? x.name + ": " + x.message + (x.stack ? "\n" + x.stack : "") : typeof x === "object" && x ? describe(x) : String(x));
    console.error = (...a) => { send("console.error: " + a.map(fmt).join(" ")); ce(...a); };
    if (__cfg.debugWarn) { const cw = console.warn.bind(console); console.warn = (...a) => { send("console.warn: " + a.map(fmt).join(" ")); cw(...a); }; }
}

// WebKit has no requestIdleCallback; uBlock Origin (and others) call it unconditionally.
if (typeof self.requestIdleCallback !== "function") {
    self.requestIdleCallback = (fn, opts) => setTimeout(() => fn({ didTimeout: false, timeRemaining: () => 10 }), Math.min((opts && opts.timeout) || 1, 50));
    self.cancelIdleCallback = (id) => clearTimeout(id);
}

// MV3 background service workers run here as a page script. Give them the worker globals they use.
if (ctx === "background" && typeof self.importScripts !== "function") {
    const base = location.href;
    self.importScripts = (...urls) => {
        for (const u of urls) {
            const abs = new URL(u, base).href;
            const x = new XMLHttpRequest();
            x.open("GET", abs, false);
            x.send();
            if (x.status && (x.status < 200 || x.status >= 300)) throw new Error("importScripts failed for " + abs);
            (0, eval)(x.responseText + "\n//# sourceURL=" + abs);
        }
    };
    if (!self.registration) self.registration = { scope: base, showNotification: (title, o) => browser.notifications.create({ type: "basic", title, message: (o && o.body) || "" }), unregister: () => Promise.resolve(true), update: () => Promise.resolve() };
    if (!self.clients) self.clients = { matchAll: () => Promise.resolve([]), claim: () => Promise.resolve(), openWindow: (url) => browser.tabs.create({ url }) };
    if (!self.skipWaiting) self.skipWaiting = () => Promise.resolve();
}

// ---- events ----------------------------------------------------------------
class Ev {
    constructor(name) { this._l = new Set(); this._name = name; }
    addListener(f) { if (typeof f === "function") this._l.add(f); }
    removeListener(f) { this._l.delete(f); }
    hasListener(f) { return this._l.has(f); }
    hasListeners() { return this._l.size > 0; }
    _fire(...a) { for (const f of [...this._l]) { try { f(...a); } catch (e) { console.error(e); } } }
}
const events = {};
function ev(name) { return events[name] || (events[name] = new Ev(name)); }
// Events that exist but are never delivered yet: listeners are accepted, usage is reported.
function inertEv(name) {
    const e = new Ev(name);
    const add = e.addListener.bind(e);
    e.addListener = (f) => { report(name + " (listener registered, event is never fired)"); add(f); };
    return e;
}
Object.defineProperty(self, "__reedFire", {
    value: (name, args) => { const e = events[name]; if (e) e._fire(...args); return null; },
});

// runtime.onMessage dispatch with Firefox semantics: a listener may call sendResponse,
// return true to respond later, or return a Promise that resolves to the response.
Object.defineProperty(self, "__reedDeliver", {
    value: (msg, sender) => new Promise((resolve) => {
        const e = events["runtime.onMessage"];
        const ls = e ? [...e._l] : [];
        if (!ls.length) { resolve({ noReceiver: true }); return; }
        let done = false, holds = 0, hold = false;
        const finish = (v) => { if (!done) { done = true; resolve({ responded: true, value: v === undefined ? null : v }); } };
        const settle = () => { if (!done && holds === 0 && !hold) resolve({ responded: false }); };
        for (const f of ls) {
            let r;
            try { r = f(msg, sender, finish); } catch (err) { console.error(err); continue; }
            if (r && typeof r.then === "function") {
                holds++;
                r.then((v) => { holds--; if (v !== undefined) finish(v); else settle(); },
                       (err) => { holds--; console.error(err); settle(); });
            } else if (r === true) hold = true;
        }
        settle();
    }),
});

// Promise API that also accepts a trailing callback (chrome.* style).
function cbify(fn) {
    return function (...args) {
        let cb = null;
        if (args.length && typeof args[args.length - 1] === "function") cb = args.pop();
        const p = Promise.resolve().then(() => fn(...args));
        if (!cb) return p;
        p.then((v) => cb(v), (e) => {
            runtime.lastError = { message: String((e && e.message) || e) };
            try { cb(); } finally { runtime.lastError = undefined; }
        });
    };
}
function wrapAll(obj) {
    for (const k of Object.keys(obj)) if (typeof obj[k] === "function" && !(obj[k] instanceof Ev)) obj[k] = cbify(obj[k]);
    return obj;
}
function sendResult(r) {
    if (r && r.noReceiver) throw new Error(NO_RECEIVER);
    return r && r.responded ? r.value : undefined;
}

// ---- ports (runtime.connect / tabs.connect) -------------------------------------
const portTable = new Map();
class Port {
    constructor(id, name, sender) {
        this._id = id; this.name = name; this.sender = sender; this.error = null; this._open = true;
        this.onMessage = new Ev(); this.onDisconnect = new Ev();
    }
    postMessage(data) {
        if (!this._open) throw new Error("Attempt to postMessage on disconnected port");
        post("port.post", { id: this._id, data: data === undefined ? null : data }).catch(() => {});
    }
    disconnect() {
        if (!this._open) return;
        this._open = false; portTable.delete(this._id);
        post("port.disconnect", { id: this._id }).catch(() => {});
    }
    _closed(err) {
        if (!this._open) return;
        this._open = false; portTable.delete(this._id);
        if (err) { this.error = { message: err }; runtime.lastError = this.error; }
        try { this.onDisconnect._fire(this); } finally { runtime.lastError = undefined; }
    }
}
function makePort(info, tabId) {
    const id = (crypto.randomUUID ? crypto.randomUUID() : String(Math.random()).slice(2) + Date.now());
    const port = new Port(id, (info && info.name) || "", undefined);
    portTable.set(id, port);
    const args = { id, name: port.name };
    if (tabId !== null && tabId !== undefined) args.tabId = tabId;
    post("port.connect", args).catch((e) => setTimeout(() => port._closed(String(e.message || e)), 0));
    return port;
}
Object.defineProperty(self, "__reedPortConnect", {
    value: (m) => {
        const port = new Port(m.id, m.name, m.sender);
        portTable.set(m.id, port);
        const e = events["runtime.onConnect"];
        if (!e || !e.hasListeners()) { port.disconnect(); return null; }
        e._fire(port);
        return null;
    },
});
Object.defineProperty(self, "__reedPortMsg", { value: (m) => { const p = portTable.get(m.id); if (p) p.onMessage._fire(m.data, p); return null; } });
Object.defineProperty(self, "__reedPortDisc", { value: (id) => { const p = portTable.get(id); if (p) p._closed(); return null; } });

// ---- runtime ---------------------------------------------------------------
const runtime = wrapAll({
    id: __cfg.id,
    lastError: undefined,
    getURL: (p) => baseUrl + String(p).replace(/^\//, ""),
    getManifest: () => JSON.parse(JSON.stringify(manifest)),
    sendMessage: (a, b) => {
        const message = (typeof a === "string" && b !== undefined && !isBg) ? b : (typeof a === "string" && b !== undefined ? b : a);
        return post("runtime.sendMessage", { message }).then(sendResult);
    },
    connect: (a, b) => makePort((typeof a === "object" && a !== null ? a : b) || {}, null),
    getPlatformInfo: () => ({ os: "linux", arch: "x86-64" }),
    getBrowserInfo: () => ({ name: "ReedBrowser", vendor: "ReedBrowser", version: __cfg.version, buildID: "0" }),
    openOptionsPage: () => post("runtime.openOptionsPage"),
    connectNative: () => { report("runtime.connectNative"); throw new Error("Native messaging is not supported by ReedBrowser yet"); },
    sendNativeMessage: () => { report("runtime.sendNativeMessage"); return Promise.reject(new Error("Native messaging is not supported by ReedBrowser yet")); },
    setUninstallURL: () => undefined,
});
// getURL and getManifest are synchronous in real WebExtensions; wrapAll() turned them into
// promises, which made extensions like uBlock Origin die in start-up code such as
// `browser.runtime.getURL("").startsWith("moz-extension://")`.
runtime.getURL = (p) => baseUrl + String(p === undefined ? "" : p).replace(/^\//, "");
runtime.getManifest = () => JSON.parse(JSON.stringify(manifest));
runtime.connect = (a, b) => makePort((typeof a === "object" && a !== null ? a : b) || {}, null);  // synchronous: not promise-wrapped
runtime.onMessage = ev("runtime.onMessage");
runtime.onConnect = ev("runtime.onConnect");
runtime.onInstalled = ev("runtime.onInstalled");
runtime.onStartup = ev("runtime.onStartup");
runtime.onUpdateAvailable = ev("runtime.onUpdateAvailable");
runtime.onSuspend = ev("runtime.onSuspend");
// Messages from other extensions and web pages (externally_connectable) are not delivered yet; the events exist so
// add-ons that always register them (Proton Pass, Bitwarden) start normally.
runtime.onMessageExternal = ev("runtime.onMessageExternal");
runtime.onConnectExternal = ev("runtime.onConnectExternal");
runtime.onSuspendCanceled = ev("runtime.onSuspendCanceled");
runtime.onRestartRequired = ev("runtime.onRestartRequired");
runtime.onPerformanceWarning = ev("runtime.onPerformanceWarning");
runtime.requestUpdateCheck = () => Promise.resolve({ status: "no_update" });
runtime.getBackgroundPage = () => Promise.resolve(isBg ? window : null);
runtime.getContexts = () => Promise.resolve([]);
runtime.reload = () => { post("runtime.reload").catch(() => {}); };
runtime.OnInstalledReason = { INSTALL: "install", UPDATE: "update", BROWSER_UPDATE: "browser_update" };

// ---- storage ---------------------------------------------------------------
function storageArea(name) {
    return wrapAll({
        get: (k) => post("storage.get", { area: name, keys: k === undefined ? null : k }),
        set: (o) => post("storage.set", { area: name, items: o }),
        remove: (k) => post("storage.remove", { area: name, keys: k }),
        clear: () => post("storage.clear", { area: name }),
        getBytesInUse: () => 0,
        setAccessLevel: () => undefined,
        QUOTA_BYTES: name === "sync" ? 102400 : 10485760,
        MAX_ITEMS: 512, MAX_WRITE_OPERATIONS_PER_HOUR: 1800, MAX_WRITE_OPERATIONS_PER_MINUTE: 120,
        QUOTA_BYTES_PER_ITEM: 8192,
    });
}
const storage = {
    local: storageArea("local"), sync: storageArea("sync"), session: storageArea("session"),
    managed: wrapAll({ get: () => ({}) }),
    onChanged: ev("storage.onChanged"),
};
// Per-area StorageArea.onChanged(changes) (Firefox 101+; Bitwarden subscribes to storage.local.onChanged).
for (const area of ["local", "sync", "session", "managed"]) storage[area].onChanged = new Ev("storage." + area + ".onChanged");
{
    const all = storage.onChanged, fireAll = all._fire.bind(all);
    all._fire = (changes, area) => {
        fireAll(changes, area);
        if (storage[area] && storage[area].onChanged) storage[area].onChanged._fire(changes);
    };
}

// ---- tabs / windows (background only; content scripts get errors from the host) ----
const tabs = wrapAll({
    query: (q) => post("tabs.query", { q: q || {} }),
    get: (id) => post("tabs.get", { id }),
    getCurrent: () => undefined,
    create: (p) => post("tabs.create", { p: p || {} }),
    update: (a, b) => (typeof a === "number" ? post("tabs.update", { id: a, p: b || {} }) : post("tabs.update", { id: null, p: a || {} })),
    remove: (ids) => post("tabs.remove", { ids: Array.isArray(ids) ? ids : [ids] }),
    reload: (id) => post("tabs.reload", { id: typeof id === "number" ? id : null }),
    sendMessage: (id, message) => post("tabs.sendMessage", { id, message }).then(sendResult),
    connect: (id, info) => makePort(info || {}, id),
    executeScript: (a, b) => {
        const tabId = typeof a === "number" ? a : null, d = (typeof a === "number" ? b : a) || {};
        return post("tabs.executeScript", { tabId, code: d.code, file: d.file, world: d.world });
    },
    insertCSS: (a, b) => {
        const tabId = typeof a === "number" ? a : null, d = (typeof a === "number" ? b : a) || {};
        return post("tabs.insertCSS", { tabId, css: d.code, file: d.file });
    },
    removeCSS: (a, b) => {
        const tabId = typeof a === "number" ? a : null, d = (typeof a === "number" ? b : a) || {};
        return post("tabs.removeCSS", { tabId, css: d.code, file: d.file });
    },
    move: (ids, props) => post("tabs.move", { ids: Array.isArray(ids) ? ids : [ids], index: props && props.index !== undefined ? props.index : -1 }),
    duplicate: (id) => post("tabs.duplicate", { id }),
    goBack: (id) => post("tabs.goBack", { id: typeof id === "number" ? id : -1 }),
    goForward: (id) => post("tabs.goForward", { id: typeof id === "number" ? id : -1 }),
    getZoom: (id) => post("tabs.getZoom", { id: typeof id === "number" ? id : -1 }),
    setZoom: (a, b) => (typeof a === "number" && b !== undefined ? post("tabs.setZoom", { id: a, zoom: b }) : post("tabs.setZoom", { id: -1, zoom: a })),
    getZoomSettings: () => ({ mode: "automatic", scope: "per-origin", defaultZoomFactor: 1 }),
    setZoomSettings: () => undefined,
    captureVisibleTab: () => post("tabs.captureVisibleTab", {}),
    discard: () => post("tabs.discard", {}),
    hide: () => post("tabs.hide", {}),
    show: () => post("tabs.show", {}),
    highlight: () => post("tabs.highlight", {}).then(() => winObj),
    detectLanguage: () => "und",
    TAB_ID_NONE: -1,
});
tabs.connect = (id, info) => makePort(info || {}, id);  // synchronous: not promise-wrapped
for (const n of ["onCreated", "onUpdated", "onRemoved", "onActivated", "onReplaced", "onMoved", "onAttached", "onDetached", "onHighlighted", "onZoomChange"])
    tabs[n] = ["onReplaced", "onAttached", "onDetached", "onZoomChange"].includes(n) ? inertEv("tabs." + n) : ev("tabs." + n);

const winObj = { id: 1, focused: true, incognito: false, type: "normal", state: "normal", alwaysOnTop: false };
const withTabs = (opts) => (opts && opts.populate ? tabs.query({}).then((t) => Object.assign({}, winObj, { tabs: t })) : winObj);
const windows = wrapAll({
    getCurrent: withTabs, getLastFocused: withTabs, getAll: (o) => Promise.resolve(withTabs(o)).then((w) => [w]), get: (id, o) => withTabs(o),
    create: (o) => post("windows.create", { o: o || {} }),
    update: () => winObj, remove: () => undefined,
    WINDOW_ID_NONE: -1, WINDOW_ID_CURRENT: -2,
});
windows.onFocusChanged = ev("windows.onFocusChanged");  // one window: its id (1) or WINDOW_ID_NONE
for (const n of ["onCreated", "onRemoved"]) windows[n] = inertEv("windows." + n);

// ---- browser action (state is kept natively for the toolbar; no popup UI yet) ----
function actionApi() {
    const a = {};
    for (const m of ["setIcon", "setTitle", "setBadgeText", "setBadgeBackgroundColor", "setBadgeTextColor", "setPopup", "enable", "disable", "show", "hide"])
        a[m] = (d) => post("action.set", { name: m, details: d === undefined ? null : d });
    for (const m of ["getTitle", "getBadgeText", "getPopup", "getBadgeBackgroundColor"])
        a[m] = (d) => post("action.get", { name: m });
    wrapAll(a);
    a.onClicked = ev("action.onClicked");
    return a;
}

// ---- alarms (pure JS, background page) -------------------------------------
const alarmTimers = new Map(), alarmInfo = new Map();
const alarms = wrapAll({
    create: (a, b) => {
        const name = typeof a === "string" ? a : ""; const info = typeof a === "string" ? b : a || {};
        if (alarmTimers.has(name)) { clearTimeout(alarmTimers.get(name)); clearInterval(alarmTimers.get(name)); }
        const delay = info.when ? Math.max(0, info.when - Date.now()) : (info.delayInMinutes || info.periodInMinutes || 0) * 60000;
        const period = (info.periodInMinutes || 0) * 60000;
        const fire = () => ev("alarms.onAlarm")._fire({ name, scheduledTime: Date.now(), periodInMinutes: info.periodInMinutes });
        alarmInfo.set(name, { name, scheduledTime: Date.now() + delay, periodInMinutes: info.periodInMinutes });
        const t = setTimeout(() => { fire(); if (period) alarmTimers.set(name, setInterval(fire, period)); else { alarmTimers.delete(name); alarmInfo.delete(name); } }, delay);
        alarmTimers.set(name, t);
    },
    get: (n) => alarmInfo.get(n === undefined ? "" : n),
    getAll: () => [...alarmInfo.values()],
    clear: (n) => { n = n === undefined ? "" : n; const t = alarmTimers.get(n); clearTimeout(t); clearInterval(t); alarmTimers.delete(n); return alarmInfo.delete(n); },
    clearAll: () => { for (const t of alarmTimers.values()) { clearTimeout(t); clearInterval(t); } alarmTimers.clear(); alarmInfo.clear(); return true; },
});
alarms.onAlarm = ev("alarms.onAlarm");

// ---- i18n -------------------------------------------------------------------
const i18n = {
    getMessage(name, subs) {
        const m = messages && messages[name];
        if (!m) return "";
        let s = m.message || "";
        if (m.placeholders) for (const [k, v] of Object.entries(m.placeholders)) s = s.replace(new RegExp("\\$" + k + "\\$", "gi"), v.content);
        if (subs !== undefined) { if (!Array.isArray(subs)) subs = [subs]; s = s.replace(/\$(\d)/g, (x, i) => (subs[i - 1] === undefined ? "" : subs[i - 1])); }
        return s;
    },
    getUILanguage: () => navigator.language,
    getAcceptLanguages: () => Promise.resolve([navigator.language]),
    detectLanguage: () => Promise.resolve({ isReliable: false, languages: [] }),
};

// ---- misc namespaces -----------------------------------------------------------
const permissions = wrapAll({
    getAll: () => post("perm.getAll", {}),
    contains: (p) => post("perm.contains", { p: p || {} }),
    request: (p) => post("perm.request", { p: p || {} }),
    remove: (p) => post("perm.remove", { p: p || {} }),
});
permissions.onAdded = ev("permissions.onAdded");
permissions.onRemoved = ev("permissions.onRemoved");

// webRequest. Blocking listeners (extraInfoSpec "blocking") are answered synchronously through the
// web-process module (src/webprocess/): onBeforeRequest can cancel or redirect, onBeforeSendHeaders can
// cancel or rewrite request headers. onCompleted / onErrorOccurred / onHeadersReceived / onResponseStarted
// are observe-only (WebKitGTK exposes responses to the UI process only after the fact).
function patternToRegExp(p) {
    if (p === "<all_urls>") return /^(?:https?|wss?|ftp|data|file):/;
    const m = /^(\*|[a-z][a-z0-9+.-]*):\/\/([^\/]*)(\/.*)$/.exec(p);
    if (!m) return null;
    const esc = (t) => t.replace(/[.+?^${}()|[\]\\]/g, "\\$&").replace(/\*/g, ".*");
    const scheme = m[1] === "*" ? "(?:https?|wss?)" : esc(m[1]);
    const host = m[2] === "*" ? "[^/]*" : m[2].startsWith("*.") ? "(?:[^/]*\\.)?" + esc(m[2].slice(2)) : esc(m[2]);
    return new RegExp("^" + scheme + ":\\/\\/" + host + "(?::\\d+)?" + esc(m[3]) + "$");
}
// Events answered in the web-process round trip (every listener of these needs it, blocking or not).
const SYNC_EVENTS = new Set(["webRequest.onBeforeSendHeaders", "webRequest.onSendHeaders"]);
const reqEvents = [];
let syncUrlsSent = "";
function publishSyncUrls() {
    const urls = new Set();
    for (const e of reqEvents)
        for (const [, flt] of e._f) if (flt.blocking || SYNC_EVENTS.has(e._name)) for (const u of flt.urls) urls.add(u);
    const list = [...urls].sort();
    const key = JSON.stringify(list);
    if (key === syncUrlsSent) return;
    syncUrlsSent = key;
    post("webreq.blocking", { urls: list }).catch((err) => console.warn("webRequest blocking unavailable:", err && err.message));
}
class ReqEv extends Ev {
    constructor(name) { super(name); this._f = new Map(); reqEvents.push(this); }
    addListener(f, filter, extra) {
        if (typeof f !== "function") return;
        if (!filter || !Array.isArray(filter.urls)) throw new TypeError(this._name + ".addListener: filter.urls is required");
        this._l.add(f);
        const urls = filter.urls;
        const ex = Array.isArray(extra) ? extra : [];
        this._f.set(f, { urls, res: urls.map(patternToRegExp).filter(Boolean), types: filter.types, tabId: filter.tabId,
                         blocking: ex.includes("blocking"), headers: ex.includes("requestHeaders") || ex.includes("responseHeaders") });
        post("webreq.listen").catch(() => {});
        if (ex.includes("blocking") || SYNC_EVENTS.has(this._name)) publishSyncUrls();
    }
    removeListener(f) {
        const had = this._f.get(f);
        this._l.delete(f); this._f.delete(f);
        if (had && (had.blocking || SYNC_EVENTS.has(this._name))) publishSyncUrls();
    }
    _match(flt, d) {
        if (!flt.res.some((r) => r.test(d.url))) return false;  // a filter whose patterns all fail to parse matches nothing
        if (flt.types && !flt.types.includes(d.type)) return false;
        if (flt.tabId !== undefined && flt.tabId !== d.tabId) return false;
        return true;
    }
    _strip(flt, d) {
        if (flt.headers) return d;
        const c = Object.assign({}, d); delete c.requestHeaders; delete c.responseHeaders; return c;
    }
    // Observe path (UI process): listeners that block are served by _block instead, so nobody sees a request twice.
    _fire(d) {
        for (const f of [...this._l]) {
            const flt = this._f.get(f);
            if (!flt || flt.blocking || !this._match(flt, d)) continue;
            try { f(this._strip(flt, d)); } catch (e) { console.error(e); }
        }
    }
    // Synchronous path: returns the combined BlockingResponse.
    async _block(d, all) {
        const out = {};
        for (const f of [...this._l]) {
            const flt = this._f.get(f);
            if (!flt || (!all && !flt.blocking) || !this._match(flt, d)) continue;
            let r;
            try { r = f(this._strip(flt, d)); if (flt.blocking && r && typeof r.then === "function") r = await r; }
            catch (e) { console.error(e); continue; }
            if (!flt.blocking || !r || typeof r !== "object") continue;
            if (r.cancel) return { cancel: true };
            if (typeof r.redirectUrl === "string" && r.redirectUrl) return { redirectUrl: r.redirectUrl };
            if (Array.isArray(r.requestHeaders)) { out.requestHeaders = r.requestHeaders; d.requestHeaders = r.requestHeaders; }
        }
        return out;
    }
}
const webRequest = wrapAll({
    handlerBehaviorChanged: () => Promise.resolve(),
    MAX_HANDLER_BEHAVIOR_CHANGED_CALLS_PER_10_MINUTES: 20,
    ResourceType: Object.freeze({ MAIN_FRAME: "main_frame", SUB_FRAME: "sub_frame", STYLESHEET: "stylesheet", SCRIPT: "script", IMAGE: "image",
        OBJECT: "object", OBJECT_SUBREQUEST: "object_subrequest", XMLHTTPREQUEST: "xmlhttprequest", XSLT: "xslt", PING: "ping", BEACON: "beacon",
        XML_DTD: "xml_dtd", FONT: "font", MEDIA: "media", WEBSOCKET: "websocket", CSP_REPORT: "csp_report", IMAGESET: "imageset",
        WEB_MANIFEST: "web_manifest", SPECULATIVE: "speculative", OTHER: "other" }),
});
for (const n of ["onBeforeRequest", "onBeforeSendHeaders", "onSendHeaders", "onHeadersReceived", "onResponseStarted", "onCompleted", "onErrorOccurred"])
    webRequest[n] = (events["webRequest." + n] = new ReqEv("webRequest." + n));
for (const n of ["onAuthRequired", "onBeforeRedirect"]) webRequest[n] = inertEv("webRequest." + n);
// filterResponseData is deliberately absent (not a throwing stub) so feature checks such as uBlock Origin's
// `typeof browser.webRequest.filterResponseData === "function"` take their fallback path.
// "Primed listeners" (Firefox does the same): the UI only routes a request here because this extension's
// blocking patterns from the last session wanted it. Background scripts often register their listeners late
// (uBlock Origin's ES modules use top-level await, so it happens after the load event), so during startup a
// request waits for a matching blocking listener to exist instead of slipping through unfiltered.
const wrStart = Date.now();
const PRIME_MS = 8000;
async function primed(ev, d) {
    const has = () => [...ev._f.values()].some((f) => f.blocking && ev._match(f, d));
    while (!has() && Date.now() - wrStart < PRIME_MS) await new Promise((r) => setTimeout(r, 20));
}
if (ctx === "background") Object.defineProperty(self, "__reedWRBlock", {
    value: async (d) => {
        const req = Object.assign({}, d); delete req.requestHeaders;
        await primed(events["webRequest.onBeforeRequest"], req);
        const a = await events["webRequest.onBeforeRequest"]._block(req, false);
        if (a.cancel || a.redirectUrl) return a;
        const b = await events["webRequest.onBeforeSendHeaders"]._block(d, true);
        if (b.cancel) return b;
        events["webRequest.onSendHeaders"]._block(Object.assign({}, d), true).catch(() => {});
        return b.requestHeaders ? { requestHeaders: b.requestHeaders } : {};
    },
});

const webNavigation = wrapAll({
    getFrame: (d) => post("tabs.get", { id: d.tabId }).then((t) => ({ errorOccurred: false, url: t.url, parentFrameId: -1, processId: -1, frameId: 0 })),
    getAllFrames: (d) => post("tabs.get", { id: d.tabId }).then((t) => [{ errorOccurred: false, url: t.url, parentFrameId: -1, processId: -1, frameId: 0 }]),
});
for (const n of ["onBeforeNavigate", "onCommitted", "onDOMContentLoaded", "onCompleted"]) webNavigation[n] = ev("webNavigation." + n);  // top frame only
for (const n of ["onCreatedNavigationTarget", "onErrorOccurred", "onHistoryStateUpdated", "onReferenceFragmentUpdated"]) webNavigation[n] = inertEv("webNavigation." + n);

const cookies = wrapAll({
    get: (d) => post("cookies.get", { d }), getAll: (d) => post("cookies.getAll", { d: d || {} }),
    set: (d) => post("cookies.set", { d }), remove: (d) => post("cookies.remove", { d }),
    getAllCookieStores: () => post("cookies.getAllCookieStores", {}),
});
cookies.onChanged = inertEv("cookies.onChanged");

const menus = wrapAll({
    update: (id, props) => post("menus.update", { id: String(id), props: props || {} }),
    remove: (id) => post("menus.remove", { id: String(id) }),
    removeAll: () => post("menus.removeAll", {}),
    refresh: () => undefined,
});
let menuSeq = 0;
const menuClicks = new Map();
// create() returns the id synchronously (Firefox behaviour) and reports errors through the callback.
menus.create = (props, cb) => {
    const p = Object.assign({}, props);
    const id = p.id !== undefined ? p.id : "reedmenu" + (++menuSeq);
    p.id = String(id);
    if (typeof p.onclick === "function") menuClicks.set(p.id, p.onclick);
    delete p.onclick;
    post("menus.create", { props: p }).then(() => { if (cb) cb(); }, (e) => {
        runtime.lastError = { message: String((e && e.message) || e) };
        try { if (cb) cb(); } finally { runtime.lastError = undefined; }
    });
    return id;
};
menus.onClicked = ev("menus.onClicked");
menus.onClicked.addListener((info, tab) => { const f = menuClicks.get(String(info.menuItemId)); if (f) { try { f(info, tab); } catch (e) { console.error(e); } } });
menus.onShown = inertEv("menus.onShown");
menus.onHidden = inertEv("menus.onHidden");

const commands = wrapAll({
    getAll: () => post("commands.getAll", {}),
    update: (d) => post("commands.update", { name: d && d.name, shortcut: (d && d.shortcut) || "" }),
    reset: (name) => post("commands.reset", { name }),
});
commands.onCommand = ev("commands.onCommand");
commands.onChanged = inertEv("commands.onChanged");

// ---- notifications (desktop notifications through GNotification) ----------------
const notifications = wrapAll({
    create: (a, b) => (typeof a === "string" ? post("notifications.create", { id: a, opts: b || {} }) : post("notifications.create", { id: "", opts: a || {} })),
    update: () => false,
    clear: (id) => post("notifications.clear", { id: String(id) }),
    getAll: () => post("notifications.getAll", {}),
    getPermissionLevel: () => "granted",
});
for (const n of ["onClicked", "onClosed"]) notifications[n] = ev("notifications." + n);
notifications.onButtonClicked = inertEv("notifications.onButtonClicked");
notifications.onShown = inertEv("notifications.onShown");

// ---- downloads ----------------------------------------------------------------------
function blobToBase64(url) {
    return fetch(url).then((r) => r.arrayBuffer()).then((buf) => {
        const bytes = new Uint8Array(buf); let bin = "";
        for (let i = 0; i < bytes.length; i += 0x8000) bin += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
        return btoa(bin);
    });
}
const downloads = wrapAll({
    download: (o) => {
        o = Object.assign({}, o);
        if (typeof o.url === "string" && /^(blob|data):/.test(o.url)) {
            if (!o.filename && o.url.startsWith("data:")) o.filename = "download";
            return blobToBase64(o.url).then((data) => post("downloads.download", { o: { url: "", filename: o.filename || "download" }, data }));
        }
        return post("downloads.download", { o });
    },
    search: (q) => post("downloads.search", { q: q || {} }),
    erase: (q) => post("downloads.erase", { q: q || {} }),
    cancel: (id) => post("downloads.cancel", { id }),
    open: (id) => post("downloads.open", { id }),
    show: (id) => post("downloads.show", { id }),
    showDefaultFolder: () => post("downloads.showDefaultFolder", {}),
    removeFile: (id) => post("downloads.removeFile", { id }),
    pause: () => { throw new Error("Download cannot be paused"); },
    resume: () => { throw new Error("Download cannot be resumed"); },
    getFileIcon: () => "",
});
for (const n of ["onCreated", "onChanged", "onErased"]) downloads[n] = ev("downloads." + n);

// ---- bookmarks / history / search / sessions (browser data) ---------------------------
const dataCall = (op) => (a) => post(op, a || {});
const bookmarks = wrapAll({
    getTree: dataCall("bookmarks.getTree"),
    getChildren: (id) => post("bookmarks.getChildren", { id: String(id) }),
    getSubTree: (id) => post("bookmarks.getSubTree", { id: String(id) }),
    get: (ids) => post("bookmarks.get", { ids: Array.isArray(ids) ? ids.map(String) : [String(ids)] }),
    getRecent: (n) => post("bookmarks.getRecent", { n }),
    search: (q) => post("bookmarks.search", typeof q === "string" ? { query: q } : (q || {})),
    create: (b) => post("bookmarks.create", b || {}),
    update: (id, changes) => post("bookmarks.update", { id: String(id), changes: changes || {} }),
    remove: (id) => post("bookmarks.remove", { id: String(id) }),
    removeTree: (id) => post("bookmarks.remove", { id: String(id) }),
    move: () => undefined,
});
for (const n of ["onCreated", "onRemoved", "onChanged"]) bookmarks[n] = ev("bookmarks." + n);
for (const n of ["onMoved", "onChildrenReordered", "onImportBegan", "onImportEnded"]) bookmarks[n] = inertEv("bookmarks." + n);
const history = wrapAll({
    search: (q) => post("history.search", q || {}),
    getVisits: (d) => post("history.getVisits", d || {}),
    addUrl: (d) => post("history.addUrl", d || {}),
    deleteUrl: (d) => post("history.deleteUrl", d || {}),
    deleteRange: (d) => post("history.deleteRange", d || {}),
    deleteAll: () => post("history.deleteAll", {}),
});
for (const n of ["onVisited", "onVisitRemoved", "onTitleChanged"]) history[n] = inertEv("history." + n);
const search = wrapAll({
    get: () => post("search.get", {}),
    search: (d) => post("search.search", d || {}),
    query: (d) => post("search.search", d || {}),
});
const sessions = wrapAll({ getRecentlyClosed: () => [], restore: () => null, MAX_SESSION_RESULTS: 25, setTabValue: () => undefined, getTabValue: () => undefined, removeTabValue: () => undefined });
sessions.onChanged = inertEv("sessions.onChanged");
const idle = wrapAll({ queryState: () => "active", setDetectionInterval: () => undefined });
idle.onStateChanged = inertEv("idle.onStateChanged");

const privacyProp = () => wrapAll({ get: () => ({ value: "default", levelOfControl: "not_controllable" }), set: () => undefined, clear: () => undefined });
const privacy = { network: { webRTCIPHandlingPolicy: privacyProp(), networkPredictionEnabled: privacyProp(), prefetchingEnabled: privacyProp(), hyperlinkAuditingEnabled: privacyProp() } };

const management = wrapAll({
    getSelf: () => ({ id: __cfg.id, name: manifest.name, version: manifest.version, enabled: true, type: "extension", installType: "normal" }),
});

// ---- scripting (MV3) and contentScripts (MV2) ---------------------------------
const scripting = wrapAll({
    executeScript: (inj) => {
        const t = (inj && inj.target) || {};
        const args = { tabId: t.tabId === undefined ? null : t.tabId, files: inj.files || [], world: inj.world };
        if (typeof inj.func === "function") { args.func = inj.func.toString(); args.args = inj.args || []; }
        return post("scripting.executeScript", args);
    },
    insertCSS: (inj) => { const t = inj.target || {}; return post("scripting.insertCSS", { tabId: t.tabId === undefined ? null : t.tabId, css: inj.css, files: inj.files || [] }); },
    removeCSS: (inj) => { const t = inj.target || {}; return post("scripting.removeCSS", { tabId: t.tabId === undefined ? null : t.tabId, css: inj.css, files: inj.files || [] }); },
    registerContentScripts: (list) => post("scripting.registerContentScripts", { scripts: list }),
    unregisterContentScripts: (f) => post("scripting.unregisterContentScripts", { ids: (f && f.ids) || [] }),
    updateContentScripts: (list) => post("scripting.updateContentScripts", { scripts: list }),
    getRegisteredContentScripts: (f) => post("scripting.getRegisteredContentScripts", { ids: (f && f.ids) || [] }),
});
const contentScripts = wrapAll({
    register: (opts) => {
        const o = Object.assign({}, opts);
        const split = (arr) => { const files = [], code = []; for (const x of arr || []) { if (typeof x === "string") files.push(x); else if (x.file) files.push(x.file); else if (x.code) code.push(x.code); } return [files, code]; };
        const [jf, jc] = split(opts.js), [cf, cc] = split(opts.css);
        o.js = jf; o.jsCode = jc; o.css = cf; o.cssCode = cc;
        return post("contentScripts.register", { opts: o }).then((id) => ({ unregister: () => post("contentScripts.unregister", { ids: [id] }) }));
    },
});

const dnrCall = (op) => (a) => post("dnr." + op, a || {});
const declarativeNetRequest = wrapAll({
    updateDynamicRules: dnrCall("updateDynamicRules"), updateSessionRules: dnrCall("updateSessionRules"),
    getDynamicRules: dnrCall("getDynamicRules"), getSessionRules: dnrCall("getSessionRules"),
    getEnabledRulesets: dnrCall("getEnabledRulesets"), updateEnabledRulesets: dnrCall("updateEnabledRulesets"),
    getAvailableStaticRuleCount: dnrCall("getAvailableStaticRuleCount"), getDisabledRuleIds: dnrCall("getDisabledRuleIds"),
    updateStaticRules: dnrCall("noop"), setExtensionActionOptions: dnrCall("noop"),
    isRegexSupported: (o) => post("dnr.isRegexSupported", { regex: (o && o.regex) || "" }),
    getMatchedRules: dnrCall("getMatchedRules"),
    MAX_NUMBER_OF_STATIC_RULESETS: 100, MAX_NUMBER_OF_ENABLED_STATIC_RULESETS: 50,
    MAX_NUMBER_OF_DYNAMIC_RULES: 30000, MAX_NUMBER_OF_UNSAFE_DYNAMIC_RULES: 5000, GUARANTEED_MINIMUM_STATIC_RULES: 30000,
});

// ---- assemble -----------------------------------------------------------------
const real = {
    runtime, storage, tabs, windows, alarms, i18n, permissions, webRequest, webNavigation, menus, contextMenus: menus,
    commands, privacy, management, cookies, scripting, contentScripts, declarativeNetRequest,
    notifications, downloads, bookmarks, history, search, sessions, idle,
    extension: {
        getURL: runtime.getURL, inIncognitoContext: false, getBackgroundPage: () => (isBg ? window : null),
        getViews: () => [],  // extension pages live in separate web views here
        // ReedBrowser has no "allow file:// access" or "run in private windows" switches for extensions
        isAllowedFileSchemeAccess: cbify(() => false), isAllowedIncognitoAccess: cbify(() => false),
        get lastError() { return runtime.lastError; },
    },
    browserAction: actionApi(), action: actionApi(), pageAction: actionApi(),
};
function unsupported(path) {
    return new Proxy(function () {}, {
        get: (t, p) => (typeof p === "symbol" ? undefined : unsupported(path + "." + String(p))),
        apply: () => {
            report(path);
            const err = Promise.reject(new Error(path + " is not supported by ReedBrowser yet"));
            err.catch(() => {});
            return err;
        },
    });
}
// Namespaces ReedBrowser does not implement. Firefox only exposes a namespace when the extension asked for it
// (permission or manifest key), and never exposes Chrome-only ones: extensions feature-detect with
// `if (chrome.fontSettings)` / `if (browser.proxy)`, so an always-present stub would send them down a dead path
// (Dark Reader's popup hung on fontSettings). Requested-but-missing namespaces get a stub that reports its use.
// Unknown names return undefined, as in Firefox; bundlers probe `browser.default` / `__esModule`
// (webextension-polyfill interop, used by Proton Pass and Bitwarden) and must not get a stub back.
const declared = new Set((manifest.permissions || []).filter((x) => typeof x === "string"));
const NAMESPACE_GATES = {
    browserSettings: "browserSettings", captivePortal: "captivePortal", clipboard: "clipboardWrite",
    contextualIdentities: "contextualIdentities", find: "find", geckoProfiler: "geckoProfiler", identity: "identity",
    pkcs11: "pkcs11", proxy: "proxy", theme: "theme", topSites: "topSites", tabGroups: "tabGroups",
    devtools: (m) => !!m.devtools_page, omnibox: (m) => !!m.omnibox, sidebarAction: (m) => !!m.sidebar_action,
    userScripts: (m) => !!m.user_scripts || declared.has("userScripts"),
};
const gateOpen = (name) => {
    const g = NAMESPACE_GATES[name];
    return typeof g === "function" ? g(manifest) : g !== undefined && declared.has(g);
};
const api = new Proxy(real, {
    get: (t, p) => {
        if (p in t) return t[p];
        if (typeof p === "string" && gateOpen(p)) return unsupported(p);
        return undefined;
    },
    has: (t, p) => p in t || (typeof p === "string" && gateOpen(p)),
});
Object.defineProperty(self, "browser", { value: api, configurable: true, writable: true });
Object.defineProperty(self, "chrome", { value: api, configurable: true, writable: true });
