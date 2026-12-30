#!/usr/bin/env python3
"""ps5pkg.js on a stand-in console: where it finds a running game, and what its status file tells a report.

  - A report of 2026-11-16: the game ran in /mnt/sandbox/PPSA16387_001, and only _000 was looked at.
  - The same report had no ps5pkg-status.json, and one of 2026-12-02 said "waiting for the game" although the game had
    just loaded the package: one that was already right was never written into the status.

ps5pkg runs on QuickJS (hitman-qjs' host build); /mnt, /system_ex, /user and /data are folders of this test.

usage: python3 -I tests/ps5pkg_status.py        JSDIR=<another server/js> tests that one
Needs: make -C server qjs-host
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ps5pkg_packs as packs
from ps5pkg_packs import QJS, RESOURCES, check, make_game, read_types

JSDIR = os.environ.get("JSDIR", packs.JSDIR)
T = "PPSA16387"

TEST_JS = r"""
const fs = require("fs");
const root = __host.env("CONSOLE"), real = {};
const at = (p) => (/^\/(mnt|system_ex|user|data)(\/|$)/.test(p) ? root + p : p);
for (const f of ["existsSync", "statSync", "readdirSync", "openSync", "readFileSync"]) {
  real[f] = fs[f];
  fs[f] = (p, ...rest) => real[f].call(fs, typeof p === "string" ? at(p) : p, ...rest);
}
const seen = [];
for (const [what, a, b] of JSON.parse(__host.env("STEPS"))) {
  if (what === "move") { fs.mkdirSync(at(b).replace(/\/[^/]*$/, ""), { recursive: true }); fs.renameSync(at(a), at(b)); continue; }
  if (what === "folder") { fs.mkdirSync(at(a), { recursive: true }); continue; }
  __ps5pkg.ensure(true);
  let status = null;
  try { status = JSON.parse(real.readFileSync("ps5/ps5pkg-status.json", "utf8")); } catch (_) {}
  seen.push(status);
}
fs.writeFileSync("seen.json", JSON.stringify(seen));
process.exit(0);
"""


def main():
    if not os.path.exists(QJS):
        sys.exit(f"build the host backend first: make -C server qjs-host ({QJS} missing)")
    work = tempfile.mkdtemp(prefix="ps5pkg-status-")
    console, bundle_dir, data = (os.path.join(work, x) for x in ("console", "bundle", "data"))
    for d in (console, bundle_dir, data):
        os.makedirs(d)
    os.symlink(RESOURCES, os.path.join(bundle_dir, "resources"))   # next to the bundle, as in the payload
    bundle = os.path.join(bundle_dir, "test.js")
    open(bundle, "w").write(TEST_JS)
    make_game(os.path.join(console, "data", "closed"), read_types(os.path.join(RESOURCES, "dynamic_resources_h3.rpkg")))

    def run(*steps):
        """One run of hitman-qjs: the status after each look, and its log."""
        env = dict(os.environ, CONSOLE=console, STEPS=json.dumps(steps), PORT="0", HOST="127.0.0.1")
        r = subprocess.run([QJS, JSDIR, bundle, data], cwd=data, env=env, capture_output=True, text=True, timeout=120)
        return json.load(open(os.path.join(data, "seen.json"))), r.stdout + r.stderr

    rpkg = os.path.join(data, "ps5", "dynamic_resources_ps5.rpkg")
    box = f"/mnt/sandbox/{T}"
    try:
        print("the game runs in _001")
        (before, built), log = run(["look"], ["move", "/data/closed", box + "_001/app0"], ["look"])
        check(before["state"] == "waiting for the game" and before.get("package", 0) is None, "nothing there yet: waiting, no package", before)
        check(built["state"] == "built" and built["chunk0"] == f"{box}_001/app0/runtime/chunk0.rpkg", "found in _001 and built", built)
        check(built.get("repoEntries") == 5000 and built.get("patches") == 1 and built.get("running") == [T] and built.get("package", {}).get("entries") == 5000,
              "with the entries of the game's newest repository, its patch and the running game", built)
        made = os.stat(rpkg).st_mtime_ns if os.path.exists(rpkg) else 0

        print("the next run, with the package from the one before")
        (closed, again, same), log = run(["move", box + "_001/app0", "/data/closed"], ["look"], ["folder", box + "_000/app0"],
                                         ["move", "/data/closed", box + "_001/app0"], ["look"], ["look"])
        check(closed["state"] == "waiting for the game" and closed.get("running") == [] and closed.get("package", {}).get("entries") == 5000,
              "the game is closed: waiting, and the package there is named", closed)
        check(again["state"] == "built" and again.get("repoEntries") == 5000 and again.get("chunk0") == f"{box}_001/app0/runtime/chunk0.rpkg",
              "the game runs: the status says built, with the entries; an empty _000 is passed over", again)
        check([os.path.basename(p) for p, _ in again.get("sources", [])] == ["chunk0patch1.rpkg", "chunk0.rpkg"] and again.get("running") == [T] and again.get("error", 0) is None,
              "and names the game's packages", again)
        check(made and os.stat(rpkg).st_mtime_ns == made, "the package wasn't built again")
        check(same == again and log.count(" fits ") == 1, "said once, not at every look", log[-600:])

        print("an installed game with an update: the base in pfsmnt, the patch only in the sandbox")
        (union,), log = run(["move", box + "_001/app0/runtime/chunk0.rpkg", f"/mnt/sandbox/pfsmnt/{T}-app0/runtime/chunk0.rpkg"], ["look"])
        check(union["state"] == "built" and [p for p, _ in union.get("sources", [])] ==
              [f"{box}_001/app0/runtime/chunk0patch1.rpkg", f"/mnt/sandbox/pfsmnt/{T}-app0/runtime/chunk0.rpkg"], "the patch is found in _001", union)

        print("the game runs, and its files can't be used")
        (lost,), log = run(["move", f"/mnt/sandbox/pfsmnt/{T}-app0", "/data/away"], ["move", box + "_001", box + "_012"], ["look"])
        check(lost["state"] == "game running, chunk0.rpkg not found" and lost["running"] == [T] and any(p == box + "_012/app0" for p, _ in lost["tried"]),
              "it says so, with what the folder holds", lost)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("PASS" if not packs.fails else f"{packs.fails} FAILED")
    sys.exit(1 if packs.fails else 0)


if __name__ == "__main__":
    main()
