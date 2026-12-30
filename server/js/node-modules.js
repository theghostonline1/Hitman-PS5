// Node builtin modules implemented over the C host, plus require(). Loaded after node-shim.js and
// before chunk0.js. Keep this tracking the Peacock boot surface:
//   assert async_hooks buffer child_process crypto events fs http http2 https module net os path
//   process querystring readline stream timers tls tty url util vm zlib
"use strict";
(function () {
  const H = globalThis.__host;
  const mods = Object.create(null);
  const def = (name, obj) => { mods[name] = obj; };

  // ======================================================= Buffer ===============================
  // Buffer as a Uint8Array subclass with the methods Peacock + its deps use.
  let Buffer = class Buffer extends Uint8Array {
    static from(a, enc) {
      if (typeof a === "string") {
        if (enc === "base64" || enc === "base64url") return Buffer._fromB64(a, enc === "base64url");
        if (enc === "hex") {
          const out = new Buffer(a.length >> 1);
          for (let i = 0; i < out.length; i++) out[i] = parseInt(a.substr(i * 2, 2), 16);
          return out;
        }
        const e = new TextEncoder().encode(a);
        const b = new Buffer(e.length); b.set(e); return b;
      }
      if (a instanceof ArrayBuffer) return new Buffer(a);
      if (ArrayBuffer.isView(a)) { const b = new Buffer(a.byteLength); b.set(new Uint8Array(a.buffer, a.byteOffset, a.byteLength)); return b; }
      if (Array.isArray(a) || typeof a === "object") { const b = new Buffer(a.length || 0); b.set(a); return b; }
      return new Buffer(0);
    }
    static alloc(n, fill) { const b = new Buffer(n); if (fill !== undefined) b.fill(typeof fill === "string" ? fill.charCodeAt(0) : fill); return b; }
    static allocUnsafe(n) { return new Buffer(n); }
    static concat(list, total) {
      if (total == null) { total = 0; for (const x of list) total += x.length; }
      const out = new Buffer(total); let o = 0;
      for (const x of list) { if (o >= total) break; const take = Math.min(x.length, total - o); out.set(x.subarray(0, take), o); o += take; }
      return out;
    }
    static isBuffer(x) { return x instanceof Buffer; }
    static byteLength(s, enc) { return Buffer.from(String(s), enc).length; }
    static _fromB64(s, url) {
      s = s.replace(/-/g, "+").replace(/_/g, "/").replace(/[^A-Za-z0-9+/=]/g, "");
      const bin = (globalThis.atob ? globalThis.atob(s.replace(/=+$/, "")) : _atob(s));
      const b = new Buffer(bin.length);
      for (let i = 0; i < bin.length; i++) b[i] = bin.charCodeAt(i);
      return b;
    }
    toString(enc, start, end) {
      const sub = this.subarray(start || 0, end === undefined ? this.length : end);
      if (!enc || enc === "utf8" || enc === "utf-8") return new TextDecoder().decode(sub);
      if (enc === "hex") { let s = ""; for (const x of sub) s += x.toString(16).padStart(2, "0"); return s; }
      if (enc === "base64" || enc === "base64url") {
        let bin = ""; for (const x of sub) bin += String.fromCharCode(x);
        let out = globalThis.btoa ? globalThis.btoa(bin) : _btoa(bin);
        if (enc === "base64url") out = out.replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
        return out;
      }
      if (enc === "latin1" || enc === "binary" || enc === "ascii") { let s = ""; for (const x of sub) s += String.fromCharCode(x); return s; }
      return new TextDecoder().decode(sub);
    }
    toJSON() { return { type: "Buffer", data: Array.from(this) }; }
    equals(o) { if (o.length !== this.length) return false; for (let i = 0; i < this.length; i++) if (this[i] !== o[i]) return false; return true; }
    write(str, offset, length, enc) { const src = Buffer.from(str, typeof offset === "string" ? offset : enc); const o = typeof offset === "number" ? offset : 0; const n = Math.min(src.length, this.length - o); this.set(src.subarray(0, n), o); return n; }
    slice(a, b) { return this.subarray(a, b); }
    readUInt32BE(o) { return (this[o] * 0x1000000) + (this[o + 1] << 16) + (this[o + 2] << 8) + this[o + 3]; }
    readUInt32LE(o) { return this[o] + (this[o + 1] << 8) + (this[o + 2] << 16) + (this[o + 3] * 0x1000000); }
    writeUInt32BE(v, o) { this[o] = v >>> 24; this[o + 1] = v >> 16; this[o + 2] = v >> 8; this[o + 3] = v; return o + 4; }
  }
  function _atob(s) { const t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; let out = ""; s = s.replace(/=+$/, ""); let bits = 0, val = 0; for (const ch of s) { const i = t.indexOf(ch); if (i < 0) continue; val = (val << 6) | i; bits += 6; if (bits >= 8) { bits -= 8; out += String.fromCharCode((val >> bits) & 0xff); } } return out; }
  function _btoa(bin) { const t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; let out = ""; for (let i = 0; i < bin.length; i += 3) { const a = bin.charCodeAt(i), b = bin.charCodeAt(i + 1), c = bin.charCodeAt(i + 2); out += t[a >> 2] + t[((a & 3) << 4) | (b >> 4)] + (i + 1 < bin.length ? t[((b & 15) << 2) | (c >> 6)] : "=") + (i + 2 < bin.length ? t[c & 63] : "="); } return out; }
  // Prefer the complete Buffer (vendor/buffer.js); the small class above is only a fallback.
  if (globalThis.__FerossBuffer) Buffer = globalThis.__FerossBuffer;
  globalThis.Buffer = Buffer;
  // Native UTF-8 for the common cases (whole-buffer toString, Buffer.from(string)); big JSON files
  // were spending seconds in the JS codec. Lone surrogates keep the JS path (Node writes U+FFFD).
  if (H.utf8Decode) {
    const isUtf8 = (e) => e === undefined || e === null || e === "utf8" || e === "utf-8" || e === "UTF-8" || e === "UTF8";
    const wellFormed = (str) => typeof str.isWellFormed !== "function" || str.isWellFormed();
    const origToString = Buffer.prototype.toString;
    Buffer.prototype.toString = function (enc, start, end) {
      if (isUtf8(enc)) {
        // same clamping as Buffer#toString: start/end coerced, clamped to [0, length]
        let a = start === undefined ? 0 : Math.max(0, Math.trunc(+start) || 0);
        let b = end === undefined ? this.length : Math.min(this.length, Math.trunc(+end) || 0);
        if (a >= b) return "";
        return H.utf8Decode(a === 0 && b === this.length ? this : this.subarray(a, b));
      }
      return origToString.call(this, enc, start, end);
    };
    const origFrom = Buffer.from;
    Buffer.from = function (value, enc, len) {
      if (typeof value === "string" && isUtf8(enc) && value.length > 32 && wellFormed(value)) {
        const u = H.utf8Encode(value);
        return origFrom.call(Buffer, u.buffer, u.byteOffset, u.length);
      }
      return origFrom.call(Buffer, value, enc, len);
    };
  }
  if (!globalThis.atob) globalThis.atob = _atob;
  if (!globalThis.btoa) globalThis.btoa = _btoa;
  def("buffer", { Buffer, INSPECT_MAX_BYTES: 50, constants: { MAX_LENGTH: 0x7fffffff } });

  // ======================================================= events ===============================
  // Function-style so subclasses/deps can call EventEmitter.call(this) without `new` (Node idiom).
  function EventEmitter() { if (!this._ev) this._ev = Object.create(null); this._max = 10; }
  const EP = EventEmitter.prototype;
  EP.on = function (e, f) { (this._ev || (this._ev = Object.create(null)))[e] || (this._ev[e] = []); this._ev[e].push(f); return this; };
  EP.addListener = function (e, f) { return this.on(e, f); };
  EP.once = function (e, f) { const self = this; function g(...a) { self.off(e, g); return f.apply(this, a); } g.listener = f; return this.on(e, g); };
  EP.prependListener = function (e, f) { (this._ev || (this._ev = Object.create(null)))[e] || (this._ev[e] = []); this._ev[e].unshift(f); return this; };
  EP.off = function (e, f) { const l = this._ev && this._ev[e]; if (l) { const i = l.findIndex((x) => x === f || x.listener === f); if (i >= 0) l.splice(i, 1); } return this; };
  EP.removeListener = function (e, f) { return this.off(e, f); };
  EP.removeAllListeners = function (e) { if (!this._ev) return this; if (e) delete this._ev[e]; else this._ev = Object.create(null); return this; };
  EP.emit = function (e, ...a) { const l = this._ev && this._ev[e]; if (!l || !l.length) { if (e === "error") throw a[0] instanceof Error ? a[0] : new Error(String(a[0])); return false; } for (const f of l.slice()) f.apply(this, a); return true; };
  EP.listeners = function (e) { return (this._ev && this._ev[e] || []).slice(); };
  EP.rawListeners = EP.listeners;
  EP.listenerCount = function (e) { return (this._ev && this._ev[e] || []).length; };
  EP.eventNames = function () { return this._ev ? Object.keys(this._ev) : []; };
  EP.setMaxListeners = function (n) { this._max = n; return this; };
  EP.getMaxListeners = function () { return this._max || 10; };
  EventEmitter.EventEmitter = EventEmitter;
  EventEmitter.once = (ee, name) => new Promise((res, rej) => { ee.once(name, (...a) => res(a)); ee.once("error", rej); });
  EventEmitter.defaultMaxListeners = 10;
  def("events", EventEmitter);

  // ======================================================= path =================================
  const path = {
    sep: "/", delimiter: ":",
    normalize(p) {
      const abs = p.startsWith("/"); const parts = p.split("/").filter(Boolean); const out = [];
      for (const s of parts) { if (s === ".") continue; if (s === "..") { if (out.length && out[out.length - 1] !== "..") out.pop(); else if (!abs) out.push(".."); } else out.push(s); }
      let r = (abs ? "/" : "") + out.join("/"); if (!r) r = abs ? "/" : "."; if (p.endsWith("/") && !r.endsWith("/")) r += "/"; return r;
    },
    join(...a) { const j = a.filter((x) => x != null && x !== "").join("/"); return path.normalize(j || "."); },
    resolve(...a) { let r = ""; for (let i = a.length - 1; i >= 0 && !r.startsWith("/"); i--) { if (a[i]) r = a[i] + "/" + r; } if (!r.startsWith("/")) r = H.cwd() + "/" + r; return path.normalize(r).replace(/\/$/, "") || "/"; },
    basename(p, ext) { let b = p.replace(/\/+$/, "").split("/").pop() || ""; if (ext && b.endsWith(ext)) b = b.slice(0, -ext.length); return b; },
    dirname(p) { const q = p.replace(/\/+$/, ""); const i = q.lastIndexOf("/"); return i < 0 ? "." : i === 0 ? "/" : q.slice(0, i); },
    extname(p) { const b = path.basename(p); const i = b.lastIndexOf("."); return i > 0 ? b.slice(i) : ""; },
    parse(p) { const dir = path.dirname(p), base = path.basename(p), ext = path.extname(base); return { root: p.startsWith("/") ? "/" : "", dir, base, ext, name: ext ? base.slice(0, -ext.length) : base }; },
    isAbsolute(p) { return p.startsWith("/"); },
    relative(from, to) { const f = path.resolve(from).split("/").filter(Boolean), t = path.resolve(to).split("/").filter(Boolean); let i = 0; while (i < f.length && i < t.length && f[i] === t[i]) i++; return [...f.slice(i).map(() => ".."), ...t.slice(i)].join("/") || "."; },
  };
  path.posix = path; path.win32 = path;
  def("path", path);

  // ======================================================= fs ====================================
  function statObj(st) {
    return {
      isFile: () => st.type === 1, isDirectory: () => st.type === 2, isSymbolicLink: () => false,
      isBlockDevice: () => false, isCharacterDevice: () => false, isFIFO: () => false, isSocket: () => false,
      size: st.size, mtimeMs: st.mtime || 0, ctimeMs: st.mtime || 0, atimeMs: st.mtime || 0,
      mtime: new Date(st.mtime || 0), ctime: new Date(st.mtime || 0), birthtime: new Date(st.mtime || 0),
      mode: st.type === 2 ? 0o040755 : 0o100644, uid: 0, gid: 0, dev: 0, ino: 0, nlink: 1,
    };
  }
  const ENOENT = (p) => { const e = new Error("ENOENT: no such file or directory, '" + p + "'"); e.code = "ENOENT"; e.errno = -2; e.path = p; return e; };
  const fs = {
    readFileSync(p, opt) {
      const buf = H.readFile(String(p)); if (buf === null) throw ENOENT(p);
      const b = Buffer.from(buf); const enc = typeof opt === "string" ? opt : opt && opt.encoding;
      return enc ? b.toString(enc) : b;
    },
    writeFileSync(p, data, opt) {
      const enc = typeof opt === "string" ? opt : opt && opt.encoding;
      const bytes = typeof data === "string" ? Buffer.from(data, enc || "utf8") : Buffer.from(data);
      if (!H.writeFile(String(p), bytes)) throw new Error("EIO: write failed, '" + p + "'");
    },
    existsSync(p) { return H.exists(String(p)); },
    statSync(p, opt) { const st = H.stat(String(p)); if (!st) { if (opt && opt.throwIfNoEntry === false) return undefined; throw ENOENT(p); } return statObj(st); },
    lstatSync(p, opt) { return fs.statSync(p, opt); },
    readdirSync(p, opt) {
      const list = H.readdir(String(p)); if (list === null) throw ENOENT(p);
      if (opt && opt.withFileTypes) return list.map((name) => { const st = H.stat(String(p) + "/" + name) || { type: 1 }; return { name, isFile: () => st.type === 1, isDirectory: () => st.type === 2, isSymbolicLink: () => false }; });
      return list;
    },
    mkdirSync(p, opt) { H.mkdir(String(p), !!(opt && opt.recursive)); return opt && opt.recursive ? String(p) : undefined; },
    rmSync(p, opt) { H.rmrf(String(p), !!(opt && (opt.recursive || opt.force))); },
    rmdirSync(p) { H.rmrf(String(p), true); },
    unlinkSync(p) { if (!H.unlink(String(p))) throw ENOENT(p); },
    renameSync(a, b) { if (!H.rename(String(a), String(b))) { if (!H.exists(String(a))) throw ENOENT(a); throw new Error("EIO: rename failed, '" + a + "' -> '" + b + "'"); } },
    copyFileSync(a, b) { const data = H.readFile(String(a)); if (data === null) throw ENOENT(a); H.writeFile(String(b), data); },
    realpathSync(p) { const r = path.resolve(String(p)); if (!H.exists(r)) throw ENOENT(p); return r; },
    readlinkSync(p) { throw Object.assign(ENOENT(p), { code: "EINVAL" }); },
    chmodSync() {}, chownSync() {}, lchownSync() {}, utimesSync() {}, symlinkSync() {},
    accessSync(p) { if (!H.exists(String(p))) throw ENOENT(p); },
    linkSync(a, b) { fs.copyFileSync(a, b); },
    truncateSync(p, len) { const d = H.readFile(String(p)) || new Uint8Array(0); H.writeFile(String(p), d.subarray(0, len || 0)); },
    watch() { return { close() {}, on() { return this; }, unref() { return this; }, ref() { return this; } }; },
    watchFile() {}, unwatchFile() {},
  };
  fs.realpathSync.native = fs.realpathSync;
  // ---- file descriptors: buffered in memory, flushed to disk on close (writes go through H.writeFile,
  // which is itself tmp+rename atomic). Enough for 'atomically' (open/write/fsync/close/rename).
  const fds = new Map(); let nextFd = 100;
  const flagMode = (fl) => { if (typeof fl === "number") { const acc = fl & 3; return { write: acc !== 0, append: !!(fl & 1024), trunc: !!(fl & 512), create: !!(fl & 64) }; } fl = fl || "r"; return { write: /[wa+]/.test(fl), append: fl.includes("a"), trunc: fl.includes("w"), create: /[wa]/.test(fl) }; };
  fs.openSync = function (p, flags) {
    p = String(p); const m = flagMode(flags);
    if (!m.write) {  // read-only: a real descriptor with positioned reads (files may be many GB)
      const hfd = H.openRead(p);
      if (hfd < 0) throw ENOENT(p);
      const fd = nextFd++; fds.set(fd, { path: p, host: hfd, pos: 0, write: false });
      return fd;
    }
    let data = H.readFile(p);
    if (data === null) { if (!m.create) throw ENOENT(p); data = new Uint8Array(0); }
    if (m.trunc) data = new Uint8Array(0);
    const fd = nextFd++; fds.set(fd, { path: p, data: Buffer.from(data), pos: m.append ? data.length : 0, write: m.write, dirty: m.trunc || (m.create && H.readFile(p) === null) });
    return fd;
  };
  const getFd = (fd) => { const f = fds.get(fd); if (!f) throw Object.assign(new Error("EBADF: bad file descriptor"), { code: "EBADF" }); return f; };
  fs.writeSync = function (fd, buf, a, b, c) {
    const f = getFd(fd); let bytes, position;
    if (typeof buf === "string") { bytes = Buffer.from(buf, typeof b === "string" ? b : "utf8"); position = typeof a === "number" ? a : null; }
    else { const off = a || 0; const len = b === undefined ? buf.length - off : b; bytes = Buffer.from(buf).subarray(off, off + len); position = typeof c === "number" ? c : null; }
    const at = position == null ? f.pos : position; const need = at + bytes.length;
    if (need > f.data.length) { const nd = Buffer.alloc(need); nd.set(f.data); f.data = nd; }
    f.data.set(bytes, at); if (position == null) f.pos = need; f.dirty = true; return bytes.length;
  };
  fs.readSync = function (fd, buf, off, len, position) {
    const f = getFd(fd); if (typeof off === "object" && off) { const o = off; off = o.offset || 0; len = o.length; position = o.position; }
    off = off || 0; len = len === undefined ? buf.length - off : len; const at = position == null || position < 0 ? f.pos : Number(position);
    if (f.host !== undefined) {
      const got = H.pread(f.host, len, at); buf.set(got, off);
      if (position == null || position < 0) f.pos = at + got.length;
      return got.length;
    }
    const n = Math.max(0, Math.min(len, f.data.length - at)); buf.set(f.data.subarray(at, at + n), off); if (position == null) f.pos = at + n; return n;
  };
  fs.fsyncSync = fs.fdatasyncSync = function (fd) { const f = getFd(fd); if (f.write && f.dirty) { if (!H.writeFile(f.path, f.data)) throw new Error("EIO: write failed, '" + f.path + "'"); f.dirty = false; } };
  fs.closeSync = function (fd) { const f = fds.get(fd); if (!f) return; if (f.host !== undefined) H.closeFd(f.host); else if (f.write && f.dirty) H.writeFile(f.path, f.data); fds.delete(fd); };
  fs.fstatSync = function (fd) { const f = getFd(fd); if (f.host !== undefined) { const st = H.fstat(f.host); if (!st) throw ENOENT(f.path); return statObj(st); } return statObj({ type: 1, size: f.data.length, mtime: H.now_ms() }); };
  fs.ftruncateSync = function (fd, len) { const f = getFd(fd); f.data = f.data.subarray(0, len || 0); f.dirty = true; };
  fs.fchmodSync = fs.fchownSync = function () {};
  fs.constants = { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_EXCL: 128, O_TRUNC: 512, O_APPEND: 1024, S_IFMT: 0o170000, S_IFREG: 0o100000, S_IFDIR: 0o040000, COPYFILE_EXCL: 1 };
  fs.F_OK = 0; fs.R_OK = 4; fs.W_OK = 2; fs.X_OK = 1;
  fs.createReadStream = function (p, opt) {
    const R = mods.stream.Readable; const r = new R(); const self = r;
    queueMicrotask(() => { try { let d = fs.readFileSync(p); if (opt && (opt.start != null || opt.end != null)) d = d.subarray(opt.start || 0, opt.end != null ? opt.end + 1 : undefined); self.emit("open"); self.emit("ready"); if (d.length) self.emit("data", opt && opt.encoding ? d.toString(opt.encoding) : d); self.emit("end"); self.emit("close"); } catch (e) { self.emit("error", e); } });
    r.close = () => {}; return r;
  };
  fs.createWriteStream = function (p, opt) {
    const W = mods.stream.Writable; const chunks = [];
    const w = new W({ write(c, e, cb) { chunks.push(Buffer.from(c)); cb(); }, final(cb) { try { const flags = opt && opt.flags; const prev = flags && flags.includes("a") ? (H.readFile(String(p)) || new Uint8Array(0)) : new Uint8Array(0); fs.writeFileSync(p, Buffer.concat([Buffer.from(prev), ...chunks])); cb(); } catch (e) { cb(e); } } });
    // Peacock's image cache calls close() in its "finish" handler; the data is already on disk then.
    w.close = (cb) => { if (typeof cb === "function") queueMicrotask(cb); };
    w.path = p; w.bytesWritten = 0; queueMicrotask(() => { w.emit("open"); w.emit("ready"); }); return w;
  };
  // ---- promise API
  const P = (fn) => (...a) => new Promise((res, rej) => { try { res(fn(...a)); } catch (e) { rej(e); } });
  class FileHandle { constructor(fd) { this.fd = fd; }
    write(buf, a, b, c) { return P(() => ({ bytesWritten: fs.writeSync(this.fd, buf, a, b, c), buffer: buf }))(); }
    read(buf, off, len, pos) { return P(() => ({ bytesRead: fs.readSync(this.fd, buf, off, len, pos), buffer: buf }))(); }
    writeFile(d, o) { return P(() => { const f = getFd(this.fd); f.data = Buffer.from(typeof d === "string" ? Buffer.from(d, o && o.encoding || "utf8") : d); f.pos = f.data.length; f.dirty = true; })(); }
    readFile(o) { return P(() => { const f = getFd(this.fd); const enc = typeof o === "string" ? o : o && o.encoding; return enc ? f.data.toString(enc) : Buffer.from(f.data); })(); }
    sync() { return P(() => fs.fsyncSync(this.fd))(); } datasync() { return this.sync(); }
    stat() { return P(() => fs.fstatSync(this.fd))(); } truncate(l) { return P(() => fs.ftruncateSync(this.fd, l))(); }
    chmod() { return Promise.resolve(); } chown() { return Promise.resolve(); }
    close() { return P(() => fs.closeSync(this.fd))(); } }
  fs.promises = {
    readFile: P(fs.readFileSync), writeFile: P(fs.writeFileSync), appendFile: P((p, d, o) => { const prev = H.readFile(String(p)) || new Uint8Array(0); fs.writeFileSync(p, Buffer.concat([Buffer.from(prev), typeof d === "string" ? Buffer.from(d, o && o.encoding || "utf8") : Buffer.from(d)])); }),
    readdir: P(fs.readdirSync), mkdir: P(fs.mkdirSync), unlink: P(fs.unlinkSync), stat: P(fs.statSync), lstat: P(fs.lstatSync),
    rm: P(fs.rmSync), rmdir: P(fs.rmdirSync), access: P(fs.accessSync), rename: P(fs.renameSync), copyFile: P(fs.copyFileSync),
    realpath: P(fs.realpathSync), chmod: P(() => {}), chown: P(() => {}), utimes: P(() => {}), truncate: P(fs.truncateSync),
    open: P((p, fl) => new FileHandle(fs.openSync(p, fl))), readlink: P(fs.readlinkSync), symlink: P(() => {}), link: P(fs.linkSync),
    mkdtemp: P((pre) => { const d = pre + Math.random().toString(36).slice(2, 8); fs.mkdirSync(d, { recursive: true }); return d; }),
    constants: fs.constants,
  };
  // ---- callback API: every *Sync has a callback twin fn(...args, cb)
  const C = (fn) => function (...a) { const cb = typeof a[a.length - 1] === "function" ? a.pop() : null; let r, err = null; try { r = fn(...a); } catch (e) { err = e; } if (cb) queueMicrotask(() => cb(err, r)); };
  for (const name of Object.keys(fs)) { if (name.endsWith("Sync") && typeof fs[name] === "function") { const base = name.slice(0, -4); if (!(base in fs)) fs[base] = C(fs[name]); } }
  fs.exists = (p, cb) => queueMicrotask(() => cb(fs.existsSync(p)));
  fs.readFile = (p, opt, cb) => { if (typeof opt === "function") { cb = opt; opt = undefined; } C(fs.readFileSync)(p, opt, cb); };
  fs.writeFile = (p, d, opt, cb) => { if (typeof opt === "function") { cb = opt; opt = undefined; } C(fs.writeFileSync)(p, d, opt, cb); };
  fs.write = function (fd, buf, ...rest) { const cb = rest.pop(); let r, err = null; try { r = fs.writeSync(fd, buf, ...rest); } catch (e) { err = e; } queueMicrotask(() => cb(err, r, buf)); };
  fs.read = function (fd, buf, ...rest) { const cb = rest.pop(); let r, err = null; try { r = fs.readSync(fd, buf, ...rest); } catch (e) { err = e; } queueMicrotask(() => cb(err, r, buf)); };
  fs.realpath.native = fs.realpath;
  def("fs", fs);
  def("fs/promises", fs.promises);

  // ======================================================= os ====================================
  def("os", {
    platform: () => "freebsd", arch: () => "x64", type: () => "FreeBSD", release: () => "11.0",
    hostname: () => "ps5", homedir: () => H.cwd(), tmpdir: () => "/data/tmp", EOL: "\n",
    cpus: () => [{ model: "PS5", speed: 3500, times: { user: 0, nice: 0, sys: 0, idle: 0, irq: 0 } }],
    totalmem: () => 512 * 1024 * 1024, freemem: () => 256 * 1024 * 1024, uptime: () => H.now_ms() / 1000,
    networkInterfaces: () => ({}), userInfo: () => ({ username: "ps5", homedir: H.cwd(), uid: 0, gid: 0, shell: null }),
    endianness: () => "LE", loadavg: () => [0, 0, 0], availableParallelism: () => 1, machine: () => "x86_64",
    constants: { signals: {}, errno: {} },
  });

  // ======================================================= util ==================================
  const util = {
    inherits(ctor, sup) { ctor.super_ = sup; ctor.prototype = Object.create(sup.prototype, { constructor: { value: ctor, enumerable: false, writable: true, configurable: true } }); },
    promisify(fn) { return (...a) => new Promise((res, rej) => fn(...a, (e, r) => e ? rej(e) : res(r))); },
    callbackify(fn) { return (...a) => { const cb = a.pop(); fn(...a).then((r) => cb(null, r), (e) => cb(e)); }; },
    inspect(o) { try { return typeof o === "string" ? o : JSON.stringify(o); } catch (_) { return String(o); } },
    format(fmt, ...a) {
      if (typeof fmt !== "string") return [fmt, ...a].map((x) => util.inspect(x)).join(" ");
      let i = 0; let s = fmt.replace(/%[sdifjoO%]/g, (m) => { if (m === "%%") return "%"; if (i >= a.length) return m; const v = a[i++]; if (m === "%d" || m === "%i") return String(parseInt(v)); if (m === "%f") return String(parseFloat(v)); if (m === "%j") return JSON.stringify(v); if (m === "%s") return String(v); return util.inspect(v); });
      for (; i < a.length; i++) s += " " + util.inspect(a[i]); return s;
    },
    deprecate(fn) { return fn; },
    isDeepStrictEqual(a, b) { return JSON.stringify(a) === JSON.stringify(b); },
    types: { isArrayBuffer: (x) => x instanceof ArrayBuffer, isTypedArray: (x) => ArrayBuffer.isView(x) && !(x instanceof DataView), isDate: (x) => x instanceof Date, isRegExp: (x) => x instanceof RegExp, isNativeError: (x) => x instanceof Error, isPromise: (x) => x && typeof x.then === "function", isMap: (x) => x instanceof Map, isSet: (x) => x instanceof Set },
    TextEncoder: globalThis.TextEncoder, TextDecoder: globalThis.TextDecoder,
    debuglog: () => () => {},
  };
  util.inspect.custom = Symbol.for("nodejs.util.inspect.custom");
  def("util", util);

  // ======================================================= querystring ==========================
  def("querystring", {
    parse(str) { const o = Object.create(null); if (!str) return o; for (const pair of String(str).split("&")) { if (!pair) continue; const i = pair.indexOf("="); const k = decodeURIComponent(i < 0 ? pair : pair.slice(0, i)); const v = i < 0 ? "" : decodeURIComponent(pair.slice(i + 1).replace(/\+/g, " ")); if (k in o) { if (Array.isArray(o[k])) o[k].push(v); else o[k] = [o[k], v]; } else o[k] = v; } return o; },
    stringify(obj) { const parts = []; for (const k in obj) { const v = obj[k]; if (Array.isArray(v)) for (const x of v) parts.push(encodeURIComponent(k) + "=" + encodeURIComponent(x)); else parts.push(encodeURIComponent(k) + "=" + encodeURIComponent(v == null ? "" : v)); } return parts.join("&"); },
    escape: encodeURIComponent, unescape: decodeURIComponent, decode(s) { return this.parse(s); }, encode(o) { return this.stringify(o); },
  });

  // ======================================================= url ===================================
  // QuickJS lacks WHATWG URL; provide a practical implementation + legacy parse().
  const urlMod = buildUrl();
  def("url", urlMod);

  // ======================================================= stream (minimal) =====================
  const EE = mods.events.EventEmitter;
  // Node's Stream base is a plain function (callable without new); readable-stream relies on that.
  function Stream(opts) { if (!(this instanceof Stream)) return new Stream(opts); EE.call(this); }
  Stream.prototype = Object.create(EE.prototype);
  Stream.prototype.constructor = Stream;
  Stream.prototype.pipe = function (dest) { this.on("data", (c) => dest.write(c)); this.on("end", () => dest.end && dest.end()); return dest; };
  // Function-style constructors (callable via .call(this) by follow-redirects / readable-stream,
  // and still usable with new / class extends).
  function Readable(opt) { if (!(this instanceof Readable)) return new Readable(opt); Stream.call(this); this._readableState = { ended: false, flowing: null, objectMode: !!(opt && opt.objectMode) }; this.readable = true; if (opt && opt.read) this._read = opt.read; if (opt && opt.destroy) this._destroy = opt.destroy; }
  Readable.prototype = Object.create(Stream.prototype); Readable.prototype.constructor = Readable;
  Readable.prototype._read = function () {};
  Readable.prototype.push = function (chunk) { if (chunk === null) { this._readableState.ended = true; this.emit("end"); return false; } this.emit("data", chunk); return true; };
  Readable.prototype.unshift = function (c) { return this.push(c); };
  Readable.prototype.pipe = function (dest) { this.on("data", (c) => dest.write(c)); this.on("end", () => dest.end && dest.end()); this.on("error", (e) => dest.emit && dest.emit("error", e)); return dest; };
  Readable.prototype.unpipe = function () { return this; };
  Readable.prototype.on = function (e, f) { EP.on.call(this, e, f); if (e === "data" && this._readableState) this._readableState.flowing = true; return this; };
  Readable.prototype.addListener = Readable.prototype.on;
  Readable.prototype.resume = function () { return this; };
  Readable.prototype.pause = function () { return this; };
  Readable.prototype.setEncoding = function () { return this; };
  Readable.prototype.read = function () { return null; };
  Readable.prototype.destroy = function (e) { if (e) this.emit("error", e); this.emit("close"); return this; };
  Readable.prototype[Symbol.asyncIterator] = function () { const self = this; const q = []; let done = false, wake; self.on("data", (c) => { q.push(c); if (wake) { wake(); wake = null; } }); self.on("end", () => { done = true; if (wake) { wake(); wake = null; } }); return { async next() { while (!q.length && !done) await new Promise((r) => (wake = r)); return q.length ? { value: q.shift(), done: false } : { value: undefined, done: true }; } }; };

  function Writable(opt) { if (!(this instanceof Writable)) return new Writable(opt); Stream.call(this); this.writable = true; this._writableState = { ended: false, finished: false }; if (opt && opt.write) this._write = opt.write; if (opt && opt.final) this._final = opt.final; if (opt && opt.destroy) this._destroy = opt.destroy; }
  Writable.prototype = Object.create(Stream.prototype); Writable.prototype.constructor = Writable;
  Writable.prototype._write = function (c, e, cb) { cb(); };
  Writable.prototype.write = function (chunk, enc, cb) { if (typeof enc === "function") { cb = enc; enc = null; } try { this._write(chunk, enc, (e) => { if (cb) cb(e); if (e) this.emit("error", e); }); } catch (e) { if (cb) cb(e); this.emit("error", e); } return true; };
  Writable.prototype.end = function (chunk, enc, cb) { if (typeof chunk === "function") { cb = chunk; chunk = null; } else if (typeof enc === "function") { cb = enc; enc = null; } if (chunk != null) this.write(chunk, enc); if (this._writableState.finished) { if (cb) cb(); return this; } const fin = () => { this._writableState.finished = true; this.emit("finish"); this.emit("close"); if (cb) cb(); }; if (this._final) this._final(fin); else fin(); return this; };
  Writable.prototype.destroy = function (e) { if (e) this.emit("error", e); this.emit("close"); return this; };
  Writable.prototype.cork = function () {}; Writable.prototype.uncork = function () {};
  Writable.prototype.setDefaultEncoding = function () { return this; };

  function Duplex(opt) { if (!(this instanceof Duplex)) return new Duplex(opt); Readable.call(this, opt); this.writable = true; this._writableState = { ended: false, finished: false }; if (opt && opt.write) this._write = opt.write; if (opt && opt.final) this._final = opt.final; }
  Duplex.prototype = Object.create(Readable.prototype); Duplex.prototype.constructor = Duplex;
  Duplex.prototype.write = Writable.prototype.write; Duplex.prototype.end = Writable.prototype.end;
  Duplex.prototype._write = Writable.prototype._write; Duplex.prototype.cork = Writable.prototype.cork; Duplex.prototype.uncork = Writable.prototype.uncork;
  Duplex.prototype.setDefaultEncoding = Writable.prototype.setDefaultEncoding;

  function Transform(opt) { if (!(this instanceof Transform)) return new Transform(opt); Duplex.call(this, opt); if (opt && opt.transform) this._transform = opt.transform; if (opt && opt.flush) this._flush = opt.flush; }
  Transform.prototype = Object.create(Duplex.prototype); Transform.prototype.constructor = Transform;
  Transform.prototype._transform = function (c, e, cb) { cb(null, c); };

  function PassThrough(opt) { if (!(this instanceof PassThrough)) return new PassThrough(opt); Transform.call(this, opt); }
  PassThrough.prototype = Object.create(Transform.prototype); PassThrough.prototype.constructor = PassThrough;
  // Readable.from(iterable|asyncIterable): drive it and emit data/end. axios wraps stream responses
  // this way (Readable.from(asyncGenerator)) when maxContentLength is set, so it must actually end.
  Readable.from = function (src, opt) {
    const r = new Readable(opt);
    queueMicrotask(async () => {
      try {
        if (src && typeof src[Symbol.asyncIterator] === "function") { for await (const chunk of src) r.emit("data", chunk); }
        else if (src && typeof src[Symbol.iterator] === "function") { for (const chunk of src) r.emit("data", chunk); }
        else if (src != null) r.emit("data", src);
        r.emit("end"); r.emit("close");
      } catch (e) { r.emit("error", e); }
    });
    return r;
  };
  const streamMod = Object.assign(Stream, { Readable, Writable, Duplex, Transform, PassThrough, Stream, pipeline: (...a) => { const cb = a.pop(); try { let s = a[0]; for (let i = 1; i < a.length; i++) s = s.pipe(a[i]); s.on("finish", () => cb(null)); s.on("end", () => cb(null)); } catch (e) { cb(e); } }, finished: (s, cb) => { s.on("finish", () => cb()); s.on("end", () => cb()); s.on("close", () => cb()); } });
  def("stream", streamMod);
  def("stream/promises", { pipeline: util.promisify(streamMod.pipeline), finished: util.promisify(streamMod.finished) });
  def("string_decoder", { StringDecoder: class { constructor(enc) { this.enc = enc || "utf8"; } write(b) { return Buffer.from(b).toString(this.enc); } end() { return ""; } } });

  // ======================================================= crypto ================================
  const crypto = buildCrypto(H, Buffer, mods);
  def("crypto", crypto);

  // ======================================================= assert ================================
  function assert(v, msg) { if (!v) { const e = new Error(msg || "assertion failed"); e.code = "ERR_ASSERTION"; throw e; } }
  assert.ok = assert;
  assert.equal = (a, b, m) => assert(a == b, m); assert.strictEqual = (a, b, m) => assert(a === b, m);
  assert.notEqual = (a, b, m) => assert(a != b, m); assert.notStrictEqual = (a, b, m) => assert(a !== b, m);
  assert.deepEqual = assert.deepStrictEqual = (a, b, m) => assert(JSON.stringify(a) === JSON.stringify(b), m);
  assert.throws = (fn, m) => { try { fn(); } catch (_) { return; } assert(false, m || "expected throw"); };
  assert.fail = (m) => assert(false, m); assert.ifError = (e) => { if (e) throw e; };
  def("assert", assert); def("assert/strict", assert);

  // ======================================================= http / https ==========================
  const httpMod = buildHttp(mods, Buffer);
  def("http", httpMod);
  def("https", Object.assign({}, httpMod, { request: httpMod._httpsRequest, get: httpMod._httpsGet, globalAgent: httpMod.globalAgent }));

  // ======================================================= net (stubs) ===========================
  // Only Discord IPC + LiveSplit use net, both disabled on PS5. Provide a Socket that never connects.
  class NetSocket extends EE {
    connect() { queueMicrotask(() => this.emit("error", Object.assign(new Error("ECONNREFUSED"), { code: "ECONNREFUSED" }))); return this; }
    write() { return false; } end() { return this; } destroy() { this.emit("close"); return this; }
    setTimeout() { return this; } setNoDelay() { return this; } setKeepAlive() { return this; } unref() { return this; } ref() { return this; }
  }
  def("net", { Socket: NetSocket, connect: () => new NetSocket().connect(), createConnection: () => new NetSocket().connect(), createServer: () => { const s = new EE(); s.listen = () => s; s.close = () => s; return s; }, isIP: () => 0, isIPv4: () => false, isIPv6: () => false });
  def("tls", { connect: () => new NetSocket().connect(), createSecureContext: () => ({}), checkServerIdentity: () => undefined, convertALPNProtocols: () => {}, TLSSocket: NetSocket, rootCertificates: [] });

  // ======================================================= zlib (stubs) ==========================
  // Not used on PS5 gameplay paths. Provide identity-ish stubs that won't crash if touched.
  const zlibErr = () => { throw new Error("zlib not supported on this runtime"); };
  const CRC_TABLE = (() => { const t = new Int32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; t[n] = c; } return t; })();
  function crc32(data, value) { const b = typeof data === "string" ? Buffer.from(data) : data; let c = ~(value >>> 0); for (let i = 0; i < b.length; i++) c = CRC_TABLE[(c ^ b[i]) & 0xff] ^ (c >>> 8); return ~c >>> 0; }
  def("zlib", {
    crc32,
    gzipSync: zlibErr, gunzipSync: zlibErr, deflateSync: zlibErr, inflateSync: zlibErr,
    brotliCompressSync: zlibErr, brotliDecompressSync: zlibErr,
    createGzip: zlibErr, createGunzip: zlibErr, createInflate: zlibErr, createDeflate: zlibErr,
    constants: {},
  });

  // ======================================================= misc small builtins ===================
  def("timers", { setTimeout: globalThis.setTimeout, clearTimeout: globalThis.clearTimeout, setInterval: globalThis.setInterval, clearInterval: globalThis.clearInterval, setImmediate: globalThis.setImmediate, clearImmediate: globalThis.clearImmediate });
  def("timers/promises", { setTimeout: (ms, v) => new Promise((r) => globalThis.setTimeout(() => r(v), ms)), setImmediate: (v) => Promise.resolve(v) });
  def("tty", { isatty: () => false, ReadStream: class extends Readable {}, WriteStream: class extends Writable {} });
  def("readline", { createInterface: () => { const r = new EE(); r.question = (q, cb) => cb && cb(""); r.close = () => {}; r.on = () => r; r[Symbol.asyncIterator] = () => ({ next: async () => ({ done: true }) }); return r; } });
  def("async_hooks", { AsyncLocalStorage: class { constructor() { this._s = undefined; } run(store, cb, ...a) { const p = this._s; this._s = store; try { return cb(...a); } finally { this._s = p; } } getStore() { return this._s; } enterWith(s) { this._s = s; } disable() {} exit(cb, ...a) { const p = this._s; this._s = undefined; try { return cb(...a); } finally { this._s = p; } } }, AsyncResource: class { constructor() {} runInAsyncScope(fn, self, ...a) { return fn.apply(self, a); } bind(fn) { return fn; } emitDestroy() { return this; } }, createHook: () => ({ enable() { return this; }, disable() { return this; } }), executionAsyncId: () => 0, triggerAsyncId: () => 0 });
  def("child_process", { spawn: () => { const c = new EE(); c.stdout = new EE(); c.stderr = new EE(); c.stdin = { write() {}, end() {} }; c.kill = () => {}; c.unref = () => {}; queueMicrotask(() => c.emit("error", new Error("child_process not supported"))); return c; }, exec: (cmd, opt, cb) => { if (typeof opt === "function") cb = opt; if (cb) queueMicrotask(() => cb(new Error("child_process not supported"))); return new EE(); }, execSync: () => { throw new Error("child_process not supported"); }, execFile: (f, a, o, cb) => { cb = typeof a === "function" ? a : typeof o === "function" ? o : cb; if (cb) queueMicrotask(() => cb(new Error("child_process not supported"))); return new EE(); }, fork: () => { throw new Error("fork not supported"); } });
  def("http2", { createServer: () => { const s = new EE(); s.listen = () => s; s.close = () => s; return s; }, connect: () => { throw new Error("http2 not supported"); }, constants: {} });
  def("vm", { runInNewContext: (code, ctx) => { const keys = Object.keys(ctx || {}); const fn = new Function(...keys, code); return fn(...keys.map((k) => ctx[k])); }, runInThisContext: (code) => (0, eval)(code), compileFunction: (code, params) => new Function(...(params || []), code), Script: class { constructor(code) { this.code = code; } runInNewContext(ctx) { return mods.vm.runInNewContext(this.code, ctx); } runInThisContext() { return (0, eval)(this.code); } }, createContext: (o) => o || {} });
  def("worker_threads", { isMainThread: true, parentPort: null, Worker: class { constructor() { throw new Error("worker_threads not supported"); } }, threadId: 0 });
  def("perf_hooks", { performance: globalThis.performance, PerformanceObserver: class { observe() {} disconnect() {} } });
  def("module", { createRequire: () => globalThis.require, builtinModules: Object.keys(mods), Module: { createRequire: () => globalThis.require, builtinModules: Object.keys(mods) } });
  def("v8", { getHeapStatistics: () => ({ total_heap_size: 0, used_heap_size: 0, heap_size_limit: 512 * 1024 * 1024 }), serialize: (v) => Buffer.from(JSON.stringify(v)), deserialize: (b) => JSON.parse(Buffer.from(b).toString()) });
  def("diagnostics_channel", { channel: () => ({ publish() {}, subscribe() {}, hasSubscribers: false }), hasSubscribers: () => false });
  def("process", globalThis.process);
  def("constants", fs.constants);

  // ======================================================= process as an EventEmitter =============
  // Peacock saves profiles in process.on("SIGTERM") and then calls process.exit(); the host
  // delivers signals with __host-driven process.emit(name) and exits after exit() is called.
  {
    const proc = globalThis.process;
    proc._ev = Object.create(null);
    for (const k of Object.getOwnPropertyNames(EP)) if (k !== "constructor") proc[k] = EP[k];
    proc.exitCode = undefined;
    proc.exit = function (code) {
      const c = code === undefined ? (proc.exitCode === undefined ? 0 : proc.exitCode) : code;
      proc.exitCode = c;
      if (!proc._exiting) { proc._exiting = true; try { proc.emit("exit", c); } catch (e) { globalThis.__reportError(e); } }
      H.exit(c | 0);
    };
    proc.kill = () => true;
    proc.abort = () => H.exit(134);
    proc.emitWarning = (w) => { try { H.print("[warning] " + (w && w.message ? w.message : String(w))); } catch (_) {} };
    proc.binding = () => ({});
    proc.report = { getReport: () => ({}) };
    proc.on("uncaughtException", () => {}); // placeholder so emit() never throws for it
    proc.removeAllListeners("uncaughtException");
  }

  // ======================================================= require() =============================
  const cache = Object.create(null);
  globalThis.require = function require(name) {
    const bare = name.replace(/^node:/, "");
    if (bare in mods) return mods[bare];
    if (cache[name]) return cache[name].exports;
    // Peacock is a single bundle; it should never require relative files at runtime. If it does,
    // surface it loudly so we can see what's missing rather than returning undefined.
    throw Object.assign(new Error("Cannot find module '" + name + "'"), { code: "MODULE_NOT_FOUND" });
  };
  globalThis.require.cache = cache;
  globalThis.require.resolve = (name) => name;
  globalThis.require.main = undefined;
  globalThis.__nodeModules = mods;
})();
