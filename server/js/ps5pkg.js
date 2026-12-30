// Builds the PS5 dynamic resources package on the console itself (port of
// release/backend/build-ps5-package.mjs, which needed a PC). The game loads
// [assembly:/repository/pro.repo](fullgame,dynamic).ps5_repo from the package it downloads and goes
// offline without it; no PS5 game package contains that resource, so it is made from the console's
// own base repository plus Peacock's H3 package. Reads only the ranges it needs from chunk0.rpkg
// (30 GB) and its patches. Rebuilt when the game files or Peacock's inputs change.
// Loaded after node-modules.js, before chunk0.js. Exposes globalThis.__ps5pkg.ensure().
"use strict";
(function () {
  const fs = require("fs");
  const path = require("path");
  const { createHash } = require("crypto");
  const { crc32 } = require("zlib");

  const TITLES = ["PPSA16387", "PPSA16388", "PPSA02124"];  // HITMAN 3 EU, USA, USA disc
  // Installed games: console storage, then the M.2 SSD expansion slot (/mnt/ext1).
  const APP_ROOTS = ["/user/app", "/mnt/ext1/user/app"];
  const BUILDER_VERSION = 2;
  const XOR_KEY = [0xdc, 0x45, 0xa6, 0x9c, 0xd3, 0x72, 0x4c, 0xab];
  const MASK56 = 0x00ffffffffffffffn;
  const runtimeId = (p) => createHash("md5").update(p.toLowerCase()).digest().readBigUInt64BE(0) & MASK56;
  const hex = (h) => h.toString(16).toUpperCase().padStart(16, "0");
  const BASE_REPO = runtimeId("[assembly:/repository/pro.repo].ps5_repo");
  const DYNAMIC_REPO = runtimeId("[assembly:/repository/pro.repo](fullgame,dynamic).ps5_repo");
  const REKEY_PATHS = [
    "[assembly:/localization/hitman6/conversations/ui/pro/menutext_drp.sweetmenutext].{}_localized-textlist",
    "[assembly:/_pro/online/default/cloudstorage/resources/pages/common/views/debriefing/" +
      "debriefingfailedbuttons.json].{}_json",
  ];
  const REKEY = new Map(REKEY_PATHS.map((p) => [runtimeId(p.replace("{}", "pc")), [runtimeId(p.replace("{}", "ps5")), p.replace("{}", "ps5")]]));

  // A running game's files as it sees them: /mnt/sandbox/<title>_000/app0, or _001 and up when the number before is
  // still taken (a report of 11-16: only _001 was there, and the game counted as not running).
  function sandboxes(title) {
    let names = [];
    try { names = fs.readdirSync("/mnt/sandbox").filter((n) => n.length === title.length + 4 && n.startsWith(`${title}_`) && /_\d{3}$/.test(n)).sort(); } catch (_) {}
    return (names.length ? names : [`${title}_000`]).map((n) => `/mnt/sandbox/${n}/app0`);
  }

  const log = (msg) => { try { __host.print("[ps5pkg] " + msg); } catch (_) {} };
  // What the builder last saw, for the console app's report (/__file?name=ps5/ps5pkg-status.json):
  // the folders it looked in and what each held, the packages it used and the repository's size.
  const STATUS = {};
  function saveStatus(patch) {
    Object.assign(STATUS, patch, { at: new Date().toISOString() });
    try { fs.mkdirSync(path.resolve("ps5"), { recursive: true }); } catch (_) {}
    try { fs.writeFileSync(path.resolve("ps5/ps5pkg-status.json"), JSON.stringify(STATUS, null, 1)); } catch (_) {}
  }

  function readRange(src, start, length) {
    if (!fs.existsSync(src)) {
      const hit = packedFile(src);
      if (hit) return packRead(hit, start, length);
    }
    const fd = fs.openSync(src, "r");
    try {
      const b = Buffer.alloc(length);
      const n = fs.readSync(fd, b, 0, length, start);
      if (n !== length) throw new Error(`${src}: short read at ${start} (${n} of ${length} bytes)`);
      return b;
    } finally { fs.closeSync(fd); }
  }

  const isPatch = (src) => /patch/i.test(src.split("/").pop());

  function parseHeader(head, patch = false) {
    const magic = head.subarray(0, 4).toString("latin1");
    const off = magic === "2KPR" ? 13 : magic === "GKPR" ? 4 : -1;
    if (off < 0) throw new Error("not an RPKG");
    const deletions = patch ? head.readUInt32LE(off + 12) : 0;
    return [off + 12 + (patch ? 4 + 8 * deletions : 0), head.readUInt32LE(off), head.readUInt32LE(off + 4), head.readUInt32LE(off + 8), deletions];
  }

  function parseTableEntry(table, off) {
    const rtype = Buffer.from(table.subarray(off, off + 4)).reverse().toString("latin1");
    const refSize = table.readUInt32LE(off + 4);
    const size = table.readUInt32LE(off + 12);
    const end = off + 24 + refSize;
    const refs = refSize ? table.readUInt32LE(off + 24) & 0x3fffffff : 0;
    return [{ type: rtype, raw: Buffer.from(table.subarray(off, end)), size, refs }, end];
  }

  function lz4Decompress(src, size) {
    if (__host.lz4) {
      const r = __host.lz4(src, size);
      if (!r) throw new Error(`lz4: data does not decode to ${size} bytes`);
      return Buffer.from(r.buffer, r.byteOffset, r.length);
    }
    const out = Buffer.alloc(size);
    let i = 0, o = 0;
    while (i < src.length) {
      const token = src[i++];
      let lit = token >> 4;
      if (lit === 15) for (let b = 255; b === 255;) lit += b = src[i++];
      src.copy(out, o, i, i + lit);
      i += lit; o += lit;
      if (i >= src.length) break;
      const offset = src[i] | (src[i + 1] << 8);
      i += 2;
      let match = (token & 15) + 4;
      if ((token & 15) === 15) for (let b = 255; b === 255;) match += b = src[i++];
      const start = o - offset;
      if (offset === 0 || start < 0) throw new Error("bad lz4 offset");
      for (let k = 0; k < match; k++) out[o++] = out[start + k];
    }
    if (o !== size) throw new Error(`lz4: got ${o} bytes, expected ${size}`);
    return out;
  }

  // ---- games packed by ps5-dump-forge ----------------------------------------------------------
  // ps5-dump-forge packs everything but executables and sce_sys into asset packs that ampr-emu-ng
  // (fakelib/libSceAmpr.sprx) serves to the game: zstd (ampr_zstd.index + ampr_zstd-NNN.pak, its
  // default) or LZ4 (ampr_assets.index + ampr_assets-NNN.pak). runtime/*.rpkg go into the packs too,
  // so they aren't files on disk any more: kyo's 1.038 zstd copy (11-14) was online while ps5pkg
  // never found chunk0.rpkg. They're read from the packs here. zstd layout: ampr-emu-ng
  // docs/zstd-format.md; LZ4 (AMPRPAK4): as our LZ4 engine's ampr_pack.c writes and reads it.
  //
  // kraken-mount and TITAN-CORE run a game straight from its .pkg: the same LZ4 index, but pack 0 is the .pkg itself,
  // named in the game folder's kraken.image, and most chunks are the package's own Kraken blocks (kraken-mount's
  // src/ampr_index.rs). A USA 01.017.000 was one (11-23): its chunks were taken for ones of packs that don't exist.
  const PACK_INDEXES = [["ampr_zstd.index", "zstd"], ["ampr_assets.index", "lz4"]];
  const PACKS = new Map();   // game root -> { key, pack }; key = index name, size and date
  const CHUNKS = new Map();  // decoded chunks, "<root>|<chunk>" -> Buffer, the 16 used last

  const u64 = (b, o) => b.readUInt32LE(o) + b.readUInt32LE(o + 4) * 4294967296;

  function checkCrc(b, name, payloadCrcAt, headerCrcAt, zeroFrom, zeroTo, headerSize) {
    const head = Buffer.from(b.subarray(0, headerSize));
    head.fill(0, zeroFrom, zeroTo);
    if (crc32(head) !== b.readUInt32LE(headerCrcAt)) throw new Error(`${name}: header checksum does not match`);
    if (crc32(b.subarray(headerSize)) !== b.readUInt32LE(payloadCrcAt)) throw new Error(`${name}: checksum does not match`);
  }

  // Paths inside a pack are relative to the game folder ("runtime/chunk0.rpkg"); LZ4 indexes keep
  // the /app0/ form. Looked up without case, like the runtime does.
  const relPath = (p) => p.replace(/^\/app0\//, "").replace(/^\/+/, "");

  function readZstdIndex(root, file) {
    const b = fs.readFileSync(file), name = "ampr_zstd.index";
    if (b.length < 128 || b.toString("latin1", 0, 8) !== "AMPRZPK1" || b.readUInt32LE(8) !== 1 || b.readUInt32LE(12) !== 128)
      throw new Error(`${name}: not a version 1 AMPRZPK1 index`);
    if (b[16] !== 18) throw new Error(`${name}: chunk size 2^${b[16]}, only 256 KiB chunks exist`);
    const volumes = b.readUInt32LE(20), files = u64(b, 40), chunks = u64(b, 48);
    const filesOff = u64(b, 56), chunksOff = u64(b, 64), volsOff = u64(b, 72), strOff = u64(b, 80), strLen = u64(b, 88);
    if (filesOff !== 128 || chunksOff !== filesOff + files * 32 || volsOff !== chunksOff + chunks * 8 ||
        strOff !== volsOff + volumes * 8 || strOff + strLen !== b.length) throw new Error(`${name}: its tables don't line up`);
    checkCrc(b, name, 112, 116, 112, 120, 128);
    const map = new Map();
    for (let i = 0; i < files; i++) {
      const r = filesOff + i * 32, at = strOff + b.readUInt32LE(r + 20);
      const p = b.toString("utf8", at, at + b.readUInt16LE(r + 24));
      if (!map.has(p.toLowerCase())) map.set(p.toLowerCase(), { path: p, size: u64(b, r + 8), first: b.readUInt32LE(r + 16), shift: 18 });
    }
    const vols = [];
    for (let v = 0; v < volumes; v++) vols.push(`${root}/ampr_zstd-${String(v).padStart(3, "0")}.pak`);
    const table = Buffer.from(b.subarray(chunksOff, chunksOff + chunks * 8));
    return {
      root, kind: "zstd", index: name, files: map, chunks,
      chunk(i) {
        const lo = table.readUInt32LE(i * 8), hi = table.readUInt32LE(i * 8 + 4);
        return { file: vols[hi & 0xfff], off: lo, stored: ((hi >>> 12) & 0x3ffff) + 1, codec: hi >>> 30 };
      },
    };
  }

  // The .pkg a game folder runs from: the path in kraken.image, relative to the folder, or null.
  function krakenImage(root) {
    let rel;
    try { rel = fs.readFileSync(`${root}/kraken.image`, "latin1").split(/[\r\n]/)[0]; } catch (_) { return null; }
    rel = Buffer.from(rel, "latin1").toString("utf8");
    return rel && !rel.includes("\\") && rel.split("/").every((x) => x && x !== "." && x !== "..") ? rel : null;
  }

  // Where that .pkg can be read. Its folder is mounted into the game's sandbox while the game runs, and an installed
  // game's .pkg is where the console keeps it; size (rounded up to page) is what the index was made for.
  function pkgFile(root, rel, size, page) {
    const places = [`${root}/${rel}`, ...TITLES.flatMap(sandboxes).map((app0) => `${app0}/${rel}`),
      ...APP_ROOTS.flatMap((r) => TITLES.map((t) => `${r}/${t}/app.pkg`))];
    let other = "";
    for (const p of places) {
      const st = fs.statSync(p, { throwIfNoEntry: false });
      if (!st || !st.isFile()) continue;
      if (Math.ceil(st.size / page) * page === size) return p;
      other = other || `; ${p} is another one (${st.size} bytes, ${size} expected)`;
    }
    throw new Error(`the game's package ${rel} isn't there yet, it is once the game runs${other}`);
  }

  function readLz4Index(root, file) {
    const b = fs.readFileSync(file), name = "ampr_assets.index";
    if (b.length < 128 || b.toString("latin1", 0, 8) !== "AMPRPAK4" || b.readUInt32LE(8) !== 4 || b.readUInt32LE(12) !== 128 ||
        b.readUInt32LE(20) !== 0x01020304) throw new Error(`${name}: not a version 4 AMPRPAK4 index`);
    const files = u64(b, 40), chunks = u64(b, 48), packs = b.readUInt32LE(56);
    const fileRec = b.readUInt32LE(60), chunkRec = b.readUInt32LE(64), packRec = b.readUInt32LE(68);
    const filesOff = u64(b, 72), chunksOff = u64(b, 80), packsOff = u64(b, 88), strOff = u64(b, 96), strLen = u64(b, 104);
    if (fileRec !== 48 || chunkRec !== 12 || packRec !== 32 || filesOff !== 128 || chunksOff !== filesOff + files * 48 ||
        packsOff !== chunksOff + chunks * 12 || strOff !== packsOff + packs * 32 || strOff + strLen !== b.length)
      throw new Error(`${name}: its tables don't line up`);
    checkCrc(b, name, 112, 116, 116, 120, 128);
    const str = (off, len) => b.toString("utf8", strOff + off, strOff + off + len);
    const map = new Map();
    for (let i = 0; i < files; i++) {
      const r = filesOff + i * 48;
      if (!(b.readUInt32LE(r + 40) & 1)) continue;  // loose: the file is on disk
      const p = relPath(str(b.readUInt32LE(r + 32), b.readUInt32LE(r + 36)));
      if (!map.has(p.toLowerCase())) map.set(p.toLowerCase(), { path: p, size: u64(b, r + 8), first: b.readUInt32LE(r + 24), shift: b[r + 44] });
    }
    const vols = [];
    for (let v = 0; v < packs; v++) {
      const r = packsOff + v * 32;
      vols.push(`${root}/${str(b.readUInt32LE(r + 16), b.readUInt32LE(r + 20))}`);
    }
    const table = Buffer.from(b.subarray(chunksOff, chunksOff + chunks * 12));
    const image = krakenImage(root);
    const size0 = packs ? u64(b, packsOff + 8) : 0, page0 = packs ? b.readUInt32LE(packsOff + 28) || 1 : 1;
    let pkg = "";
    const pkgAt = () => (pkg && fs.existsSync(pkg) ? pkg : (pkg = pkgFile(root, image, size0, page0)));
    return {
      root, kind: image ? "Kraken" : "lz4", index: name, files: map, chunks,
      chunk(i) {
        const lo = table.readUInt32LE(i * 12), hi = table.readUInt32LE(i * 12 + 4), desc = table.readUInt32LE(i * 12 + 8);
        const stored = (desc & 0xfffff) + 1, codec = (desc >>> 20) & 3;
        // A block of the .pkg: offset (40 bits), stored bytes of its first half (19), how its halves are coded (5).
        // One that ends a file can be a whole block, cut to the file's end after decoding.
        if (image && codec === 2)
          return { file: pkgAt(), off: lo + (hi & 0xff) * 4294967296, stored, codec, even: (hi >>> 8) & 0x7ffff, mode: hi >>> 27, whole: (desc >>> 26) & 1 };
        const vol = hi >>> 16;
        return { file: image && vol === 0 ? pkgAt() : vols[vol], off: lo + (hi & 0xffff) * 4294967296, stored, codec };
      },
    };
  }

  // The pack index in a game folder, or null. Parsed again only when the index file changes.
  function packAt(root) {
    for (const [name, kind] of PACK_INDEXES) {
      const file = `${root}/${name}`;
      const st = fs.statSync(file, { throwIfNoEntry: false });
      if (!st || !st.isFile()) continue;
      const key = `${name}|${st.size}|${st.mtimeMs}`;
      const hit = PACKS.get(root);
      if (hit && hit.key === key) return hit.pack;
      let pack;
      try { pack = kind === "zstd" ? readZstdIndex(root, file) : readLz4Index(root, file); }
      catch (e) { pack = { root, kind, index: name, files: new Map(), error: e.message }; log(`${root}: ${e.message}`); }
      pack.mtimeMs = st.mtimeMs;
      PACKS.set(root, { key, pack });
      return pack;
    }
    return null;
  }

  // [pack, p relative to its game folder] for the closest folder at or above p with a pack index.
  function packRoot(p) {
    p = p.replace(/\/+$/, "");
    for (let dir = p, i = 0; i < 6 && dir.length > 1; i++, dir = path.dirname(dir)) {
      const pack = packAt(dir);
      if (pack) return [pack, dir === p ? "" : p.slice(dir.length + 1)];
    }
    return [null, ""];
  }

  function packedFile(p) {
    const [pack, rel] = packRoot(p);
    const rec = pack && rel && pack.files.get(rel.toLowerCase());
    return rec ? { pack, rec } : undefined;
  }

  // Names of the packed files and folders right inside dir (dir need not exist on disk).
  function packedNames(dir) {
    const [pack, rel] = packRoot(dir);
    if (!pack) return [];
    const prefix = rel ? rel.toLowerCase() + "/" : "";
    const names = new Set();
    for (const [lower, rec] of pack.files) if (lower.startsWith(prefix)) names.add(rec.path.slice(prefix.length).split("/")[0]);
    return [...names];
  }

  function zstdDecompress(src, size) {
    if (!__host.zstd) throw new Error("this hitman-qjs can't read zstd packs");
    const r = __host.zstd(src, size);
    if (!r) throw new Error(`zstd: chunk does not decode to ${size} bytes`);
    return Buffer.from(r.buffer, r.byteOffset, r.length);
  }

  function packChunk({ pack, rec }, i) {
    const block = 2 ** rec.shift, raw = Math.min(block, rec.size - i * block), n = rec.first + i;
    const key = `${pack.root}|${n}`;
    let data = CHUNKS.get(key);
    if (data) { CHUNKS.delete(key); CHUNKS.set(key, data); return data; }
    if (n >= pack.chunks) throw new Error(`${rec.path}: chunk ${n} is past the end of ${pack.index}`);
    const c = pack.chunk(n);
    if (!c.file) throw new Error(`${rec.path}: chunk ${n} names a pack file the index doesn't list`);
    const stored = readRange(c.file, c.off, c.stored);
    if (c.codec === 0) {
      if (c.stored !== raw) throw new Error(`${rec.path}: raw chunk ${n} holds ${c.stored} bytes, expected ${raw}`);
      data = stored;
    } else if (c.codec === 1) {
      data = pack.kind === "zstd" ? zstdDecompress(stored, raw) : lz4Decompress(stored, raw);
    } else if (c.codec === 2 && pack.kind === "Kraken") {
      if (!__host.kraken) throw new Error("this hitman-qjs can't read a game run from its .pkg");
      const r = __host.kraken(stored, c.whole ? block : raw, c.even, c.mode);
      if (!r) throw new Error(`${rec.path}: Kraken block ${n} does not decode (${c.stored} bytes at ${c.off}, first half ${c.even}, mode ${c.mode})`);
      data = Buffer.from(r.buffer, r.byteOffset, raw);
    } else throw new Error(`${rec.path}: chunk ${n} has unknown codec ${c.codec}`);
    CHUNKS.set(key, data);
    if (CHUNKS.size > 16) CHUNKS.delete(CHUNKS.keys().next().value);
    return data;
  }

  function packRead(hit, start, length) {
    if (hit.pack.error) throw new Error(`${hit.pack.root}/${hit.pack.index}: ${hit.pack.error}`);
    if (start < 0 || start + length > hit.rec.size)
      throw new Error(`${hit.rec.path}: short read at ${start} (file is ${hit.rec.size} bytes, packed)`);
    const out = Buffer.alloc(length), block = 2 ** hit.rec.shift;
    for (let o = 0; o < length;) {
      const pos = start + o, i = Math.floor(pos / block), data = packChunk(hit, i), inChunk = pos - i * block;
      const n = Math.min(length - o, data.length - inChunk);
      data.copy(out, o, inChunk, inChunk + n);
      o += n;
    }
    return out;
  }

  // The fs calls below see packed files and folders as if they were on disk.
  function exists(p) {
    return fs.existsSync(p) || !!packedFile(p) || packedNames(p).length > 0;
  }
  function listDir(dir) {
    let names = [];
    try { names = fs.readdirSync(dir); } catch (_) {}
    const seen = new Set(names.map((n) => n.toLowerCase()));
    for (const n of packedNames(dir)) if (!seen.has(n.toLowerCase())) { names.push(n); seen.add(n.toLowerCase()); }
    return names;
  }
  // [size, mtime ms]; packed files take the pack index's date.
  function sizeOf(p) {
    const st = fs.statSync(p, { throwIfNoEntry: false });
    if (st) return [st.size, st.mtimeMs];
    const hit = packedFile(p);
    if (hit) return [hit.rec.size, hit.pack.mtimeMs];
    throw new Error(`${p}: no such file`);
  }

  let indexCache = new Map();
  function loadIndex(src) {
    if (!indexCache.has(src)) {
      const [indexAt, count, indexSize, tableSize, deletions] = parseHeader(readRange(src, 0, 64), isPatch(src));
      const deleted = new Set();
      if (deletions) {
        const d = readRange(src, indexAt - 8 * deletions, 8 * deletions);
        for (let i = 0; i < deletions; i++) deleted.add(d.readBigUInt64LE(i * 8));
      }
      const index = readRange(src, indexAt, indexSize);
      // 20-byte entries = 5 uint32: id (lo, hi), data offset (lo, hi), size. Scanning the id halves
      // as uint32 is much faster than a BigInt per entry over chunk0's index.
      const words = new Uint32Array(index.buffer.slice(index.byteOffset, index.byteOffset + count * 20));
      indexCache.set(src, { indexAt, count, indexSize, tableSize, deleted, index, words });
    }
    return indexCache.get(src);
  }

  function findEntry(src, wanted) {
    const { count, words } = loadIndex(src);
    const lo = Number(wanted & 0xffffffffn), hi = Number(wanted >> 32n);
    for (let i = 0, w = 0; i < count; i++, w += 5) if (words[w] === lo && words[w + 1] === hi) return i;
    return -1;
  }

  function contains(src, wanted) { return findEntry(src, wanted) >= 0; }

  // Where an updated game can keep its patches other than next to chunk0.rpkg: the union and patch
  // mounts of an installed game, and the folder ShadowMountPlus mounts it from.
  function updateDirs() {
    return TITLES.flatMap((t) => {
      const dirs = [...sandboxes(t), `/mnt/sandbox/pfsmnt/${t}-app0-patch0-union`,
        `/mnt/sandbox/pfsmnt/${t}-patch0`, `/system_ex/app/${t}`];
      for (const root of APP_ROOTS) try { dirs.push(fs.readFileSync(`${root}/${t}/mount.lnk`, "utf8").trim()); } catch (_) {}
      return dirs;
    });
  }

  // chunk0.rpkg and its patches, newest first: a game update replaces resources through the patches,
  // so the newest one holding an id has the current copy. Folders are listed, not probed by name: a
  // probe once missed the patch beside chunk0.rpkg in the game's sandbox, and the items from every
  // update went missing.
  function gameSources(chunk0) {
    const [size] = sizeOf(chunk0);
    const patches = new Map();
    for (const dir of [path.dirname(chunk0), ...updateDirs().map((d) => child(d, "runtime"))]) {
      if (!dir) continue;
      const own = child(dir, "chunk0.rpkg");
      if (own && sizeOf(own)[0] !== size) continue;  // another build of the game
      for (const name of listDir(dir)) {
        const m = /^chunk0patch(\d+)\.rpkg$/i.exec(name);
        if (m && !patches.has(+m[1])) patches.set(+m[1], `${dir}/${name}`);
      }
    }
    return [...patches.keys()].sort((a, b) => b - a).map((n) => patches.get(n)).concat(chunk0);
  }

  function resolve(sources, wanted) {
    for (const src of sources) {
      if (contains(src, wanted)) return src;
      if (loadIndex(src).deleted.has(wanted)) return undefined;
    }
    return undefined;
  }

  function extract(src, wanted) {
    const { indexAt, indexSize, tableSize, index } = loadIndex(src);
    let dataOff = 0, dsize = 0;
    const pos = findEntry(src, wanted);
    if (pos >= 0) { dataOff = Number(index.readBigUInt64LE(pos * 20 + 8)); dsize = index.readUInt32LE(pos * 20 + 16); }
    if (pos < 0) throw new Error(`${hex(wanted)} is not in ${src}`);
    const packed = dsize & 0x3fffffff;
    const xored = (dsize & 0x80000000) !== 0;
    const table = readRange(src, indexAt + indexSize, tableSize);
    let off = 0;
    for (let i = 0; i < pos; i++) off += 24 + table.readUInt32LE(off + 4);  // skip to entry pos
    const [entry] = parseTableEntry(table, off);
    const stored = Buffer.from(readRange(src, dataOff, packed || entry.size));
    if (xored) for (let k = 0; k < stored.length; k++) stored[k] ^= XOR_KEY[k % 8];
    return [entry, packed ? lz4Decompress(stored, entry.size) : stored];
  }

  function readPackage(p) {
    const blob = fs.readFileSync(p);
    const [indexAt, count, indexSize, tableSize] = parseHeader(blob.subarray(0, 64));
    const table = blob.subarray(indexAt + indexSize, indexAt + indexSize + tableSize);
    const out = [];
    let toff = 0;
    for (let i = 0; i < count; i++) {
      const q = indexAt + i * 20;
      const hash = blob.readBigUInt64LE(q);
      const doff = Number(blob.readBigUInt64LE(q + 8));
      const sizeField = blob.readUInt32LE(q + 16);
      let entry;
      [entry, toff] = parseTableEntry(table, toff);
      const n = sizeField & 0x3fffffff;
      out.push({ hash, sizeField, stored: Buffer.from(blob.subarray(doff, doff + (n || entry.size))), raw: entry.raw, type: entry.type });
    }
    return out;
  }

  function writePackage(p, resources) {
    const indexSize = 20 * resources.length;
    const table = Buffer.concat(resources.map((r) => r.raw));
    const dataAt = 25 + indexSize + table.length;
    const index = Buffer.alloc(indexSize);
    let dataLen = 0;
    resources.forEach((r, i) => {
      index.writeBigUInt64LE(r.hash, i * 20);
      index.writeBigUInt64LE(BigInt(dataAt + dataLen), i * 20 + 8);
      index.writeUInt32LE(r.sizeField >>> 0, i * 20 + 16);
      dataLen += r.stored.length;
    });
    const head = Buffer.alloc(25);
    head.write("2KPR", 0, "latin1");
    head.writeUInt32LE(1, 4);
    head.write("xx", 11, "latin1");
    head.writeUInt32LE(resources.length, 13);
    head.writeUInt32LE(indexSize, 17);
    head.writeUInt32LE(table.length, 21);
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p + ".tmp", Buffer.concat([head, index, table, ...resources.map((r) => r.stored)]));
    fs.renameSync(p + ".tmp", p);
  }

  const LOCR_KEY = [0x53527737, 0x7506499e, 0xbd39aee3, 0xa59e7268];
  const LANGS = ["xx", "en", "fr", "it", "de", "es", "ru", "cn", "tc", "jp"];
  const LANG_NAMES = { en: "english", fr: "french", it: "italian", de: "german", es: "spanish", ru: "russian", cn: "chineseSimplified", tc: "chineseTraditional", jp: "japanese" };

  function xteaEncrypt(bytes) {
    const b = Buffer.alloc(Math.ceil(bytes.length / 8) * 8);
    bytes.copy(b);
    for (let i = 0; i < b.length; i += 8) {
      let v0 = b.readUInt32LE(i), v1 = b.readUInt32LE(i + 4), s = 0;
      for (let r = 0; r < 32; r++) {
        v0 = (v0 + ((((v1 << 4) ^ (v1 >>> 5)) + v1) ^ (s + LOCR_KEY[s & 3]))) >>> 0;
        s = (s + 0x9e3779b9) >>> 0;
        v1 = (v1 + ((((v0 << 4) ^ (v0 >>> 5)) + v0) ^ (s + LOCR_KEY[(s >>> 11) & 3]))) >>> 0;
      }
      b.writeUInt32LE(v0, i); b.writeUInt32LE(v1, i + 4);
    }
    return b;
  }

  const keyHash = (k) => crc32(Buffer.from(k.toUpperCase()));

  function encodeLocr(langs) {
    const sections = langs.map(([, items]) => {
      const parts = [Buffer.alloc(4)];
      parts[0].writeUInt32LE(items.length);
      for (const [h, text] of items) {
        const enc = xteaEncrypt(Buffer.from(text, "utf8"));
        const hd = Buffer.alloc(8);
        hd.writeUInt32LE(h, 0); hd.writeUInt32LE(enc.length, 4);
        parts.push(hd, enc, Buffer.alloc(1));
      }
      return Buffer.concat(parts);
    });
    const head = Buffer.alloc(1 + 4 * sections.length);
    let offset = head.length;
    sections.forEach((sct, i) => { head.writeUInt32LE(offset, 1 + 4 * i); offset += sct.length; });
    return Buffer.concat([head, ...sections]);
  }

  function buildLocr(locale, extraStrings) {
    const langs = [["xx", [[keyHash("UI_DRP_001"), "UI_DRP_001"]]]];
    for (const lang of LANGS.slice(1)) {
      const items = Object.entries(locale[LANG_NAMES[lang]]).map(([k, v]) => [keyHash(k), v]);
      const seen = new Set(items.map(([h]) => h));
      for (const [k, v] of Object.entries(extraStrings)) {
        const h = keyHash(k);
        if (!seen.has(h)) { items.push([h, v]); seen.add(h); }
      }
      langs.push([lang, items]);
    }
    return encodeLocr(langs);
  }

  function buildPs5Package({ chunk0, out, resources }) {
    indexCache = new Map();
    const sources = gameSources(chunk0);
    log(`game packages: ${sources.join(", ")}`);
    const hit = fs.existsSync(chunk0) ? undefined : packedFile(chunk0);
    if (hit) log(`the game's files are in ${hit.pack.kind} packs, read through ${hit.pack.root}/${hit.pack.index}`);
    if (sources.length === 1) log("no chunk0patchN.rpkg found: on an updated game the items from its updates will be missing");
    const repoSrc = resolve(sources, BASE_REPO);
    if (!repoSrc) throw new Error(`${hex(BASE_REPO)} is not in the game's packages`);
    const [entry, repo] = extract(repoSrc, BASE_REPO);
    if (entry.type !== "REPO") throw new Error(`${hex(BASE_REPO)} is a ${entry.type}, not a REPO`);
    const items = JSON.parse(repo.toString("utf8"));
    log(`base repository: ${repo.length} bytes, ${entry.refs} references, ${items.length} entries`);
    saveStatus({ builder: BUILDER_VERSION, repoEntries: items.length, repoBytes: repo.length, ...packagesUsed(sources) });
    const dyn = { hash: DYNAMIC_REPO, sizeField: 0, stored: repo, raw: entry.raw, type: "REPO" };
    const pkg = readPackage(path.join(resources, "dynamic_resources_h3.rpkg"));
    const locale = JSON.parse(fs.readFileSync(path.join(resources, "locale.json"), "utf8"));
    const storePath = path.join(resources, "ps5_store_strings.json");
    const extra = fs.existsSync(storePath)
      ? Object.fromEntries(Object.entries(JSON.parse(fs.readFileSync(storePath, "utf8"))).filter(([k]) => !k.startsWith("_")))
      : {};
    const built = buildLocr(locale, extra);
    for (const r of pkg) {
      if (r.type !== "LOCR") continue;
      r.stored = built; r.sizeField = 0; r.raw = Buffer.from(r.raw); r.raw.writeUInt32LE(built.length, 12);
    }
    for (const r of pkg) {
      const target = REKEY.get(r.hash);
      if (!target) continue;
      const [ps5Id, ps5Path] = target;
      const src = resolve(sources, ps5Id);
      if (!src) throw new Error(`${ps5Path} is not in the game's packages: wrong game version?`);
      const [ps5Entry] = extract(src, ps5Id);
      if (ps5Entry.type !== r.type) throw new Error(`${hex(ps5Id)} is a ${ps5Entry.type} on the console, expected ${r.type}`);
      r.hash = ps5Id;
    }
    writePackage(out, [dyn, ...pkg]);
    // Peacock's list is the PC one, so the server hides what this game's repository doesn't have.
    fs.writeFileSync(out.replace(/\.rpkg$/, ".ids.json"), JSON.stringify(items.map((x) => String(x.ID_).toLowerCase())));
    const check = readPackage(out);
    const want = [dyn, ...pkg];
    if (check.length !== want.length || check.some((c, i) => c.hash !== want[i].hash || !c.stored.equals(want[i].stored))) {
      throw new Error(`readback of ${out} does not match`);
    }
    indexCache = new Map();
    log(`wrote ${out} (${check.length} resources)`);
  }

  // ---- where the game's files are on this console --------------------------------------------
  // ShadowMountPlus mounts images under /mnt/shadowmnt (LZ4 .ffpfsc under pfsc/), named after the
  // file rather than the title, so folders there and in the dump roots are also recognised by their
  // param.json.
  const DUMP_ROOTS = ["/data/homebrew", "/data/etaHEN/games", "/data/games", "/mnt/shadowmnt", "/mnt/shadowmnt/pfsc",
    ...["ext0", "ext1", "usb0", "usb1", "usb2", "usb3"].flatMap((d) => [`/mnt/${d}/homebrew`, `/mnt/${d}/etaHEN/games`, `/mnt/${d}`])];

  function isRpkg(p) {
    try { const m = readRange(p, 0, 4).toString("latin1"); return m === "GKPR" || m === "2KPR"; } catch (_) { return false; }
  }

  // dir/name, matched without case when that exact name isn't there (some dumps have Runtime/)
  function child(dir, name) {
    if (exists(`${dir}/${name}`)) return `${dir}/${name}`;
    const n = listDir(dir).find((x) => x.toLowerCase() === name);
    return n && `${dir}/${n}`;
  }

  function chunk0In(app) {
    const rt = child(app, "runtime");
    return rt && child(rt, "chunk0.rpkg");
  }

  function isGameDir(dir) {
    for (const j of [`${dir}/sce_sys/param.json`, `${dir}/app0/sce_sys/param.json`])
      try { const t = fs.readFileSync(j, "latin1"); if (TITLES.some((id) => t.includes(id))) return true; } catch (_) {}
    return false;
  }

  // What a folder holds, in a few words for the report.
  function whatIn(app) {
    let names;
    try { names = fs.readdirSync(app); } catch (e) { return `not readable (${e.code || e.message})`; }
    const pack = packAt(app);
    const packs = pack ? `, ${pack.kind === "Kraken" ? "run from its .pkg" : `${pack.kind} packs`} (${pack.index}${pack.error ? `: ${pack.error}` : `, ${pack.files.size} packed files`})` : "";
    const rt = child(app, "runtime");
    if (!rt) return `no runtime/ (${names.slice(0, 10).join(" ") || "empty"})${packs}`;
    const p = child(rt, "chunk0.rpkg");
    if (!p) return `runtime/ has no chunk0.rpkg (${listDir(rt).slice(0, 8).join(" ")})${packs}`;
    if (!isRpkg(p)) {
      try { return `chunk0.rpkg is not an rpkg (first bytes ${readRange(p, 0, 8).toString("hex")})${packs}`; }
      catch (e) { return `chunk0.rpkg can't be read: ${e.code || e.message}${packs}`; }
    }
    return `chunk0.rpkg found${fs.existsSync(p) ? "" : pack && pack.kind === "Kraken" ? " in the game's .pkg" : ` in the ${pack ? pack.kind : ""} packs`}`;
  }

  // report (optional): gets [folder, what it holds] for every candidate that exists.
  function findChunk0(report) {
    const apps = TITLES.flatMap((t) => [...sandboxes(t), `/system_ex/app/${t}`, `/mnt/sandbox/pfsmnt/${t}-app0`,
      `/mnt/sandbox/pfsmnt/${t}-app0-patch0-union`]);
    for (const t of TITLES) for (const root of APP_ROOTS) try { apps.push(fs.readFileSync(`${root}/${t}/mount.lnk`, "utf8").trim()); } catch (_) {}
    for (const root of DUMP_ROOTS) {
      let names = [];
      try { names = fs.readdirSync(root); } catch (_) {}
      for (const name of names) {
        const dir = `${root}/${name}`;
        if (TITLES.some((t) => name.toUpperCase().includes(t)) || isGameDir(dir)) {
          apps.push(dir, `${dir}/app0`);
        } else if (root.startsWith("/mnt/shadowmnt")) {
          // ShadowMountPlus keeps some image kinds one folder deeper.
          let inner = [];
          try { inner = fs.statSync(dir).isDirectory() ? fs.readdirSync(dir) : []; } catch (_) {}
          for (const n of inner) {
            if (TITLES.some((t) => n.toUpperCase().includes(t)) || isGameDir(`${dir}/${n}`)) apps.push(`${dir}/${n}`, `${dir}/${n}/app0`);
          }
        }
      }
    }
    for (const app of [...new Set(apps)]) {
      const p = chunk0In(app);
      if (p && isRpkg(p)) {
        if (report) report.push([app, "chunk0.rpkg found"]);
        return p;
      }
      if (report && fs.existsSync(app)) report.push([app, whatIn(app)]);
    }
    return undefined;
  }

  const stamp = (p) => { try { const [size, mtime] = sizeOf(p); return [p.split("/").pop(), size, Math.floor(mtime / 1000)]; } catch (_) { return [p.split("/").pop(), -1, 0]; } };

  function signature(chunk0, resources) {
    // The game's packages by name/size/date (not path: the same files show under several mounts),
    // and Peacock's inputs, so a game update or a Peacock update rebuilds the package.
    return JSON.stringify({ builder: BUILDER_VERSION, game: gameSources(chunk0).map(stamp),
      peacock: ["dynamic_resources_h3.rpkg", "locale.json", "ps5_store_strings.json"].map((n) => stamp(path.join(resources, n))) });
  }

  const runningGames = () => TITLES.filter((t) => sandboxes(t).some((app0) => fs.existsSync(app0)));
  const packagesUsed = (sources) => ({ patches: sources.length - 1,
    sources: sources.map((p) => { try { return [p, sizeOf(p)[0]]; } catch (_) { return [p, -1]; } }) });

  // The package made earlier: when, its size and how many items its repository has. null when there is none.
  function packageThere(out) {
    try {
      const { size, mtimeMs } = fs.statSync(out);
      return { builtAt: new Date(mtimeMs).toISOString(), bytes: size, entries: JSON.parse(fs.readFileSync(out.replace(/\.rpkg$/, ".ids.json"), "utf8")).length };
    } catch (_) { return null; }
  }

  let lastCheck = 0, lastError = "";
  globalThis.__ps5pkg = {
    // Makes sure ps5/dynamic_resources_ps5.rpkg (relative to the data directory) matches the
    // installed game. Cheap when it does (a few stat calls); at most one check per 10 s.
    ensure(force) {
      const now = Date.now();
      if (!force && now - lastCheck < 10000) return;
      lastCheck = now;
      const resources = path.join(__dirname, "resources");
      const out = path.resolve("ps5/dynamic_resources_ps5.rpkg");
      const sigPath = out.replace(/\.rpkg$/, ".sig.json");
      const tried = [];
      const chunk0 = findChunk0(tried);
      if (!chunk0) {
        // Said again whenever a game starts or stops: kyo's 1.038 ZSTD image (11-14) only got "not
        // found yet" from before the game ran, never what its folders held once it did.
        const running = runningGames();
        const key = `nogame:${running.join(",")}`;
        if (lastError !== key) {
          log(`HITMAN 3 (${TITLES.join(" or ")}) game files not found yet; the package is built once they are (start the game)` +
            (running.length ? `. ${running.join(", ")} is running but no runtime/chunk0.rpkg was found` : ""));
          for (const [dir, what] of tried) log(`  ${dir}: ${what}`);
          if (!tried.length) log("  none of the game's folders exist on this console");
        }
        lastError = key;
        saveStatus({ state: running.length ? "game running, chunk0.rpkg not found" : "waiting for the game", running, tried, chunk0: null, package: packageThere(out) });
        return;
      }
      let sig;
      try { sig = signature(chunk0, resources); } catch (e) { log(`cannot read the game files: ${e.message}`); return; }
      let old = "";
      try { old = fs.readFileSync(sigPath, "utf8"); } catch (_) {}
      const fits = old === sig && fs.existsSync(out);
      if (fits && STATUS.state === "built" && STATUS.chunk0 === chunk0) return;
      const there = fits ? packageThere(out) : null;
      if (there) {
        // The package is from an earlier run. Unsaid, the status stayed at "waiting for the game" while the game used it
        // (a report of 12-02), or there was none (11-16).
        saveStatus({ state: "built", builder: BUILDER_VERSION, repoEntries: there.entries, ...packagesUsed(gameSources(chunk0)),
          package: there, running: runningGames(), chunk0, tried, error: null });
        lastError = "";
        log(`the PS5 resource package from ${there.builtAt} fits ${chunk0} (${there.entries} entries)`);
        return;
      }
      const t0 = Date.now();
      try {
        log(`building the PS5 resource package from ${chunk0.replace(/\/runtime\/chunk0\.rpkg$/, "")}`);
        buildPs5Package({ chunk0, out, resources });
        fs.writeFileSync(sigPath, sig);
        saveStatus({ state: "built", package: packageThere(out), running: runningGames(), chunk0, tried, error: null });
        lastError = "";
        log(`done in ${Date.now() - t0} ms`);
      } catch (e) {
        lastError = String(e && e.message);
        log(`could not build the PS5 resource package: ${e && e.stack ? e.stack : e}`);
        saveStatus({ state: "build failed", error: lastError, chunk0, tried });
      }
    },
    build: buildPs5Package,
    findChunk0,
    // for tests/ps5pkg_packs.py
    whatIn, readRange, listDir, chunk0In, sizeOf,
  };
})();
