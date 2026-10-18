// Node-compatibility layer for running the Peacock bundle (chunk0.js) on QuickJS inside the
// hitman-server payload. The C host (qjs_host.c) provides low-level primitives on globalThis.__host
// (file I/O, hashing, randomness, time, hrtime); everything a Node program expects is built on top
// of that here. No real sockets live in JS: the host accepts HTTP connections and calls the handler
// registered by http.createServer().
//
// This file is loaded before chunk0.js and installs require() + a module table of fake builtins.
"use strict";
(function () {
  const H = globalThis.__host; // { readFile, writeFile, readdir, stat, mkdir, unlink, rmrf, exists,
                               //   cwd, now_ms, hrtime_ns, hash(algo,bytes), hmac(algo,key,bytes),
                               //   random(n), print, exit, env(name) }

  // ---- TextEncoder / TextDecoder (UTF-8 only; QuickJS lacks them) -----------------------------
  if (typeof globalThis.TextEncoder === "undefined") {
    globalThis.TextEncoder = class TextEncoder {
      get encoding() { return "utf-8"; }
      encode(str) {
        str = String(str);
        // Unpaired surrogates encode as U+FFFD, as in Node (WHATWG).
        if (typeof str.isWellFormed === "function" && !str.isWellFormed()) str = typeof str.toWellFormed === "function" ? str.toWellFormed() : str.replace(/[\ud800-\udbff](?![\udc00-\udfff])|(?<![\ud800-\udbff])[\udc00-\udfff]/g, "\ufffd");
        if (H.utf8Encode) return H.utf8Encode(str);
        const out = [];
        for (let i = 0; i < str.length; i++) {
          let c = str.charCodeAt(i);
          if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
            const c2 = str.charCodeAt(i + 1);
            if (c2 >= 0xdc00 && c2 <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (c2 - 0xdc00); i++; }
          }
          if (c < 0x80) out.push(c);
          else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
          else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
          else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
        }
        return new Uint8Array(out);
      }
      encodeInto(str, dest) {
        const enc = this.encode(str);
        const n = Math.min(enc.length, dest.length);
        dest.set(enc.subarray(0, n));
        return { read: str.length, written: n };
      }
    };
  }
  if (typeof globalThis.TextDecoder === "undefined") {
    globalThis.TextDecoder = class TextDecoder {
      constructor(label, opts) { this.encoding = (label || "utf-8").toLowerCase().replace("utf8", "utf-8"); this.fatal = !!(opts && opts.fatal); this.ignoreBOM = !!(opts && opts.ignoreBOM); }
      decode(buf) {
        if (buf == null) return "";
        let b = buf instanceof Uint8Array ? buf : ArrayBuffer.isView(buf) ? new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength) : new Uint8Array(buf);
        // WHATWG: a leading BOM is dropped unless ignoreBOM; fatal throws on malformed input.
        if (!this.ignoreBOM && b.length >= 3 && b[0] === 0xef && b[1] === 0xbb && b[2] === 0xbf) b = b.subarray(3);
        if (H.utf8Decode) {
          const out = H.utf8Decode(b);
          if (this.fatal && out.indexOf("\ufffd") >= 0) {
            let inBytes = 0; for (let i = 0; i + 2 < b.length; i++) if (b[i] === 0xef && b[i + 1] === 0xbf && b[i + 2] === 0xbd) inBytes++;
            let inStr = 0; for (let i = out.indexOf("\ufffd"); i >= 0; i = out.indexOf("\ufffd", i + 1)) inStr++;
            if (inStr > inBytes) throw new TypeError("The encoded data was not valid for encoding utf-8");
          }
          return out;
        }
        let out = "", i = 0;
        while (i < b.length) {
          let c = b[i++];
          if (c < 0x80) { /* ascii */ }
          else if (c < 0xe0) c = ((c & 0x1f) << 6) | (b[i++] & 0x3f);
          else if (c < 0xf0) c = ((c & 0x0f) << 12) | ((b[i++] & 0x3f) << 6) | (b[i++] & 0x3f);
          else { c = ((c & 0x07) << 18) | ((b[i++] & 0x3f) << 12) | ((b[i++] & 0x3f) << 6) | (b[i++] & 0x3f); }
          if (c > 0xffff) { c -= 0x10000; out += String.fromCharCode(0xd800 + (c >> 10), 0xdc00 + (c & 0x3ff)); }
          else out += String.fromCharCode(c);
        }
        return out;
      }
    };
  }

  // ---- timers (QuickJS has none; the host pumps a queue) --------------------------------------
  // Node returns Timeout objects (ref/unref/hasRef/refresh, usable as a primitive id). Peacock calls
  // setInterval(...).unref() for its 3 s profile saver, so handles must be objects.
  const timers = globalThis.__timers = { q: [], id: 1 };
  class Timeout {
    constructor(fn, ms, args, repeat) {
      this._id = timers.id++; this._fn = fn; this._ms = Math.max(0, +ms || 0); this._args = args;
      this._repeat = repeat ? Math.max(1, this._ms) : 0; this._at = H.now_ms() + this._ms; this._ref = true;
      timers.q.push(this);
    }
    ref() { this._ref = true; return this; }
    unref() { this._ref = false; return this; }
    hasRef() { return this._ref; }
    refresh() { this._at = H.now_ms() + this._ms; if (!timers.q.includes(this)) timers.q.push(this); return this; }
    close() { globalThis.clearTimeout(this); return this; }
    [Symbol.toPrimitive]() { return this._id; }
  }
  globalThis.setTimeout = function (fn, ms, ...args) { return new Timeout(fn, ms, args, false); };
  globalThis.setInterval = function (fn, ms, ...args) { return new Timeout(fn, ms, args, true); };
  globalThis.clearTimeout = globalThis.clearInterval = function (h) {
    if (h == null) return;
    const id = typeof h === "object" ? h._id : +h;
    const i = timers.q.findIndex((t) => t._id === id);
    if (i >= 0) timers.q.splice(i, 1);
  };
  globalThis.setImmediate = function (fn, ...args) { const t = new Timeout(fn, 0, args, false); t._immediate = true; return t; };
  globalThis.clearImmediate = globalThis.clearTimeout;
  globalThis.__pumpTimers = function () {
    const now = H.now_ms();
    let ran = 0;
    const due = timers.q.filter((t) => t._at <= now).sort((a, b) => a._at - b._at || a._id - b._id);
    for (const t of due) {
      if (!timers.q.includes(t)) continue; // cleared by an earlier callback
      if (t._repeat) t._at = now + t._repeat;
      else { const i = timers.q.indexOf(t); if (i >= 0) timers.q.splice(i, 1); }
      try { t._fn(...t._args); } catch (e) { globalThis.__reportError(e); }
      ran++;
    }
    return ran;
  };
  // ms until the next timer is due (-1 = none). Unref'd timers still run, they just don't keep a
  // Node process alive; the payload never exits on idle, so they are treated the same.
  globalThis.__nextTimerDelay = function () {
    if (!timers.q.length) return -1;
    let min = Infinity;
    for (const t of timers.q) if (t._at < min) min = t._at;
    return Math.max(0, min - H.now_ms());
  };
  globalThis.__reportError = function (e) {
    try { H.print("[js] " + (e && e.stack ? e.stack : String(e))); } catch (_) {}
  };

  // ---- structuredClone -------------------------------------------------------------------------
  // Native deep copy (host.structuredClone) for plain objects/arrays; the kinds it hands back here.
  globalThis.__scFallback = function (v) {
    if (v instanceof Date) return new Date(v.getTime());
    if (v instanceof RegExp) return new RegExp(v.source, v.flags);
    if (v instanceof Map) { const m = new Map(); for (const [k, x] of v) m.set(structuredClone(k), structuredClone(x)); return m; }
    if (v instanceof Set) { const s = new Set(); for (const x of v) s.add(structuredClone(x)); return s; }
    if (v instanceof ArrayBuffer) return v.slice(0);
    if (v instanceof Uint8Array) return new Uint8Array(v); // a Buffer clones to a plain Uint8Array, as in Node
    if (ArrayBuffer.isView(v)) return new v.constructor(v);
    if (v instanceof Error) { const e = new (globalThis[v.name] || Error)(v.message); try { e.stack = v.stack; } catch (_) {} return e; }
    if (v instanceof Boolean || v instanceof Number || v instanceof String) return Object(v.valueOf());
    const o = {}; for (const k of Object.keys(v)) o[k] = structuredClone(v[k]); return o;
  };
  if (typeof globalThis.structuredClone === "undefined") {
    globalThis.structuredClone = function structuredClone(v) { return H.structuredClone(v); };
  }

  // ---- queueMicrotask already exists in QuickJS; performance.now bridge to host ----------------
  // QuickJS ships a read-only performance.now, so replace the whole object.
  try {
    globalThis.performance = { now: function () { return H.hrtime_ns() / 1e6; }, timeOrigin: H.now_ms() };
  } catch (_) { /* leave the native one if it cannot be replaced */ }

  module.exports = {}; // the shim itself exports nothing; it installs require()
})();
