#!/usr/bin/env python3
"""ps5pkg.js reads a game packed by ps5-dump-forge (zstd and LZ4 asset packs).

kyo's HITMAN 3 1.038 (11-14) was packed into zstd packs: runtime/*.rpkg were no longer files on
disk, so ps5pkg never found chunk0.rpkg and the game showed "resource package has not been
loaded". This builds a small stand-in game folder (a synthetic chunk0.rpkg + chunk0patch1.rpkg
holding the entries the builder needs), packs it with the real ps5-dump-forge CLI into zstd and LZ4
packs, and checks that ps5pkg running on QuickJS (the console's hitman-qjs, host build) finds
chunk0 in each, reads it byte for byte, and builds the same package as from the loose folder.

The third kind is a game run straight from its Kraken .pkg (kraken-mount and TITAN-CORE; a report of 2026-11-23
said "chunk 397 names a pack file the index doesn't list"): the game folder holds only ampr_assets.index and
kraken.image, which names the .pkg, and the chunks are the package's own Kraken blocks. ps5-dump-forge makes the
.pkg here and this test writes the folder around it, laid out as kraken-mount's src/ampr_index.rs does.

usage: python3 -I tests/ps5pkg_packs.py [--keep] [--fixture]
  --fixture   also writes server/test/kraken_blocks.bin, blocks of every kind from that .pkg for `make krakentest`
  FORGE=<ps5-dump-forge CLI>   (macOS universal build from github.com/quer3q/ps5-dump-forge)
Needs: make -C server qjs-host
"""
import bisect, ctypes, hashlib, json, math, os, random, shutil, struct, subprocess, sys, tempfile, zlib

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


# ---- a game run from its Kraken .pkg

def kraken_decoder(work):
    """server/src/kraken.h as a library: decode(stored, even_len, mode, size) -> bytes."""
    src, lib = os.path.join(work, "kr.c"), os.path.join(work, "libkr.dylib")
    open(src, "w").write('#include "kraken.h"\nint kr(const uint8_t *s, size_t n, size_t e, unsigned m, uint8_t *o, size_t l)'
                         ' { return kraken_block(s, n, e, m, o, l); }\n')
    subprocess.run(["cc", "-O2", "-I" + os.path.join(ROOT, "server", "src"), "-shared", "-fPIC", "-o", lib, src], check=True)
    fn = ctypes.CDLL(lib).kr
    fn.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_size_t, ctypes.c_uint, ctypes.c_char_p, ctypes.c_size_t]

    def decode(stored, even, mode, size):
        out = ctypes.create_string_buffer(size)
        if fn(stored, len(stored), even, mode, out, size):
            raise ValueError("block does not decode")
        return out.raw
    return decode


def pkg_blocks(b):
    """[(mount offset, length, pkg offset, stored length, even_len, mode)] of a .pkg made by ps5-dump-forge; stored
    length 0 is a hole. The layout: kraken-mount's crates/kraken-mount-pkg/src (pkg.rs, outer.rs, kraken.rs)."""
    BLK, U = 0x10000, 0x40000
    q, i32 = (lambda b, o: struct.unpack_from("<Q", b, o)[0]), (lambda b, o: struct.unpack_from("<I", b, o)[0])
    assert b[:4] == b"\x7fFIH", b[:4]
    pfs = q(b, 0x10)
    outer = lambda i: b[pfs + i * BLK:pfs + (i + 1) * BLK]
    sb = b[q(b, 0x20):][:0x5a0]
    nodes = outer(i32(sb, 0xd8))

    def node(i):
        o = i * 0x2c8
        return q(nodes, o + 8), [i32(nodes, o + 0x64 + 36 * k + 32) for k in range(17)]

    def child(d, name):
        size, blocks = node(d)
        t, o = outer(blocks[0]), 0
        while o + 16 <= size:
            n, step = i32(t, o + 8), i32(t, o + 12)
            if t[o + 16:o + 16 + n] == name:
                return i32(t, o)
            o += step
        raise KeyError(name)

    def block_map(i):
        size, blocks = node(i)
        need = (size + BLK - 1) // BLK
        out = blocks[:12]
        if need > 12:  # one table of {digest, block} is enough for the sizes here
            t = outer(blocks[12])
            out += [i32(t, 36 * k + 32) for k in range(BLK // 36)]
        assert need <= len(out), "a bigger package than this test makes"
        return size, out[:need]
    uroot = child(0, b"uroot")
    size, m = block_map(child(uroot, b"naps_pkg_layout.dat"))
    naps = b"".join(outer(x) for x in m)[:size]
    _, image = block_map(child(uroot, b"pfs_image.dat"))
    assert image == list(range(image[0], image[0] + len(image))), "pfs_image.dat is in pieces"
    base = pfs + image[0] * BLK
    w0, w1 = q(naps, 0), q(naps, 8)
    assert (w0 >> 24) & 3 == 2, "not Kraken"
    files, ublocks, records = (w0 & 0xffffff) + 1, (w0 >> 32) & 0xffffff, ((w1 >> 24) & 0xffffff) + 2
    fidx = 16 + (w1 & 0xffffff) * 8
    rec = (fidx + files * 6 + (ublocks // 8 + 1) * 10 + 7) // 8 * 8 + 3
    marks = [(int.from_bytes(naps[fidx + 6 * i:fidx + 6 * i + 5], "little"), naps[fidx + 6 * i + 5]) for i in range(files)]
    mount = marks[-1][0]
    bounds = sorted({x for x, _ in marks})
    after = lambda x: next((y for y in bounds[bisect.bisect_right(bounds, x):]), mount)
    holes = {x: after(x) for x, kind in marks if kind == 0x40 and x < mount}
    recs = [int.from_bytes(naps[rec + 9 * i:rec + 9 * i + 9], "little") for i in range(records)]
    f = lambda v, lo, n: v >> lo & ((1 << n) - 1)
    out, cursor, logical, anchor = [], 0, 0, True

    def fill():
        nonlocal logical
        while logical in holes:
            stop = holes[logical]
            while logical < stop:
                n = min(stop - logical, U)
                out.append((logical, n, 0, 0, 0, 0))
                logical += n
    for i in range(records - 1):
        v = recs[i]
        if anchor:
            cursor, anchor = f(v, 26, 22) << 18 | f(v, 48, 18), False
            continue
        anchor = f(v, 66, 1) == 1
        fill()
        assert logical % U >> 4 == f(v, 0, 14), f"record {i}: the walk is off"
        cap = min(after(logical), logical + U)
        nxt = i + 2 if anchor else i + 1
        n = cap - logical
        if nxt + 1 < records:
            hole = holes.get(cap)
            at = (logical & ~(U - 1)) | f(recs[nxt], 0, 14) << 4
            if at <= logical & ~15:
                at += U
            if not (hole and hole % U >> 4 == f(recs[nxt], 0, 14)) and at + 16 <= cap:
                n = (at | f(recs[nxt - 1], 68, 4)) - logical
        end = cursor & ~(U - 1) | f(v, 48, 18)
        if end < cursor or (end == cursor and n > U // 2):
            end += U
        out.append((logical, n, base + cursor, end - cursor, f(v, 14, 17) + 1, f(v, 32, 5)))
        cursor, logical = end, logical + n
    fill()
    assert logical == mount, (logical, mount)
    return out


def kraken_folder(pkg, game, dst, decode):
    """The folder kraken-mount runs the game from; returns the blocks its index lists and the whole decoded image."""
    b = open(pkg, "rb").read()
    blocks = pkg_blocks(b)
    image = b"".join(decode(b[at:at + n], even, mode, size) if mode & 0b10010 or n != size else b[at:at + n]
                     if n else bytes(size) for _, size, at, n, even, mode in blocks)
    PAGE, BLOCK = 65536, 1 << 18
    os.makedirs(os.path.join(dst, "kraken"))
    paths = sorted(os.path.relpath(os.path.join(d, f), game).replace(os.sep, "/") for d, _, fs in os.walk(game) for f in fs)
    recs, chunks, strings, used, zeros = b"", b"", b"", [], False

    def text(x):
        nonlocal strings
        at = len(strings)
        strings += x.encode() + b"\0"
        return at, len(x.encode())
    for p in paths:
        data = open(os.path.join(game, p), "rb").read()
        at, n = text("/app0/" + p)
        if not p.startswith("runtime/"):  # loose, like the executables
            os.makedirs(os.path.dirname(os.path.join(dst, p)) or dst, exist_ok=True)
            open(os.path.join(dst, p), "wb").write(data)
            recs += struct.pack("<QQQIIIIIBBH", 1, len(data), 0, 0, 0, at, n, 0, 0, 0, 0)
            continue
        start = image.find(data)
        mine = [x for x in blocks if x[0] < start + len(data) and x[0] + x[1] > start]
        assert start >= 0 and mine[0][0] == start and len(mine) == (len(data) + BLOCK - 1) // BLOCK, (p, start, mine[:2])
        first = len(chunks) // 12
        for i, (_, size, off, stored, even, mode) in enumerate(mine):
            want = min(BLOCK, len(data) - i * BLOCK)
            if not stored:
                zeros = True
                loc, desc = PAGE | 1 << 48, want - 1
            elif mode & 0b10010 or stored != size:
                loc, desc = off | even << 40 | mode << 59, (stored - 1) | 2 << 20 | (0x10 if size > want else 0) << 22
            else:
                loc, desc = off, want - 1
            used.append((stored, even, mode, size))
            chunks += struct.pack("<QI", loc, desc)
        recs += struct.pack("<QQQIIIIIBBH", 1, len(data), 0, first, len(mine), at, n, 1, 18, 0, 0)
    vol = max((len(b) + PAGE - 1) // PAGE * PAGE, 2 * PAGE)
    packs = struct.pack("<QQIIII", vol - PAGE, vol, *text("kraken.pkg"), 2, PAGE)
    if zeros:
        packs += struct.pack("<QQIIII", BLOCK, PAGE + BLOCK, *text("kraken_zero.dat"), 2, PAGE)
        open(os.path.join(dst, "kraken_zero.dat"), "wb").write(bytes(PAGE + BLOCK))
    body = recs + chunks + packs + strings
    offs = [128, 128 + len(recs), 128 + len(recs) + len(chunks), 128 + len(recs) + len(chunks) + len(packs)]
    head = bytearray(struct.pack("<8sIIII16sQQIIIIQQQQQIIQ", b"AMPRPAK4", 4, 128, 0, 0x01020304, bytes(16), len(paths), len(chunks) // 12,
                                 len(packs) // 32, 48, 12, 32, *offs, len(strings), zlib.crc32(body), 0, 0))
    struct.pack_into("<I", head, 116, zlib.crc32(head))
    open(os.path.join(dst, "ampr_assets.index"), "wb").write(bytes(head) + body)
    open(os.path.join(dst, "kraken.image"), "w").write("kraken/" + os.path.basename(pkg))
    return blocks, b, image, used


def mixed_data():
    """Text, waves, tables, zeros, noise: only made here or from files of this repository that don't change with our code.
    It ends in a short block of text: which kinds of blocks come out depends on where the data is cut."""
    rnd = random.Random(47)
    text = b"".join(open(os.path.join(ROOT, p), "rb").read() for p in ("LICENSE", "server/third_party/quickjs/dtoa.c", "server/third_party/quickjs/libregexp.c"))
    wave = b"".join(struct.pack("<hh", int(9000 * math.sin(i / 37) + i % 5), int(7000 * math.cos(i / 91))) for i in range(70000))
    rows = b"".join(struct.pack("<IIfHBB", i, i * i & 0xffffff, i / 7, i % 700, i % 3, i % 251) for i in range(30000))
    noise = bytes(rnd.getrandbits(8) for _ in range(140000))
    few = bytes(rnd.choice(b"abcdefg ") for _ in range(200000))
    out = text + wave + rows + bytes(700000) + noise + text[:90000] + few + noise[:5000]
    return out + bytes(-len(out) % (1 << 18)) + text[:60000]


def write_fixture(path, blocks, b, image):
    """Small blocks of every mode in the package: "<4I" stored length, even_len, mode, length, crc32, then the bytes."""
    out, seen = b"", {}
    for at, size, off, n, even, mode in sorted(blocks, key=lambda x: x[3]):
        kind = (mode, n == size, size > 0x20000)
        if not n or seen.get(kind, 0) >= 2 or len(out) + n > 160_000:
            continue
        seen[kind] = seen.get(kind, 0) + 1
        out += struct.pack("<5I", n, even, mode, size, zlib.crc32(image[at:at + size])) + b[off:off + n]
    open(path, "wb").write(out)
    print(f"  fixture: {len(out)} bytes, (mode, stored as is, two halves) -> blocks: {seen}")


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
      const more = dir + "/runtime/more.bin";
      if (r.runtime.includes("more.bin"))
        r.more = require("crypto").createHash("sha256").update(__ps5pkg.readRange(more, 0, __ps5pkg.sizeOf(more)[0])).digest("hex");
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
        # Run from the .pkg: a file of more kinds of data, so most kinds of blocks occur.
        kgame = os.path.join(work, "kraken-game", "PPSA16387-app")
        shutil.copytree(game, kgame)
        open(os.path.join(kgame, "runtime", "more.bin"), "wb").write(mixed_data())
        pkg = os.path.join(work, "PPSA16387.pkg")
        r = subprocess.run([FORGE, "convert", kgame, "--to", "pkg", "--kraken", "smallest", "-o", pkg], capture_output=True, text=True)
        check(r.returncode == 0, "forge .pkg", (r.stdout + r.stderr)[-1500:])
        dirs["kraken"] = os.path.join(work, "PPSA16387-kraken")
        blocks, data, image, used = kraken_folder(pkg, kgame, dirs["kraken"], kraken_decoder(work))
        check({0b100, 0b10, 0b10010, 0b11011} <= {m for _, _, m, _ in used}, "kraken: raw, LZ and delta blocks are among the chunks",
              sorted({m for _, _, m, _ in used}))
        if "--fixture" in sys.argv:
            write_fixture(os.path.join(ROOT, "server", "test", "kraken_blocks.bin"), blocks, data, image)
        # The same folder before the game runs (nothing mounted at kraken/), then with a .pkg of another size there.
        dirs["kraken-off"] = dirs["kraken"] + "-off"
        shutil.copytree(dirs["kraken"], dirs["kraken-off"])
        dirs["kraken-other"] = dirs["kraken"] + "-other"
        shutil.copytree(dirs["kraken"], dirs["kraken-other"])
        open(os.path.join(dirs["kraken-other"], "kraken", "PPSA16387.pkg"), "wb").write(data + bytes(70000))
        os.rename(pkg, os.path.join(dirs["kraken"], "kraken", "PPSA16387.pkg"))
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
        for kind in ("loose", "zstd", "lz4", "kraken"):
            x = res[kind]
            check(not x.get("error"), f"{kind}: no error", x.get("error"))
            check(x.get("chunk0") and x["chunk0"].endswith("/runtime/chunk0.rpkg"), f"{kind}: chunk0 found", x)
            check(x.get("sha") == want_sha and x.get("size") == len(base), f"{kind}: chunk0 reads back byte for byte")
            check(x.get("mid") == base[262140:262150].hex(), f"{kind}: a read across the 256 KiB chunk boundary")
            check(x.get("runtime") == ["chunk0.rpkg", "chunk0patch1.rpkg"] + ["more.bin"] * (kind == "kraken") + ["packagedefinition.txt"],
                  f"{kind}: runtime/ lists the packed files", x.get("runtime"))
            print(f"         whatIn: {x.get('what')}")
        check(res["loose"]["onDisk"] is True and res["zstd"]["onDisk"] is False and res["lz4"]["onDisk"] is False,
              "packed chunk0 really came from the packs")
        pk = {k: open(res[k]["pkg"], "rb").read() for k in ("loose", "zstd", "lz4", "kraken") if res[k].get("pkg")}
        check(len(pk) == 4 and len(set(pk.values())) == 1,
              "the package built from zstd and LZ4 packs and from the .pkg is the same bytes as from the loose folder")
        check(res["kraken"].get("more") == hashlib.sha256(mixed_data()).hexdigest(), "kraken: every kind of data reads back")
        off, other = res["kraken-off"], res["kraken-other"]
        check("isn't there yet, it is once the game runs" in off["what"], "kraken: before the game runs the report says why", off["what"])
        check("is another one" in other["what"], "kraken: another .pkg in its place isn't read", other["what"])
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
