#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Drives the real browser with real key presses and checks privacy and session promises.

Usage: tools/test-browser.py build/reedbrowser
Uses its own X server, D-Bus and throwaway HOME; the user's profile and desktop are never touched, and nothing
is loaded from the internet. Exits with 77 ("skipped") when Xvfb, dbus-daemon or libXtst is missing.
"""
import ctypes, http.server, os, shutil, signal, socketserver, sqlite3, subprocess, sys, tempfile, threading, time, urllib.parse

SECRET = "MY-SECRET-BANK"
PAGES = {
    "/one": "<title>Page one</title>one",
    "/one2": "<title>Other site</title>other",
    "/typed": "<title>Typed</title>typed",
    # The attack: open about:blank, wait until the browser shows something private there, read it.
    "/attack": """<title>Attack</title><body onclick="w=window.open('about:blank');setInterval(()=>{let t;
        try{t=w.document.body.innerText.slice(0,2000)}catch(e){t='blocked'}fetch('/leak?'+encodeURIComponent(t))},150)"
        style="height:100vh;margin:0">click""",
    "/reach": """<title>Reach</title><script>fetch('reed://newtab/').then(r=>r.text()).then(t=>fetch('/leak?'+encodeURIComponent(t)))
        .catch(()=>fetch('/fetch-blocked'));setTimeout(()=>{location='reed://newtab/'},300);setTimeout(()=>fetch('/still-here'),900)</script>""",
}
# A small add-on: message to the background script, storage, tabs, and blocking webRequest.
ADDON = {
    "manifest.json": """{"manifest_version":2,"name":"Probe","version":"1.0","browser_specific_settings":{"gecko":{"id":"probe@example.org"}},
        "permissions":["storage","tabs","webRequest","webRequestBlocking","<all_urls>"],"background":{"scripts":["bg.js"]},
        "content_scripts":[{"matches":["<all_urls>"],"js":["cs.js"]}]}""",
    "bg.js": """browser.webRequest.onBeforeRequest.addListener(d=>({cancel:true}),{urls:["*://*/addon-must-block*"]},["blocking"]);
        browser.runtime.onMessage.addListener(async m=>{await browser.storage.local.set({k:m.v});const r=await browser.storage.local.get("k");
        const t=await browser.tabs.query({});return r.k+"-"+t.length});""",
    "cs.js": """if(location.pathname.startsWith("/one")){browser.runtime.sendMessage({v:42}).then(r=>fetch("/addon-answer-"+r));
        fetch("/addon-must-block-"+location.hostname).catch(()=>{}).finally(()=>fetch("/addon-block-done-"+location.hostname))}""",
}
requests, failures = [], 0


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args): pass

    def do_GET(self):
        requests.append(urllib.parse.unquote(self.path))
        if self.path == "/late": time.sleep(1.2)
        body = PAGES.get(self.path.split("?")[0], "ok").encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def check(ok, what):
    global failures
    print(("PASS  " if ok else "FAIL  ") + what, flush=True)
    failures += not ok


def wait(condition, seconds=10):
    end = time.time() + seconds
    while time.time() < end:
        if condition(): return True
        time.sleep(0.1)
    return False


class Keyboard:
    """Real X11 input through the XTest extension."""
    NAMES = {"/": "slash", ":": "colon", ".": "period", "-": "minus"}

    def __init__(self, display):
        self.x, self.t = ctypes.CDLL("libX11.so.6"), ctypes.CDLL("libXtst.so.6")
        p, ul = ctypes.c_void_p, ctypes.c_ulong
        self.x.XOpenDisplay.restype, self.x.XStringToKeysym.restype, self.x.XKeysymToKeycode.restype = p, ul, ctypes.c_ubyte
        self.x.XKeysymToKeycode.argtypes, self.x.XSync.argtypes = [p, ul], [p, ctypes.c_int]
        self.x.XkbKeycodeToKeysym.argtypes, self.x.XkbKeycodeToKeysym.restype = [p, ctypes.c_ubyte, ctypes.c_int, ctypes.c_int], ul
        self.x.XDefaultRootWindow.argtypes, self.x.XDefaultRootWindow.restype = [p], ul
        self.x.XQueryTree.argtypes = [p, ul, p, p, p, p]
        self.x.XSetInputFocus.argtypes = [p, ul, ctypes.c_int, ul]
        self.t.XTestFakeKeyEvent.argtypes = [p, ctypes.c_uint, ctypes.c_int, ul]
        self.t.XTestFakeButtonEvent.argtypes = [p, ctypes.c_uint, ctypes.c_int, ul]
        self.t.XTestFakeMotionEvent.argtypes = [p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ul]
        # Xlib ends the whole program on any error, such as focusing a window that is not visible yet.
        self.on_error = ctypes.CFUNCTYPE(ctypes.c_int, p, p)(lambda display, event: 0)
        self.x.XSetErrorHandler(self.on_error)
        self.d = self.x.XOpenDisplay(display.encode())

    def focus(self):
        """There is no window manager, so give the newest window the keyboard."""
        root, a, b, kids, n = self.x.XDefaultRootWindow(self.d), ctypes.c_ulong(), ctypes.c_ulong(), ctypes.POINTER(ctypes.c_ulong)(), ctypes.c_uint()
        self.x.XQueryTree(self.d, root, ctypes.byref(a), ctypes.byref(b), ctypes.byref(kids), ctypes.byref(n))
        if n.value: self.x.XSetInputFocus(self.d, kids[n.value - 1], 1, 0)
        self.x.XSync(self.d, 0)
        return n.value

    def event(self, code, down):
        self.t.XTestFakeKeyEvent(self.d, code, down, 0); self.x.XSync(self.d, 0); time.sleep(0.012)

    def code(self, name): return self.x.XKeysymToKeycode(self.d, self.x.XStringToKeysym(name.encode()))

    def key(self, combo):
        *mods, key = combo.split("+")
        mods = [self.code({"ctrl": "Control_L", "alt": "Alt_L"}[m]) for m in mods]
        for m in mods: self.event(m, 1)
        self.event(self.code(key), 1); self.event(self.code(key), 0)
        for m in reversed(mods): self.event(m, 0)
        time.sleep(0.15)

    def type(self, text):
        for ch in text:
            sym = self.x.XStringToKeysym(self.NAMES.get(ch, ch).encode()); code = self.x.XKeysymToKeycode(self.d, sym)
            shift = self.x.XkbKeycodeToKeysym(self.d, code, 0, 0) != sym
            if shift: self.event(self.code("Shift_L"), 1)
            self.event(code, 1); self.event(code, 0)
            if shift: self.event(self.code("Shift_L"), 0)

    def click(self, x, y):
        self.t.XTestFakeMotionEvent(self.d, -1, x, y, 0); self.x.XSync(self.d, 0); time.sleep(0.1)
        for down in (1, 0): self.t.XTestFakeButtonEvent(self.d, 1, down, 0); self.x.XSync(self.d, 0); time.sleep(0.05)


def main():
    if len(sys.argv) != 2: sys.exit(__doc__)
    binary = os.path.abspath(sys.argv[1])
    try: ctypes.CDLL("libXtst.so.6")
    except OSError: print("SKIP  libXtst is not installed"); return 77
    for tool in ("Xvfb", "dbus-daemon"):
        if not shutil.which(tool): print(f"SKIP  {tool} is not installed"); return 77
    home = tempfile.mkdtemp(prefix="reed-browser-test-")
    children = []
    try:
        r, w = os.pipe()
        children.append(subprocess.Popen(["Xvfb", "-displayfd", str(w), "-screen", "0", "1280x800x24", "-nolisten", "tcp"], pass_fds=[w], stderr=subprocess.DEVNULL))
        os.close(w)
        display = ":" + os.fdopen(r).readline().strip()
        with open(f"{home}/bus.conf", "w") as f:  # a bus that starts no services (portals, gvfs, ...) of its own
            f.write(f"""<busconfig><type>session</type><listen>unix:dir={home}</listen><policy context="default"><allow send_destination="*" eavesdrop="true"/>
                <allow eavesdrop="true"/><allow own="*"/></policy></busconfig>""")
        bus = subprocess.Popen(["dbus-daemon", f"--config-file={home}/bus.conf", "--print-address", "--nofork"], stdout=subprocess.PIPE, text=True, stderr=subprocess.DEVNULL,
                               env={"PATH": os.environ["PATH"], "HOME": home, "XDG_RUNTIME_DIR": home})
        children.append(bus)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("XDG_", "DBUS_", "WAYLAND", "GNUSTEP"))}
        env.update(HOME=home, XDG_RUNTIME_DIR=home, DISPLAY=display, GDK_BACKEND="x11", GSETTINGS_BACKEND="memory", GTK_A11Y="none",
                   LC_ALL="C.UTF-8", DBUS_SESSION_BUS_ADDRESS=bus.stdout.readline().strip())
        server = Server(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        base = f"127.0.0.1:{server.server_port}"
        data = f"{home}/.local/share/reedbrowser"
        os.makedirs(data)

        def db(sql, *args):
            con = sqlite3.connect(f"{data}/browser.sqlite3", timeout=5)
            with con: rows = con.execute(sql, args).fetchall()
            con.close()
            return rows

        def start():
            log = open(f"{home}/log", "ab")
            p = subprocess.Popen([binary], env=env, stdout=log, stderr=log)
            children.append(p)
            wait(lambda: kb.focus() > 0); time.sleep(2); kb.focus()
            return p

        # Filter lists come from the internet; switch them all off before the first start.
        ids = [line.split('"')[1] for line in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../src/filters.cpp")) if line.strip().startswith('{"') and "http" in line]
        db("CREATE TABLE meta(k TEXT PRIMARY KEY, v TEXT NOT NULL)")
        db("INSERT INTO meta VALUES('import_offered','1')")
        for i in ids: db("INSERT INTO meta VALUES(?,?)", f"filters_{i}", "0")
        db("CREATE TABLE bookmarks(id INTEGER PRIMARY KEY, title TEXT NOT NULL, uri TEXT NOT NULL UNIQUE, created INTEGER NOT NULL)")
        db("INSERT INTO bookmarks(title,uri,created) VALUES(?,?,1)", SECRET, "https://bank.example/")
        os.makedirs(f"{home}/probe")
        for name, text in ADDON.items():
            with open(f"{home}/probe/{name}", "w") as f: f.write(text)
        subprocess.run([binary, "--install-extension", f"{home}/probe", "--yes"], env=env, check=True, capture_output=True, timeout=30)
        kb = Keyboard(display)
        go = lambda path: (kb.key("ctrl+l"), kb.type(base + path), kb.key("Return"))
        seen = lambda path: lambda: any(q.startswith(path) for q in requests)

        browser = start()
        go("/one"); check(wait(seen("/one")), "opens a typed address")
        check(wait(seen("/addon-answer-42-1")), "an add-on can use messages, storage and tabs")
        check(wait(seen("/addon-block-done-127")) and not seen("/addon-must-block")(), "an add-on can block a request on the first page")
        kb.key("ctrl+l"); kb.type(f"localhost:{server.server_port}/one2"); kb.key("Return")  # another site: a new web process
        check(wait(seen("/addon-block-done-localhost")) and not seen("/addon-must-block-localhost")(), "... and right after switching to another site")
        go("/late"); time.sleep(0.4); kb.key("ctrl+l"); time.sleep(1.6)  # the page arrives while the address is selected
        kb.type(base + "/after"); kb.key("Return")
        check(wait(seen("/after"), 4), "a page that finishes loading does not disturb the selected address")
        kb.key("alt+Home"); time.sleep(0.6); kb.type(base + "/box"); kb.key("Return")
        check(wait(seen("/box"), 4), "the search box on the new-tab page opens addresses")
        go("/reach"); check(wait(seen("/fetch-blocked")), "a website cannot fetch the new-tab page")
        check(wait(seen("/still-here")), "a website cannot send the tab to the new-tab page")
        go("/attack"); wait(seen("/attack")); time.sleep(0.8)
        kb.click(700, 400); check(wait(seen("/leak")), "(the attack page runs)")
        kb.key("alt+Home"); time.sleep(1.5)
        kb.key("ctrl+Page_Up"); kb.key("ctrl+d"); time.sleep(1.5)
        check(not any(SECRET in q for q in requests), "a website cannot read bookmarks in a tab it opened")
        kb.key("ctrl+t"); time.sleep(0.8); kb.type(base + "/typed"); kb.key("Return")
        check(wait(seen("/typed")), "typing works right after Ctrl+T")
        tabs = lambda: [u for (u,) in db("SELECT uri FROM session ORDER BY pos")]
        check(wait(lambda: any("/typed" in u for u in tabs())), "the session is saved while browsing")
        before = tabs()
        browser.send_signal(signal.SIGKILL); browser.wait()
        check(tabs() == before and len(before) >= 2, "the session survives a crash")
        requests.clear()
        browser = start()
        time.sleep(1.5)
        check(tabs() == before, "restored tabs that were never opened stay in the session")
        browser.terminate(); browser.wait(10)
        check(tabs() == before, "logging out (SIGTERM) keeps the session")
    finally:
        for p in reversed(children):
            if p.poll() is None: p.terminate()
        for p in children:
            try: p.wait(5)
            except subprocess.TimeoutExpired: p.kill()
        if failures: print("requests:", [q[:80] for q in requests]); print(open(f"{home}/log", errors="replace").read()[-3000:] if os.path.exists(f"{home}/log") else "")
        shutil.rmtree(home, ignore_errors=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
