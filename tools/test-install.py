#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
"""Installing and updating extensions from the command line: a bad package must never damage what is installed.
Usage: tools/test-install.py build/reedbrowser   (uses a throwaway HOME, needs no display)"""
import io, json, os, subprocess, sys, tempfile, zipfile

failures = 0


def check(ok, what, detail=""):
    global failures
    print(("PASS  " if ok else "FAIL  ") + what + ("" if ok else "  " + detail))
    failures += not ok


def xpi(version, extra=()):
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w") as z:
        z.writestr("manifest.json", json.dumps({"manifest_version": 2, "name": "Test", "version": version,
                                                "browser_specific_settings": {"gecko": {"id": "test@example.org"}}}))
        for name, data in extra: z.writestr(name, data)
    return out.getvalue()


with tempfile.TemporaryDirectory(prefix="reed-install-test-") as home:
    env = {k: v for k, v in os.environ.items() if not k.startswith("XDG_")}
    env.update(HOME=home, XDG_RUNTIME_DIR=home)
    ext_dir = os.path.join(home, ".local/share/reedbrowser/extensions")

    def install(data):
        path = os.path.join(home, "package.xpi")
        with open(path, "wb") as f: f.write(data)
        r = subprocess.run([os.path.abspath(sys.argv[1]), "--install-extension", path, "--yes"], env=env, capture_output=True, text=True, timeout=30)
        return r.returncode, r.stdout + r.stderr

    def installed():
        found = []
        for d in sorted(os.listdir(ext_dir)) if os.path.isdir(ext_dir) else []:
            m = os.path.join(ext_dir, d, "manifest.json")
            if os.path.isdir(os.path.join(ext_dir, d)): found.append((d.startswith("."), json.load(open(m))["version"] if os.path.exists(m) else None))
        return found

    code, out = install(xpi("1.0", [("data.bin", os.urandom(300000))]))
    check(code == 0 and installed() == [(False, "1.0")], "installs a package", out)
    good = xpi("2.0", [("data.bin", os.urandom(300000))])
    code, out = install(good[:200000])
    check(code != 0 and installed() == [(False, "1.0")], "a truncated update is refused and the old version stays", f"{code} {installed()} {out}")
    code, out = install(xpi("2.0", [("../../escaped", "x")]))
    escaped = [os.path.join(r, f) for r, _, fs in os.walk(home) for f in fs if f == "escaped"]
    check(all(p.startswith(ext_dir + "/test") for p in escaped), "a package cannot write outside its folder", str(escaped))
    code, out = install(good)
    check(code == 0 and installed() == [(False, "2.0")], "a good update replaces the old version and leaves nothing behind", f"{code} {installed()} {out}")
sys.exit(1 if failures else 0)
