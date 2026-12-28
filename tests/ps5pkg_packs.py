#!/usr/bin/env python3
"""ps5pkg.js reads a game packed by ps5-dump-forge (zstd and LZ4 asset packs).

kyo's HITMAN 3 1.038 (11-14) was packed into zstd packs: runtime/*.rpkg were no longer files on
disk, so ps5pkg never found chunk0.rpkg and the game showed "resource package has not been
loaded". This builds a small stand-in game folder (a synthetic chunk0.rpkg + chunk0patch1.rpkg
holding the entries the builder needs), packs it with the real ps5-dump-forge CLI into zstd and LZ4
packs, and checks that ps5pkg running on QuickJS (the console's hitman-qjs, host build) finds
chunk0 in each, reads it byte for byte, and builds the same package as from the loose folder.

usage: python3 -I tests/ps5pkg_packs.py [--keep]
  FORGE=<ps5-dump-forge CLI>   (macOS universal build from github.com/quer3q/ps5-dump-forge)
Needs: make -C server qjs-host
"""
import hashlib, json, os, random, shutil, struct, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QJS = os.path.join(ROOT, "server", "build", "qjs-hitman-host")
JSDIR = os.path.join(ROOT, "server", "js")
RESOURCES = os.path.join(ROOT, "server", "peacock", "resources")
FORGE = os.environ.get("FORGE", "ps5-dump-forge")
MASK56 = (1 << 56) - 1
fails = 0


def check(ok, what, extra=""):
    global fails
    print(("  ok   " if ok else "  FAIL ") + what + ("" if ok else f"  {extra}"))
    fails += 0 if ok else 1


def runtime_id(p):
    return int.from_bytes(hashlib.md5(p.lower().encode()).digest()[:8], "big") & MASK56


BASE_REPO = runtime_id("[assembly:/repository/pro.repo].ps5_repo")
REKEY = [
    "[assembly:/localization/hitman6/conversations/ui/pro/menutext_drp.sweetmenutext].{}_localized-textlist",
    "[assembly:/_pro/online/default/cloudstorage/resources/pages/common/views/debriefing/"
    "debriefingfailedbuttons.json].{}_json",
]


def read_types(pkg):
    """id -> resource type of every entry in an RPKG (Peacock's H3 package here)."""
    b = open(pkg, "rb").read()
    off = {b"2KPR": 13, b"GKPR": 4}[b[:4]]
    count, isize, _ = struct.unpack_from("<III", b, off)
    at = off + 12
    table, out, t = at + isize, {}, 0
    for i in range(count):
        h = struct.unpack_from("<Q", b, at + i * 20)[0]
        out[h] = b[table + t:table + t + 4][::-1].decode("latin1")
        t += 24 + struct.unpack_from("<I", b, table + t + 4)[0]
    return out


def rpkg(entries, patch=False):
    """A GKPR package: entries = [(id, type, data)], data stored raw (no LZ4, no XOR)."""
    # table entry: type (stored reversed), ref size 0, 0, size, 8 zero bytes
    table = b"".join(t.encode("latin1")[::-1] + struct.pack("<IIIQ", 0, 0, len(d), 0) for _, t, d in entries)
    head_len = 4 + 12 + (4 if patch else 0)
    index_len = 20 * len(entries)
    data_at = head_len + index_len + len(table)
    index, pos = b"", data_at
    for h, _, d in entries:
        index += struct.pack("<QQI", h, pos, 0)
        pos += len(d)
    head = b"GKPR" + struct.pack("<III", len(entries), index_len, len(table)) + (struct.pack("<I", 0) if patch else b"")
    return head + index + table + b"".join(d for _, _, d in entries)


def make_game(game, types):
    rnd = random.Random(16387)
    os.makedirs(os.path.join(game, "sce_sys"))
    os.makedirs(os.path.join(game, "runtime"))
    json.dump({"titleId": "PPSA16387", "contentId": "EP0082-PPSA16387_00-HITMAN3000000000",
               "contentVersion": "01.038.000", "applicationCategoryType": 0,
               "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "HITMAN 3"}}},
              open(os.path.join(game, "sce_sys", "param.json"), "w"))
    open(os.path.join(game, "eboot.bin"), "wb").write(b"\x7fELF" + bytes(4092))
    rekey = [(runtime_id(p.replace("{}", "ps5")), types[runtime_id(p.replace("{}", "pc"))], b'{"stand-in": true}' * 50)
             for p in REKEY]

    def repo(n):
        return json.dumps([{"ID_": "%08x-0000-4000-8000-%012x" % (i, i), "Name": f"item {i}", "Tags": ["x"] * 3}
                           for i in range(n)]).encode()
    # Random filler first, so the repository starts past the first 256 KiB chunk and spans several
    # (raw chunks and zstd chunks both get read).
    filler = bytes(rnd.getrandbits(8) for _ in range(300_000))
    base = rpkg([(0x0011223344556677, "TEMP", filler), (BASE_REPO, "REPO", repo(4000))] + rekey)
    patch = rpkg([(BASE_REPO, "REPO", repo(5000))], patch=True)
    open(os.path.join(game, "runtime", "chunk0.rpkg"), "wb").write(base)
    open(os.path.join(game, "runtime", "chunk0patch1.rpkg"), "wb").write(patch)
    open(os.path.join(game, "runtime", "packagedefinition.txt"), "w").write("@chunk patchlevel=1\n")
    return base, patch


def chunk_codecs(index, kind):
    b = open(index, "rb").read()
    if kind == "zstd":
        chunks, off = struct.unpack_from("<QQ", b, 48)[0], struct.unpack_from("<Q", b, 64)[0]
        return {struct.unpack_from("<Q", b, off + 8 * i)[0] >> 62 for i in range(chunks)}
    chunks, off = struct.unpack_from("<Q", b, 48)[0], struct.unpack_from("<Q", b, 80)[0]
    return {(struct.unpack_from("<I", b, off + 12 * i + 8)[0] >> 20) & 3 for i in range(chunks)}


TEST_JS = r"""
const fs = require("fs");
const out = {};
for (const [k, dir] of Object.entries(JSON.parse(__host.env("PACK_DIRS")))) {
  const r = out[k] = {};
  try {
    r.what = __ps5pkg.whatIn(dir);
    const c = __ps5pkg.chunk0In(dir);
    r.chunk0 = c || null;
    r.onDisk = c ? fs.existsSync(c) : null;
    r.runtime = __ps5pkg.listDir(dir + "/runtime").sort();
    if (c) {
      const [size] = __ps5pkg.sizeOf(c);
      r.size = size;
      r.sha = require("crypto").createHash("sha256").update(__ps5pkg.readRange(c, 0, size)).digest("hex");
      r.mid = __ps5pkg.readRange(c, 262140, 10).toString("hex");
      const o = __host.env("OUT_DIR") + "/" + k + ".rpkg";
      __ps5pkg.build({ chunk0: c, out: o, resources: __host.env("RESOURCES") });
      r.pkg = o;
    }
  } catch (e) { r.error = String(e && e.stack || e); }
}
fs.writeFileSync(__host.env("OUT_DIR") + "/result.json", JSON.stringify(out, null, 1));
process.exit(0);
"""


def main(keep):
    if not os.path.exists(QJS):
        sys.exit(f"build the host backend first: make -C server qjs-host ({QJS} missing)")
    work = tempfile.mkdtemp(prefix="ps5pkg-packs-")
    try:
        types = read_types(os.path.join(RESOURCES, "dynamic_resources_h3.rpkg"))
        game = os.path.join(work, "PPSA16387-app")
        base, patch = make_game(game, types)
        print("ps5-dump-forge packs the stand-in game")
        dirs = {"loose": game}
        for kind, args in (("zstd", ["--to", "folder", "--zstd-pack"]), ("lz4", ["--to", "lz4"])):
            dst = os.path.join(work, f"PPSA16387-{kind}")
            r = subprocess.run([FORGE, "convert", game, *args, "-o", dst], capture_output=True, text=True)
            check(r.returncode == 0, f"forge {kind} pack", (r.stdout + r.stderr)[-1500:])
            index = {"zstd": "ampr_zstd.index", "lz4": "ampr_assets.index"}[kind]
            check(os.path.exists(os.path.join(dst, index)), f"{kind}: {index} written")
            check(not os.path.exists(os.path.join(dst, "runtime", "chunk0.rpkg")),
                  f"{kind}: runtime/chunk0.rpkg is not on disk (packed)", os.listdir(dst))
            dirs[kind] = dst
            codecs = chunk_codecs(os.path.join(dst, index), kind)
            check({0, 1} <= codecs, f"{kind}: the packs hold both raw and compressed chunks", codecs)
        out_dir = os.path.join(work, "out")
        os.makedirs(out_dir)
        bundle = os.path.join(work, "test.js")
        open(bundle, "w").write(TEST_JS)
        env = dict(os.environ, PACK_DIRS=json.dumps(dirs), OUT_DIR=out_dir, RESOURCES=RESOURCES, PORT="0", HOST="127.0.0.1")
        r = subprocess.run([QJS, JSDIR, bundle, work], env=env, capture_output=True, text=True, timeout=300)
        log = r.stdout + r.stderr
        res = json.load(open(os.path.join(out_dir, "result.json")))
        print("ps5pkg on QuickJS")
        want_sha = hashlib.sha256(base).hexdigest()
        for kind in ("loose", "zstd", "lz4"):
            x = res[kind]
            check(not x.get("error"), f"{kind}: no error", x.get("error"))
            check(x.get("chunk0") and x["chunk0"].endswith("/runtime/chunk0.rpkg"), f"{kind}: chunk0 found", x)
            check(x.get("sha") == want_sha and x.get("size") == len(base), f"{kind}: chunk0 reads back byte for byte")
            check(x.get("mid") == base[262140:262150].hex(), f"{kind}: a read across the 256 KiB chunk boundary")
            check(x.get("runtime") == ["chunk0.rpkg", "chunk0patch1.rpkg", "packagedefinition.txt"],
                  f"{kind}: runtime/ lists the packed files", x.get("runtime"))
            print(f"         whatIn: {x.get('what')}")
        check(res["loose"]["onDisk"] is True and res["zstd"]["onDisk"] is False and res["lz4"]["onDisk"] is False,
              "packed chunk0 really came from the packs")
        pk = {k: open(res[k]["pkg"], "rb").read() for k in ("loose", "zstd", "lz4") if res[k].get("pkg")}
        check(len(pk) == 3 and pk["zstd"] == pk["loose"] and pk["lz4"] == pk["loose"],
              "the package built from zstd and LZ4 packs is the same bytes as from the loose folder")
        ids = json.load(open(res["zstd"]["pkg"].replace(".rpkg", ".ids.json")))
        check(len(ids) == 5000, "the patch's repository won (chunk0patch1 read from the packs)", len(ids))
        check("in zstd packs" in log and "in lz4 packs" in log, "the log says the files came from the packs",
              [l for l in log.splitlines() if "ps5pkg" in l][-6:])
    finally:
        if keep:
            print("kept", work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    print("PASS" if not fails else f"{fails} FAILED")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main("--keep" in sys.argv)
