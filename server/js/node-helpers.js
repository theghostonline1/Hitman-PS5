// Helper builders for node-modules.js: WHATWG URL, crypto (over the C host's hash/hmac/random),
// and the http module whose Server is driven by the C bridge instead of real sockets.
// Loaded before node-modules.js. Defines globalThis.buildUrl / buildCrypto / buildHttp.
"use strict";

globalThis.buildUrl = function buildUrl() {
  // WHATWG URL / URLSearchParams, good enough for Peacock's new URL(req.url, base) usage.
  class URLSearchParams {
    constructor(init) {
      this._ = [];
      if (typeof init === "string") { init = init.replace(/^\?/, ""); if (init) for (const p of init.split("&")) { const i = p.indexOf("="); this._.push([decodeURIComponent(i < 0 ? p : p.slice(0, i)), decodeURIComponent(i < 0 ? "" : p.slice(i + 1).replace(/\+/g, " "))]); } }
      else if (init && typeof init === "object") { if (typeof init[Symbol.iterator] === "function") for (const [k, v] of init) this._.push([String(k), String(v)]); else for (const k in init) this._.push([k, String(init[k])]); }
    }
    get(k) { const f = this._.find((e) => e[0] === k); return f ? f[1] : null; }
    getAll(k) { return this._.filter((e) => e[0] === k).map((e) => e[1]); }
    has(k) { return this._.some((e) => e[0] === k); }
    set(k, v) { const f = this._.find((e) => e[0] === k); if (f) { f[1] = String(v); this._ = this._.filter((e) => e[0] !== k || e === f); } else this._.push([k, String(v)]); }
    append(k, v) { this._.push([String(k), String(v)]); }
    delete(k) { this._ = this._.filter((e) => e[0] !== k); }
    forEach(cb, self) { for (const [k, v] of this._) cb.call(self, v, k, this); }
    keys() { return this._.map((e) => e[0])[Symbol.iterator](); }
    values() { return this._.map((e) => e[1])[Symbol.iterator](); }
    entries() { return this._.map((e) => e.slice())[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    sort() { this._.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); }
    toString() { return this._.map(([k, v]) => encodeURIComponent(k) + "=" + encodeURIComponent(v)).join("&"); }
    get size() { return this._.length; }
  }
  const RE = /^(?:([a-zA-Z][a-zA-Z0-9+.-]*):)?(?:\/\/(?:([^@/?#]*)@)?(\[[^\]]*\]|[^:/?#]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/;
  class URL {
    constructor(input, base) {
      input = String(input);
      let m = RE.exec(input);
      if ((!m || !m[1]) && base) { // relative: resolve against base
        const b = new URL(String(base));
        if (input.startsWith("//")) input = b.protocol + input;
        else if (input.startsWith("/")) input = b.protocol + "//" + b.host + input;
        else if (input.startsWith("?")) input = b.protocol + "//" + b.host + b.pathname + input;
        else if (input.startsWith("#")) input = b.protocol + "//" + b.host + b.pathname + b.search + input;
        else { const dir = b.pathname.replace(/[^/]*$/, ""); input = b.protocol + "//" + b.host + dir + input; }
        m = RE.exec(input);
      }
      if (!m || !m[1]) throw Object.assign(new TypeError("Invalid URL: " + input), { code: "ERR_INVALID_URL" });
      this.protocol = m[1].toLowerCase() + ":";
      const auth = m[2] || ""; const ai = auth.indexOf(":");
      this.username = ai < 0 ? auth : auth.slice(0, ai); this.password = ai < 0 ? "" : auth.slice(ai + 1);
      this.hostname = (m[3] || "").toLowerCase(); this.port = m[4] || "";
      this.pathname = m[5] || "/"; if (!this.pathname.startsWith("/") && this.hostname) this.pathname = "/" + this.pathname;
      this._search = m[6] || ""; this.hash = m[7] || "";
      this.searchParams = new URLSearchParams(this._search);
    }
    get host() { return this.hostname + (this.port ? ":" + this.port : ""); }
    get origin() { return this.protocol + "//" + this.host; }
    get search() { const s = this.searchParams.toString(); return s ? "?" + s : ""; }
    set search(v) { this.searchParams = new URLSearchParams(v); }
    get href() { return this.protocol + "//" + (this.username ? this.username + (this.password ? ":" + this.password : "") + "@" : "") + this.host + this.pathname + this.search + this.hash; }
    toString() { return this.href; }
    toJSON() { return this.href; }
  }
  if (typeof globalThis.URL === "undefined") globalThis.URL = URL;
  if (typeof globalThis.URLSearchParams === "undefined") globalThis.URLSearchParams = URLSearchParams;
  // legacy url.parse / url.format used by some middleware
  function parse(urlStr, parseQuery) {
    try {
      const u = new URL(urlStr, "http://x");
      const abs = /^[a-z][a-z0-9+.-]*:/i.test(urlStr);
      return {
        protocol: abs ? u.protocol : null, host: abs ? u.host : null, hostname: abs ? u.hostname : null,
        port: abs ? (u.port || null) : null, pathname: u.pathname, path: u.pathname + u.search,
        search: u.search || null, query: parseQuery ? Object.fromEntries(u.searchParams) : (u.search ? u.search.slice(1) : null),
        hash: u.hash || null, href: urlStr,
      };
    } catch (_) { return { protocol: null, host: null, pathname: urlStr, path: urlStr, search: null, query: parseQuery ? {} : null, hash: null, href: urlStr }; }
  }
  function format(u) { if (typeof u === "string") return u; if (u instanceof URL) return u.href; const proto = u.protocol ? (u.protocol.endsWith(":") ? u.protocol : u.protocol + ":") : ""; const host = u.host || (u.hostname || "") + (u.port ? ":" + u.port : ""); const search = u.search || (u.query ? (typeof u.query === "string" ? "?" + u.query : "?" + new URLSearchParams(u.query).toString()) : ""); return (proto ? proto + "//" : "") + host + (u.pathname || u.path || "") + search + (u.hash || ""); }
  return { URL, URLSearchParams, parse, format, fileURLToPath: (u) => (typeof u === "string" ? u : u.pathname).replace(/^file:\/\//, ""), pathToFileURL: (p) => new URL("file://" + p), domainToASCII: (d) => d, domainToUnicode: (d) => d, Url: function Url() {} };
};

globalThis.buildCrypto = function buildCrypto(H, Buffer, mods) {
  const EE = mods.events.EventEmitter;
  // Hashing/HMAC/random come from the C host (fast, uses the SDK). Big-int public-key crypto
  // (publicEncrypt/createCipheriv) is only on non-PS5 auth paths; stub so it never crashes boot.
  // Secret keys only (jsonwebtoken signs HS256 with createSecretKey). Asymmetric keys are not
  // used on PS5 paths; createPrivateKey/createPublicKey throw so jsonwebtoken falls back to a secret.
  class KeyObject {
    constructor(type, key) { this.type = type; this._key = key; }
    get symmetricKeySize() { return this.type === "secret" ? this._key.length : undefined; }
    get asymmetricKeyType() { return undefined; }
    export() { return Buffer.from(this._key); }
    equals(o) { return o instanceof KeyObject && o.type === this.type && Buffer.from(o._key).equals(this._key); }
  }
  function toBytes(data, enc) {
    if (data instanceof KeyObject) return Buffer.from(data._key);
    return typeof data === "string" ? Buffer.from(data, enc || "utf8") : Buffer.from(data);
  }
  // Hash/Hmac are also writable streams in Node (md5-file pipes a read stream into one and waits
  // for "readable"), so they are EventEmitters with write/end/read.
  function makeDigester(compute) {
    return class extends EE {
      constructor(...a) { super(); this._init(...a); this.chunks = []; this.writable = true; this._out = null; this._readOnce = false; }
      update(data, enc) { this.chunks.push(toBytes(data, enc)); return this; }
      digest(enc) { const b = Buffer.from(compute(this, Buffer.concat(this.chunks))); return enc ? b.toString(enc) : b; }
      write(chunk, enc, cb) { if (typeof enc === "function") { cb = enc; enc = undefined; } this.update(chunk, enc); if (cb) cb(); return true; }
      end(chunk, enc, cb) { if (typeof chunk === "function") { cb = chunk; chunk = null; } if (chunk != null) this.update(chunk, typeof enc === "string" ? enc : undefined); this._out = this.digest(); this.writable = false; queueMicrotask(() => { this.emit("readable"); this.emit("finish"); this.emit("end"); this.emit("close"); if (cb) cb(); }); return this; }
      read() { if (this._readOnce || !this._out) return null; this._readOnce = true; return this._out; }
      setEncoding() { return this; } destroy() { return this; } cork() {} uncork() {}
      copy() { const c = new this.constructor(this._algoArg, this._keyArg); c.chunks = this.chunks.slice(); return c; }
    };
  }
  const Hash = makeDigester((self, all) => H.hash(self.algo, all));
  Hash.prototype._init = function (algo) { this._algoArg = algo; this.algo = String(algo).toLowerCase().replace(/-/g, ""); };
  const Hmac = makeDigester((self, all) => H.hmac(self.algo, self.key, all));
  Hmac.prototype._init = function (algo, key) { this._algoArg = algo; this._keyArg = key; this.algo = String(algo).toLowerCase().replace(/-/g, "").replace(/^rsa/, ""); this.key = toBytes(key); };
  function randomBytes(n, cb) { const b = Buffer.from(H.random(n)); if (cb) { queueMicrotask(() => cb(null, b)); return; } return b; }
  function randomUUID() { const b = H.random(16); b[6] = (b[6] & 0x0f) | 0x40; b[8] = (b[8] & 0x3f) | 0x80; const h = []; for (const x of b) h.push(x.toString(16).padStart(2, "0")); const s = h.join(""); return s.slice(0, 8) + "-" + s.slice(8, 12) + "-" + s.slice(12, 16) + "-" + s.slice(16, 20) + "-" + s.slice(20); }
  const unsupported = (name) => () => { throw new Error("crypto." + name + " not supported on this runtime"); };
  return {
    KeyObject,
    createSecretKey: (key, enc) => new KeyObject("secret", toBytes(key, enc)),
    createHash: (algo) => new Hash(algo),
    createHmac: (algo, key) => new Hmac(algo, key),
    Hash, Hmac,
    getHashes: () => ["md5", "sha1", "sha256"],
    randomBytes, randomUUID, randomFillSync: (buf) => { const r = H.random(buf.length); buf.set(r); return buf; },
    randomInt: (min, max) => { if (max === undefined) { max = min; min = 0; } const r = H.random(4); const v = (r[0] | (r[1] << 8) | (r[2] << 16) | (r[3] << 24)) >>> 0; return min + (v % (max - min)); },
    getRandomValues: (buf) => { const r = H.random(buf.length); buf.set(r); return buf; },
    publicEncrypt: unsupported("publicEncrypt"), privateDecrypt: unsupported("privateDecrypt"),
    createPublicKey: unsupported("createPublicKey"), createPrivateKey: unsupported("createPrivateKey"),
    createCipheriv: unsupported("createCipheriv"), createDecipheriv: unsupported("createDecipheriv"),
    createSign: unsupported("createSign"), createVerify: unsupported("createVerify"),
    constants: {}, webcrypto: { getRandomValues: (buf) => { const r = H.random(buf.length); buf.set(r); return buf; }, randomUUID },
    timingSafeEqual: (a, b) => { if (a.length !== b.length) return false; let d = 0; for (let i = 0; i < a.length; i++) d |= a[i] ^ b[i]; return d === 0; },
  };
};

globalThis.buildHttp = function buildHttp(mods, Buffer) {
  const EE = mods.events.EventEmitter;
  // A connection-like object. on-finished (Express, body-parser) treats a message as finished when
  // its socket is not readable/writable, so these must be true until the response ends.
  function makeSocket(remote) {
    const s = new EE();
    s.readable = true; s.writable = true; s.destroyed = false; s.encrypted = false;
    s.remoteAddress = remote || "127.0.0.1"; s.remotePort = 0; s.remoteFamily = "IPv4";
    s.localAddress = "127.0.0.1"; s.localPort = 0;
    s.setTimeout = () => s; s.setNoDelay = () => s; s.setKeepAlive = () => s; s.ref = () => s; s.unref = () => s;
    s.address = () => ({ address: s.localAddress, port: s.localPort, family: "IPv4" });
    s.destroy = () => { s.destroyed = true; s.readable = false; s.writable = false; s.emit("close"); return s; };
    s.end = () => s; s.write = () => true; s.cork = () => {}; s.uncork = () => {};
    return s;
  }
  // IncomingMessage: a readable-ish object carrying the already-parsed request from the C bridge.
  class IncomingMessage extends EE {
    constructor(req) {
      super();
      this.method = req.method; this.url = req.url; this.httpVersion = "1.1";
      this.headers = {}; for (const k in req.headers) this.headers[k.toLowerCase()] = req.headers[k];
      this.rawHeaders = req.rawHeaders || []; this.socket = makeSocket(req.remoteAddress); this.connection = this.socket;
      this.__rawBody = req.body && req.body.length ? req.body : null; this.readable = true; this.complete = true; this.aborted = false; this.statusCode = null;
      this._flowed = false; this._enc = null;
    }
    // body-parser / raw-body read this as a stream. Deliver the whole body (once) as soon as a data
    // or end listener attaches, or on resume()/read(). Scheduling via microtask lets all listeners
    // attach first. This matters because the game POSTs its form body under an application/json
    // Content-Type, so the body must actually reach the parser.
    _flow() {
      if (this._flowed) return; this._flowed = true;
      queueMicrotask(() => {
        try {
          if (this.__rawBody) this.emit("data", this._enc ? this.__rawBody.toString(this._enc) : this.__rawBody);
          this.emit("end");
          this.emit("close");
        } catch (e) { globalThis.__reportError(e); }
      });
    }
    on(ev, fn) { super.on(ev, fn); if (ev === "data" || ev === "end" || ev === "readable") this._flow(); return this; }
    addListener(ev, fn) { return this.on(ev, fn); }
    once(ev, fn) { super.once(ev, fn); if (ev === "data" || ev === "end") this._flow(); return this; }
    setEncoding(enc) { this._enc = enc; return this; }
    pause() { return this; }
    resume() { this._flow(); return this; }
    read() { if (!this._readCalled) { this._readCalled = true; this._flow(); } return null; }
    pipe(dest) { this.on("data", (c) => dest.write(c)); this.on("end", () => dest.end && dest.end()); return dest; }
    unpipe() { return this; }
    setTimeout() { return this; } destroy() { this.aborted = true; return this; }
    [Symbol.asyncIterator]() { const body = this.__rawBody; let done = false; return { next() { if (done || !body) { done = true; return Promise.resolve({ done: true, value: undefined }); } done = true; return Promise.resolve({ done: false, value: body }); } }; }
  }
  // ServerResponse: collects status/headers/body, then hands them back to the C bridge via _finish.
  class ServerResponse extends EE {
    constructor(onDone, socket) {
      super();
      this.statusCode = 200; this.statusMessage = ""; this._headers = {}; this._chunks = []; this.finished = false;
      this.headersSent = false; this._onDone = onDone; this.socket = socket || makeSocket(); this.connection = this.socket; this.sendDate = true;
    }
    setHeader(k, v) { this._headers[k.toLowerCase()] = { name: k, value: v }; return this; }
    getHeader(k) { const h = this._headers[k.toLowerCase()]; return h ? h.value : undefined; }
    getHeaders() { const o = {}; for (const k in this._headers) o[k] = this._headers[k].value; return o; }
    removeHeader(k) { delete this._headers[k.toLowerCase()]; }
    hasHeader(k) { return k.toLowerCase() in this._headers; }
    writeHead(code, msg, headers) { this.statusCode = code; if (typeof msg === "string") this.statusMessage = msg; else headers = msg; if (headers) for (const k in headers) this.setHeader(k, headers[k]); this.headersSent = true; return this; }
    write(chunk, enc) { if (chunk != null) this._chunks.push(typeof chunk === "string" ? Buffer.from(chunk, typeof enc === "string" ? enc : "utf8") : Buffer.from(chunk)); return true; }
    end(chunk, enc, cb) { if (typeof chunk === "function") { cb = chunk; chunk = null; } else if (typeof enc === "function") { cb = enc; enc = null; } if (chunk != null) this.write(chunk, enc); if (this.finished) return this; this.finished = true; this.headersSent = true; const body = Buffer.concat(this._chunks); const headers = {}; for (const k in this._headers) headers[this._headers[k].name] = this._headers[k].value; try { this._onDone({ statusCode: this.statusCode, headers, body }); } catch (e) { globalThis.__reportError(e); } this.emit("finish"); this.emit("close"); if (cb) cb(); return this; }
    flushHeaders() { this.headersSent = true; }
    setTimeout() { return this; } writeContinue() {} writeProcessing() {}
    get writableEnded() { return this.finished; }
  }
  class Server extends EE {
    constructor(opts, handler) { super(); if (typeof opts === "function") { handler = opts; opts = {}; } if (handler) this.on("request", handler); this._handler = handler; globalThis.__httpServer = this; }
    listen(...args) { const cb = args.find((a) => typeof a === "function"); queueMicrotask(() => { this.emit("listening"); if (cb) cb(); }); globalThis.__httpListening = true; return this; }
    close(cb) { globalThis.__httpListening = false; if (cb) queueMicrotask(cb); this.emit("close"); return this; }
    address() { return { address: "0.0.0.0", port: Number(globalThis.__host.env("PORT") || 0), family: "IPv4" }; }
    setTimeout() { return this; } ref() { return this; } unref() { return this; }
    // Called by the C bridge for each request. reqData = {method,url,headers,rawHeaders,body,remoteAddress}
    _dispatch(reqData, onDone) {
      const req = new IncomingMessage(reqData);
      const res = new ServerResponse(onDone, req.socket);
      res.req = req; req.res = res;
      try { this.emit("request", req, res); } catch (e) { globalThis.__reportError(e); if (!res.finished) { res.statusCode = 500; res.end("Internal Server Error"); } }
      return res;
    }
  }
  const STATUS_CODES = { 200: "OK", 201: "Created", 204: "No Content", 301: "Moved Permanently", 302: "Found", 304: "Not Modified", 400: "Bad Request", 401: "Unauthorized", 403: "Forbidden", 404: "Not Found", 405: "Method Not Allowed", 410: "Gone", 500: "Internal Server Error", 502: "Bad Gateway", 503: "Service Unavailable" };

  // Outbound HTTP (axios's "http" adapter uses http.request). Backed by the host's synchronous
  // libcurl fetch; the response is delivered as a one-shot readable. Only the surface axios needs.
  const H = globalThis.__host;
  class ClientRequest extends EE {
    constructor(opts, cb) {
      super();
      if (typeof opts === "string") opts = parseReqUrl(opts);
      this._opts = opts || {};
      this._chunks = [];
      this._headers = {};
      const h = opts.headers || {};
      for (const k in h) this._headers[k] = h[k];
      if (cb) this.once("response", cb);
      this.method = (opts.method || "GET").toUpperCase();
      this.finished = false;
      queueMicrotask(() => { if (!this.finished && !this._sent) {} }); // wait for end()
    }
    setHeader(k, v) { this._headers[k] = v; }
    getHeader(k) { return this._headers[k]; }
    removeHeader(k) { delete this._headers[k]; }
    setTimeout(ms, cb) { if (cb) this.once("timeout", cb); return this; }
    setNoDelay() { return this; } setSocketKeepAlive() { return this; } flushHeaders() {}
    write(chunk) { if (chunk != null) this._chunks.push(typeof chunk === "string" ? Buffer.from(chunk) : Buffer.from(chunk)); return true; }
    abort() { this.aborted = true; this.emit("abort"); }
    destroy(err) { if (err) this.emit("error", err); return this; }
    end(chunk) {
      if (chunk != null) this.write(chunk);
      if (this._sent) return this; this._sent = true;
      const o = this._opts;
      const proto = o.protocol ? o.protocol.replace(":", "") : (o._https ? "https" : "http");
      const host = o.hostname || o.host || "127.0.0.1";
      const port = o.port ? ":" + o.port : "";
      const pathPart = o.path || "/";
      const url = /^https?:\/\//.test(pathPart) ? pathPart : proto + "://" + host + port + pathPart;
      const body = this._chunks.length ? Buffer.concat(this._chunks) : null;
      queueMicrotask(() => {
        let r;
        try { r = H.httpFetch(this.method, url, JSON.stringify(this._headers), body); }
        catch (e) { this.emit("error", e); return; }
        if (!r || !r.status) { this.emit("error", Object.assign(new Error("request failed: " + (r && r.error || "transport error")), { code: "ECONNREFUSED" })); return; }
        const res = new IncomingResponse(r);
        this.emit("response", res);
        res._deliver();
      });
      return this;
    }
  }
  class IncomingResponse extends EE {
    constructor(r) {
      super();
      this.statusCode = r.status; this.statusMessage = STATUS_CODES[r.status] || ""; this.httpVersion = "1.1";
      this.headers = {}; this.rawHeaders = [];
      this._body = r.body && r.body.length ? Buffer.from(r.body) : Buffer.alloc(0);
      for (const line of String(r.headers || "").split(/\r?\n/)) {
        const i = line.indexOf(":"); if (i < 0) continue;
        const k = line.slice(0, i).trim(); const v = line.slice(i + 1).trim(); if (!k) continue;
        const lk = k.toLowerCase();
        // libcurl already decoded the body (CURLOPT_ACCEPT_ENCODING) but leaves these headers in,
        // which would make a reader (axios) try to gunzip plain bytes or wait for the wrong length.
        if (lk === "content-encoding" || lk === "content-length" || lk === "transfer-encoding") continue;
        this.rawHeaders.push(k, v); this.headers[lk] = this.headers[lk] ? this.headers[lk] + ", " + v : v;
      }
      this.headers["content-length"] = String(this._body ? this._body.length : 0);
      this.complete = true; this.socket = makeSocket();
    }
    // The body is delivered once, lazily, when a consumer attaches (axios resolves response.data to
    // this object and the caller pipes it a tick later, so firing eagerly would emit to no listeners).
    _deliver() {}
    _flow() {
      if (this._flowed) return; this._flowed = true;
      queueMicrotask(() => { try { if (this._body.length) this.emit("data", this._enc ? this._body.toString(this._enc) : this._body); this.emit("end"); this.emit("close"); } catch (e) { globalThis.__reportError(e); } });
    }
    setEncoding(e) { this._enc = e; return this; }
    on(ev, fn) { super.on(ev, fn); if (ev === "data" || ev === "end" || ev === "readable") this._flow(); return this; }
    addListener(ev, fn) { return this.on(ev, fn); }
    once(ev, fn) { super.once(ev, fn); if (ev === "data" || ev === "end") this._flow(); return this; }
    pause() { return this; } resume() { this._flow(); return this; } destroy() { return this; } setTimeout() { return this; }
    read() { this._flow(); return null; }
    pipe(dest) { this.on("data", (c) => dest.write(c)); this.on("end", () => dest.end && dest.end()); return dest; }
    [Symbol.asyncIterator]() { const b = this._body; let done = false; return { next() { if (done || !b.length) { done = true; return Promise.resolve({ done: true, value: undefined }); } done = true; return Promise.resolve({ done: false, value: b }); } }; }
  }
  function parseReqUrl(u) { const m = /^(https?):\/\/([^/:]+)(?::(\d+))?(.*)$/.exec(u) || []; return { protocol: (m[1] || "http") + ":", hostname: m[2] || "127.0.0.1", port: m[3] || "", path: m[4] || "/", _https: m[1] === "https" }; }
  function doRequest(https, a, b, c) {
    let opts, cb;
    if (typeof a === "string") { opts = parseReqUrl(a); if (typeof b === "function") cb = b; else { opts = Object.assign(opts, b || {}); cb = c; } }
    else if (a && a.href) { opts = parseReqUrl(a.href); if (typeof b === "function") cb = b; else { opts = Object.assign(opts, b || {}); cb = c; } }
    else { opts = a || {}; cb = typeof b === "function" ? b : c; }
    if (https) opts._https = true;
    return new ClientRequest(opts, cb);
  }
  const Agent = class { constructor(o) { this.options = o || {}; this.maxSockets = Infinity; } destroy() {} };
  return {
    createServer: (opts, handler) => new Server(opts, handler),
    Server, ServerResponse, IncomingMessage, ClientRequest, STATUS_CODES,
    METHODS: ["GET", "POST", "PUT", "DELETE", "HEAD", "OPTIONS", "PATCH", "CONNECT", "TRACE"],
    globalAgent: new Agent(), Agent,
    request: (a, b, c) => doRequest(false, a, b, c),
    get: (a, b, c) => { const r = doRequest(false, a, b, c); r.end(); return r; },
    _httpsRequest: (a, b, c) => doRequest(true, a, b, c),
    _httpsGet: (a, b, c) => { const r = doRequest(true, a, b, c); r.end(); return r; },
  };
};
