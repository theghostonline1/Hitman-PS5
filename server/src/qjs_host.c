// QuickJS embedding host for the HITMAN backend: runs the Peacock bundle (chunk0.js) on QuickJS
// with the Node-compat shim (server/js/*.js). The host provides globalThis.__host (file I/O,
// hashing, randomness, time) and drives Peacock's http.createServer() handler directly from the
// C HTTP server (http.c) in-process. No PC, no Node.
//
// Build identically for macOS (test) and the PS5 payload; only the HTTP transport differs (the
// payload wires this to http.c, the Mac test harness drives qjs_dispatch() over a tiny socket loop).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "quickjs.h"

#ifndef QJS_HOST_STANDALONE
#include "hs.h"
#endif

// ---- host primitives: file I/O etc. These call the SDK/libc; on the PS5 /data is writable. -----
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_root[1024];      // working directory for relative paths (Peacock's runtime dir)
static char g_bundle[1024];    // absolute path of chunk0.js (Node's __filename)
static JSRuntime *g_rt;
static JSContext *g_ctx;
static JSValue   g_dispatch;   // the JS function the http server calls per request (set from JS)
static volatile int g_exit_requested;
static int g_exit_code;

// hashing: SHA-1, SHA-256, MD5 and HMAC, self-contained so the payload needs no extra lib.
#include "qjs_hash.h"

// Outbound HTTP (the only network the backend needs: image fetches from the CDN, and nothing on
// the game-logic path). libcurl is in the PS5 payload SDK and on the Mac.
#ifdef HS_HAVE_CURL
#include <curl/curl.h>
struct curl_buf { uint8_t *data; size_t len, cap; };
static size_t curl_sink(void *p, size_t sz, size_t nm, void *u) {
  struct curl_buf *b = u;
  size_t n = sz * nm;
  if (b->len + n > b->cap) { size_t nc = (b->len + n) * 2 + 1024; uint8_t *nd = realloc(b->data, nc); if (!nd) return 0; b->data = nd; b->cap = nc; }
  memcpy(b->data + b->len, p, n);
  b->len += n;
  return n;
}
static size_t curl_hdr(char *p, size_t sz, size_t nm, void *u) {
  struct curl_buf *b = u;
  size_t n = sz * nm;
  if (b->len + n > b->cap) { size_t nc = (b->len + n) * 2 + 512; uint8_t *nd = realloc(b->data, nc); if (!nd) return 0; b->data = nd; b->cap = nc; }
  memcpy(b->data + b->len, p, n);
  b->len += n;
  return n;
}
#endif

static char *read_whole(const char *path, size_t *len_out) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return NULL;
  struct stat st;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return NULL; }
  size_t n = (size_t)st.st_size;
  char *buf = malloc(n + 1);
  if (!buf) { close(fd); return NULL; }
  size_t got = 0;
  while (got < n) { ssize_t r = read(fd, buf + got, n - got); if (r <= 0) break; got += (size_t)r; }
  close(fd);
  buf[got] = 0;
  if (len_out) *len_out = got;
  return buf;
}

static int write_whole(const char *path, const uint8_t *data, size_t n) {
  char tmp[1100];
  snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return 0;
  size_t put = 0;
  while (put < n) { ssize_t w = write(fd, data + put, n - put); if (w <= 0) { close(fd); unlink(tmp); return 0; } put += (size_t)w; }
  // Data on disk before the rename: a crash right after it otherwise leaves an empty file under the
  // real name (seen on a console: an empty userdata/users/lop.json and Peacock never booted again).
  fsync(fd);
  close(fd);
  if (rename(tmp, path) != 0) { unlink(tmp); return 0; }
  return 1;
}

static int mkdirs_c(const char *path, int recursive) {
  if (!recursive) return mkdir(path, 0755) == 0 || errno == EEXIST;
  char tmp[1100];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
  }
  return mkdir(tmp, 0755) == 0 || errno == EEXIST;
}

static int rmrf_c(const char *path, int recursive) {
  struct stat st;
  if (lstat(path, &st) != 0) return 1;
  if (S_ISDIR(st.st_mode) && recursive) {
    DIR *d = opendir(path);
    if (d) {
      struct dirent *e;
      while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub[1200];
        snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
        rmrf_c(sub, 1);
      }
      closedir(d);
    }
    return rmdir(path) == 0;
  }
  return unlink(path) == 0;
}

// ---- __host methods --------------------------------------------------------------------------
static JSValue host_read_file(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  size_t n;
  char *buf = read_whole(p, &n);
  JS_FreeCString(ctx, p);
  if (!buf) return JS_NULL;
  JSValue arr = JS_NewArrayBufferCopy(ctx, (uint8_t *)buf, n);
  free(buf);
  JSValue u8 = JS_GetPropertyStr(ctx, JS_GetGlobalObject(ctx), "Uint8Array");
  JSValue ret = JS_CallConstructor(ctx, u8, 1, &arr);
  JS_FreeValue(ctx, u8);
  JS_FreeValue(ctx, arr);
  return ret;
}

static JSValue host_write_file(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  size_t n;
  uint8_t *data = JS_GetArrayBuffer(ctx, &n, argv[1]);
  int ok;
  if (data) {
    ok = write_whole(p, data, n);
  } else {
    // a typed array: get its buffer
    size_t off, len, bpe;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, argv[1], &off, &len, &bpe);
    uint8_t *base = JS_GetArrayBuffer(ctx, &n, ab);
    ok = base ? write_whole(p, base + off, len) : 0;
    JS_FreeValue(ctx, ab);
  }
  JS_FreeCString(ctx, p);
  return JS_NewBool(ctx, ok);
}

static JSValue host_exists(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  int ok = access(p, F_OK) == 0;
  JS_FreeCString(ctx, p);
  return JS_NewBool(ctx, ok);
}

static JSValue host_stat(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  struct stat st;
  int rc = stat(p, &st);
  JS_FreeCString(ctx, p);
  if (rc != 0) return JS_NULL;
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "type", JS_NewInt32(ctx, S_ISDIR(st.st_mode) ? 2 : 1));
  JS_SetPropertyStr(ctx, o, "size", JS_NewFloat64(ctx, (double)st.st_size));
  JS_SetPropertyStr(ctx, o, "mtime", JS_NewFloat64(ctx, (double)st.st_mtime * 1000.0));
  return o;
}

static int cmp_cstr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

// Names sorted with strcmp, like Node (libuv's scandir sorts), so load order is the same.
static JSValue host_readdir(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  DIR *d = opendir(p);
  JS_FreeCString(ctx, p);
  if (!d) return JS_NULL;
  size_t n = 0, cap = 64;
  char **names = malloc(cap * sizeof(*names));
  struct dirent *e;
  while (names && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    if (n == cap) { char **nn = realloc(names, (cap *= 2) * sizeof(*names)); if (!nn) break; names = nn; }
    names[n++] = strdup(e->d_name);
  }
  closedir(d);
  if (!names) return JS_ThrowOutOfMemory(ctx);
  qsort(names, n, sizeof(*names), cmp_cstr);
  JSValue arr = JS_NewArray(ctx);
  for (size_t i = 0; i < n; i++) { JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewString(ctx, names[i])); free(names[i]); }
  free(names);
  return arr;
}

static JSValue host_mkdir(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  int rec = JS_ToBool(ctx, argv[1]);
  int ok = mkdirs_c(p, rec);
  JS_FreeCString(ctx, p);
  return JS_NewBool(ctx, ok);
}

static JSValue host_unlink(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  int ok = unlink(p) == 0;
  JS_FreeCString(ctx, p);
  return JS_NewBool(ctx, ok);
}

static JSValue host_rmrf(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  int rec = JS_ToBool(ctx, argv[1]);
  int ok = rmrf_c(p, rec);
  JS_FreeCString(ctx, p);
  return JS_NewBool(ctx, ok);
}

static JSValue host_rename(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *a = JS_ToCString(ctx, argv[0]);
  const char *b = a ? JS_ToCString(ctx, argv[1]) : NULL;
  int ok = a && b && rename(a, b) == 0;
  if (a) JS_FreeCString(ctx, a);
  if (b) JS_FreeCString(ctx, b);
  return JS_NewBool(ctx, ok);
}

static JSValue make_u8(JSContext *ctx, const uint8_t *data, size_t n);
static int get_bytes(JSContext *ctx, JSValueConst v, uint8_t **out, size_t *n);

// Read-only file descriptors with positioned reads: the PS5 package builder reads ranges of the
// game's 30 GB chunk0.rpkg, which must never be loaded whole.
static JSValue host_open_read(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *p = JS_ToCString(ctx, argv[0]);
  if (!p) return JS_EXCEPTION;
  int fd = open(p, O_RDONLY);
  JS_FreeCString(ctx, p);
  return JS_NewInt32(ctx, fd);
}

static JSValue host_pread(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t fd = -1; double len = 0, pos = 0;
  JS_ToInt32(ctx, &fd, argv[0]); JS_ToFloat64(ctx, &len, argv[1]); JS_ToFloat64(ctx, &pos, argv[2]);
  if (fd < 0 || len < 0 || len > 512.0 * 1024 * 1024) return JS_ThrowRangeError(ctx, "pread: bad arguments");
  size_t n = (size_t)len;
  uint8_t *buf = malloc(n ? n : 1);
  if (!buf) return JS_ThrowOutOfMemory(ctx);
  size_t got = 0;
  while (got < n) {
    ssize_t r = pread(fd, buf + got, n - got, (off_t)pos + (off_t)got);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) break;
    got += (size_t)r;
  }
  JSValue ret = make_u8(ctx, buf, got);
  free(buf);
  return ret;
}

static JSValue host_fstat(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t fd = -1;
  JS_ToInt32(ctx, &fd, argv[0]);
  struct stat st;
  if (fd < 0 || fstat(fd, &st) != 0) return JS_NULL;
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "type", JS_NewInt32(ctx, S_ISDIR(st.st_mode) ? 2 : 1));
  JS_SetPropertyStr(ctx, o, "size", JS_NewFloat64(ctx, (double)st.st_size));
  JS_SetPropertyStr(ctx, o, "mtime", JS_NewFloat64(ctx, (double)st.st_mtime * 1000.0));
  return o;
}

static JSValue host_close_fd(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t fd = -1;
  JS_ToInt32(ctx, &fd, argv[0]);
  if (fd >= 0) close(fd);
  return JS_UNDEFINED;
}

// LZ4 block decompression (the game's resources), natively: the JS version took most of the
// package build time. Returns null when the data does not decode to exactly `size` bytes.
static JSValue host_lz4(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  uint8_t *src; size_t n;
  double dsize = 0;
  if (get_bytes(ctx, argv[0], &src, &n) != 0 || JS_ToFloat64(ctx, &dsize, argv[1]) || dsize < 0 || dsize > 1024.0 * 1024 * 1024) return JS_NULL;
  size_t size = (size_t)dsize, i = 0, o = 0;
  uint8_t *out = malloc(size ? size : 1);
  if (!out) return JS_ThrowOutOfMemory(ctx);
  int bad = 0;
  while (i < n && !bad) {
    uint8_t token = src[i++];
    size_t lit = token >> 4;
    if (lit == 15) { uint8_t b; do { if (i >= n) { bad = 1; break; } b = src[i++]; lit += b; } while (b == 255); }
    if (bad || i + lit > n || o + lit > size) { bad = 1; break; }
    memcpy(out + o, src + i, lit); i += lit; o += lit;
    if (i >= n) break;
    if (i + 2 > n) { bad = 1; break; }
    size_t off = src[i] | (src[i + 1] << 8); i += 2;
    size_t match = (token & 15) + 4;
    if ((token & 15) == 15) { uint8_t b; do { if (i >= n) { bad = 1; break; } b = src[i++]; match += b; } while (b == 255); }
    if (bad || off == 0 || off > o || o + match > size) { bad = 1; break; }
    for (size_t k = 0; k < match; k++, o++) out[o] = out[o - off];  // overlapping copies are allowed
  }
  JSValue ret = (!bad && o == size) ? make_u8(ctx, out, size) : JS_NULL;
  free(out);
  return ret;
}

#include "kraken.h"
// kraken(bytes, size, evenLen, mode): one Kraken block of a game run from its .pkg (ps5pkg.js), null when it does not
// decode to exactly `size` bytes.
static JSValue host_kraken(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  uint8_t *src; size_t n;
  uint32_t size = 0, even = 0, mode = 0;
  if (argc < 4 || get_bytes(ctx, argv[0], &src, &n) != 0 || JS_ToUint32(ctx, &size, argv[1]) || JS_ToUint32(ctx, &even, argv[2]) ||
      JS_ToUint32(ctx, &mode, argv[3]) || !size || size > KR_BLOCK) return JS_NULL;
  uint8_t *out = malloc(size);
  if (!out) return JS_ThrowOutOfMemory(ctx);
  JSValue ret = kraken_block(src, n, even, mode, out, size) == 0 ? make_u8(ctx, out, size) : JS_NULL;
  free(out);
  return ret;
}

#ifdef HS_HAVE_ZSTD
#include <zstd.h>
// One zstd frame (a chunk of a game packed into zstd packs by ps5-dump-forge, read by ps5pkg.js).
// Returns null when it does not decode to exactly `size` bytes.
static JSValue host_zstd(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  uint8_t *src; size_t n;
  double dsize = 0;
  if (get_bytes(ctx, argv[0], &src, &n) != 0 || JS_ToFloat64(ctx, &dsize, argv[1]) || dsize < 0 || dsize > 64.0 * 1024 * 1024) return JS_NULL;
  size_t size = (size_t)dsize;
  uint8_t *out = malloc(size ? size : 1);
  if (!out) return JS_ThrowOutOfMemory(ctx);
  size_t r = ZSTD_decompress(out, size, src, n);
  JSValue ret = (!ZSTD_isError(r) && r == size) ? make_u8(ctx, out, size) : JS_NULL;
  free(out);
  return ret;
}
#endif

// UTF-8 <-> string natively (Buffer.toString / TextDecoder / Buffer.from(string) in JS were the
// slowest part of reading big JSON files).
// WHATWG Encoding Standard UTF-8 decoder (what Node's Buffer#toString and TextDecoder do): each
// invalid subsequence becomes one U+FFFD. The input is rewritten to valid UTF-8 first, so QuickJS's
// own decoder never sees bad bytes.
static JSValue host_utf8_decode(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  uint8_t *p; size_t n;
  if (get_bytes(ctx, argv[0], &p, &n) != 0) return JS_ThrowTypeError(ctx, "utf8Decode: bytes expected");
  size_t i = 0;
  // fast path: already valid
  {
    size_t k = 0; int ok = 1;
    while (k < n) {
      uint8_t b = p[k];
      if (b < 0x80) { k++; continue; }
      size_t need; uint8_t lo = 0x80, hi = 0xBF;
      if (b >= 0xC2 && b <= 0xDF) need = 1;
      else if (b >= 0xE0 && b <= 0xEF) { need = 2; if (b == 0xE0) lo = 0xA0; if (b == 0xED) hi = 0x9F; }
      else if (b >= 0xF0 && b <= 0xF4) { need = 3; if (b == 0xF0) lo = 0x90; if (b == 0xF4) hi = 0x8F; }
      else { ok = 0; break; }
      if (k + need >= n) { ok = 0; break; }  // truncated sequence at the end
      if (p[k + 1] < lo || p[k + 1] > hi) { ok = 0; break; }
      for (size_t j = 2; j <= need; j++) if (p[k + j] < 0x80 || p[k + j] > 0xBF) { ok = 0; break; }
      if (!ok) break;
      k += need + 1;
    }
    if (ok) return JS_NewStringLen(ctx, (const char *)p, n);
  }
  uint8_t *out = malloc(n * 3 + 4);
  if (!out) return JS_ThrowOutOfMemory(ctx);
  size_t o = 0, needed = 0, seen = 0;
  uint32_t cp = 0; uint8_t lower = 0x80, upper = 0xBF;
#define EMIT_FFFD() do { out[o++] = 0xEF; out[o++] = 0xBF; out[o++] = 0xBD; } while (0)
  while (i < n) {
    uint8_t b = p[i];
    if (needed == 0) {
      i++;
      if (b <= 0x7F) { out[o++] = b; continue; }
      if (b >= 0xC2 && b <= 0xDF) { needed = 1; cp = b & 0x1F; }
      else if (b >= 0xE0 && b <= 0xEF) { if (b == 0xE0) lower = 0xA0; if (b == 0xED) upper = 0x9F; needed = 2; cp = b & 0xF; }
      else if (b >= 0xF0 && b <= 0xF4) { if (b == 0xF0) lower = 0x90; if (b == 0xF4) upper = 0x8F; needed = 3; cp = b & 7; }
      else EMIT_FFFD();
      continue;
    }
    if (b < lower || b > upper) {  // the byte is not consumed: it starts the next sequence
      cp = 0; needed = 0; seen = 0; lower = 0x80; upper = 0xBF;
      EMIT_FFFD();
      continue;
    }
    i++;
    lower = 0x80; upper = 0xBF;
    cp = (cp << 6) | (b & 0x3F);
    if (++seen == needed) {
      if (cp < 0x800) { out[o++] = 0xC0 | (cp >> 6); out[o++] = 0x80 | (cp & 0x3F); }
      else if (cp < 0x10000) { out[o++] = 0xE0 | (cp >> 12); out[o++] = 0x80 | ((cp >> 6) & 0x3F); out[o++] = 0x80 | (cp & 0x3F); }
      else { out[o++] = 0xF0 | (cp >> 18); out[o++] = 0x80 | ((cp >> 12) & 0x3F); out[o++] = 0x80 | ((cp >> 6) & 0x3F); out[o++] = 0x80 | (cp & 0x3F); }
      cp = 0; needed = 0; seen = 0;
    }
  }
  if (needed) EMIT_FFFD();
#undef EMIT_FFFD
  JSValue r = JS_NewStringLen(ctx, (const char *)out, o);
  free(out);
  return r;
}

static JSValue host_utf8_encode(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  size_t n;
  const char *s = JS_ToCStringLen(ctx, &n, argv[0]);
  if (!s) return JS_EXCEPTION;
  JSValue r = make_u8(ctx, (const uint8_t *)s, n);
  JS_FreeCString(ctx, s);
  return r;
}

static JSValue host_cwd(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  return JS_NewString(ctx, g_root);
}

static JSValue host_bundle_path(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  return JS_NewString(ctx, g_bundle);
}

static JSValue host_now_ms(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return JS_NewFloat64(ctx, (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6);
}

// Monotonic nanoseconds, strictly increasing between calls. Peacock uses process.hrtime.bigint()
// as event tokens and skips events whose token it has seen, so two calls must never collide (the
// Mac's CLOCK_MONOTONIC has microsecond resolution).
static int64_t mono_ns_strict(void) {
  static int64_t last;
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  int64_t v = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
  if (v <= last) v = last + 1;
  last = v;
  return v;
}

static JSValue host_hrtime_big(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  return JS_NewBigInt64(ctx, mono_ns_strict());
}

static JSValue host_hrtime_ns(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return JS_NewFloat64(ctx, (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec);
}

static int get_bytes(JSContext *ctx, JSValueConst v, uint8_t **out, size_t *n) {
  size_t len;
  uint8_t *p = JS_GetArrayBuffer(ctx, &len, v);
  if (p) { *out = p; *n = len; return 0; }
  size_t off, blen, bpe;
  JSValue ab = JS_GetTypedArrayBuffer(ctx, v, &off, &blen, &bpe);
  if (JS_IsException(ab)) return -1;
  p = JS_GetArrayBuffer(ctx, &len, ab);
  JS_FreeValue(ctx, ab);
  if (!p) return -1;
  *out = p + off; *n = blen; return 0;
}

static JSValue make_u8(JSContext *ctx, const uint8_t *data, size_t n) {
  JSValue ab = JS_NewArrayBufferCopy(ctx, data, n);
  JSValue u8c = JS_GetPropertyStr(ctx, JS_GetGlobalObject(ctx), "Uint8Array");
  JSValue ret = JS_CallConstructor(ctx, u8c, 1, &ab);
  JS_FreeValue(ctx, u8c);
  JS_FreeValue(ctx, ab);
  return ret;
}

static JSValue host_hash(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *algo = JS_ToCString(ctx, argv[0]);
  uint8_t *data; size_t n;
  if (!algo || get_bytes(ctx, argv[1], &data, &n) != 0) { if (algo) JS_FreeCString(ctx, algo); return JS_ThrowTypeError(ctx, "hash: bad args"); }
  uint8_t out[32]; size_t outn = 0;
  qjs_hash(algo, data, n, out, &outn);
  JS_FreeCString(ctx, algo);
  if (!outn) return JS_ThrowTypeError(ctx, "unsupported hash");
  return make_u8(ctx, out, outn);
}

static JSValue host_hmac(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *algo = JS_ToCString(ctx, argv[0]);
  uint8_t *key, *data; size_t kn, dn;
  if (!algo || get_bytes(ctx, argv[1], &key, &kn) != 0 || get_bytes(ctx, argv[2], &data, &dn) != 0) { if (algo) JS_FreeCString(ctx, algo); return JS_ThrowTypeError(ctx, "hmac: bad args"); }
  uint8_t out[32]; size_t outn = 0;
  qjs_hmac(algo, key, kn, data, dn, out, &outn);
  JS_FreeCString(ctx, algo);
  if (!outn) return JS_ThrowTypeError(ctx, "unsupported hmac");
  return make_u8(ctx, out, outn);
}

static JSValue host_random(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t n = 0;
  JS_ToInt32(ctx, &n, argv[0]);
  if (n < 0) n = 0;
  if (n > 1 << 20) n = 1 << 20;
  uint8_t *buf = malloc(n ? n : 1);
  if (!buf) return JS_ThrowOutOfMemory(ctx);
  int fd = open("/dev/urandom", O_RDONLY);
  if (fd >= 0) { size_t got = 0; while (got < (size_t)n) { ssize_t r = read(fd, buf + got, n - got); if (r <= 0) break; got += (size_t)r; } close(fd); }
  else { for (int i = 0; i < n; i++) buf[i] = (uint8_t)(rand() & 0xff); }
  JSValue ret = make_u8(ctx, buf, n);
  free(buf);
  return ret;
}

static JSValue host_print(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *s = JS_ToCString(ctx, argv[0]);
  if (s) {
#ifdef QJS_HOST_STANDALONE
    fprintf(stderr, "%s\n", s);
#else
    LOGI("%s", s);
#endif
    JS_FreeCString(ctx, s);
  }
  return JS_UNDEFINED;
}

static JSValue host_env(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  const char *name = JS_ToCString(ctx, argv[0]);
  if (!name) return JS_NULL;
  const char *v = getenv(name);
  JSValue ret = v ? JS_NewString(ctx, v) : JS_NULL;
  JS_FreeCString(ctx, name);
  return ret;
}

static JSValue host_exit(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t c = 0;
  if (argc > 0) JS_ToInt32(ctx, &c, argv[0]);
  g_exit_code = c;
  g_exit_requested = 1;
  return JS_UNDEFINED;
}

int qjs_exit_requested(int *code) {
  if (code) *code = g_exit_code;
  return g_exit_requested;
}

// host.httpFetch(method, url, headersJson, bodyOrNull) -> {status, headers:"block", body:Uint8Array}
// Synchronous (blocks the single JS thread), which is fine: image fetches are rare and the game
// waits on them anyway. Returns {status:0} on a transport error.
static JSValue host_http_fetch(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
#ifdef HS_HAVE_CURL
  const char *method = JS_ToCString(ctx, argv[0]);
  const char *url = JS_ToCString(ctx, argv[1]);
  const char *hdrs_json = JS_ToCString(ctx, argv[2]);
  uint8_t *body = NULL; size_t body_len = 0;
  if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) get_bytes(ctx, argv[3], &body, &body_len);
  JSValue ret = JS_NewObject(ctx);
  if (getenv("QJS_FETCH_FAIL")) {  // test hook: behave like an unreachable host
    JS_SetPropertyStr(ctx, ret, "status", JS_NewInt32(ctx, 0));
    JS_SetPropertyStr(ctx, ret, "error", JS_NewString(ctx, "Could not resolve host (test)"));
    goto done;
  }
  CURL *c = curl_easy_init();
  if (!c) { JS_SetPropertyStr(ctx, ret, "status", JS_NewInt32(ctx, 0)); goto done; }
  struct curl_buf bodybuf = {0}, hdrbuf = {0};
  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method && *method ? method : "GET");
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, curl_sink);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &bodybuf);
  curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, curl_hdr);
  curl_easy_setopt(c, CURLOPT_HEADERDATA, &hdrbuf);
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
#ifdef HS_CA_BUNDLE
  // The console's OpenSSL has no certificate store: verify against Mozilla's bundle built in
  // (third_party/cacert/cacert.pem, from curl.se).
  extern const char QJS_CA_BUNDLE[];
  extern const unsigned int QJS_CA_BUNDLE_LEN;
  struct curl_blob ca = { (void *)QJS_CA_BUNDLE, QJS_CA_BUNDLE_LEN, CURL_BLOB_NOCOPY };
  curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &ca);
#endif
  struct curl_slist *hl = NULL;
  JSValue hj = JS_ParseJSON(ctx, hdrs_json, strlen(hdrs_json), "<h>");
  if (JS_IsObject(hj)) {
    JSPropertyEnum *tab; uint32_t n;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, hj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
      for (uint32_t i = 0; i < n; i++) {
        const char *k = JS_AtomToCString(ctx, tab[i].atom);
        JSValue v = JS_GetProperty(ctx, hj, tab[i].atom);
        const char *vs = JS_ToCString(ctx, v);
        if (k && vs) { char line[2048]; snprintf(line, sizeof(line), "%s: %s", k, vs); hl = curl_slist_append(hl, line); }
        if (k) JS_FreeCString(ctx, k);
        if (vs) JS_FreeCString(ctx, vs);
        JS_FreeValue(ctx, v);
        JS_FreeAtom(ctx, tab[i].atom);
      }
      js_free(ctx, tab);
    }
  }
  JS_FreeValue(ctx, hj);
  if (hl) curl_easy_setopt(c, CURLOPT_HTTPHEADER, hl);
  if (body && body_len) { curl_easy_setopt(c, CURLOPT_POSTFIELDS, body); curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)body_len); }
  CURLcode rc = curl_easy_perform(c);
  long status = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
  JS_SetPropertyStr(ctx, ret, "status", JS_NewInt32(ctx, rc == CURLE_OK ? (int)status : 0));
  JS_SetPropertyStr(ctx, ret, "headers", JS_NewStringLen(ctx, hdrbuf.data ? (char *)hdrbuf.data : "", hdrbuf.len));
  JS_SetPropertyStr(ctx, ret, "body", make_u8(ctx, bodybuf.data ? bodybuf.data : (uint8_t *)"", bodybuf.len));
  if (rc != CURLE_OK) JS_SetPropertyStr(ctx, ret, "error", JS_NewString(ctx, curl_easy_strerror(rc)));
  free(bodybuf.data); free(hdrbuf.data);
  if (hl) curl_slist_free_all(hl);
  curl_easy_cleanup(c);
done:
  if (method) JS_FreeCString(ctx, method);
  if (url) JS_FreeCString(ctx, url);
  if (hdrs_json) JS_FreeCString(ctx, hdrs_json);
  return ret;
#else
  JSValue ret = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, ret, "status", JS_NewInt32(ctx, 0));
  JS_SetPropertyStr(ctx, ret, "error", JS_NewString(ctx, "no HTTP client in this build"));
  return ret;
#endif
}

// structuredClone, natively. Peacock clones challenge and progression data tens of thousands of
// times per Hub page; a JSON round trip took ~1.7 s of a 2.2 s request (and loses undefined, NaN,
// Dates). Plain objects and arrays are copied here; other kinds go to __scFallback in JS.
typedef struct { void **keys; JSValue *vals; uint32_t cap, n; } sc_map;

static uint32_t sc_hash(void *p) { uintptr_t x = (uintptr_t)p; x ^= x >> 17; x *= 0xed5ad4bbU; x ^= x >> 11; return (uint32_t)x; }
static JSValue *sc_find(sc_map *m, void *k) {
  if (!m->cap) return NULL;
  for (uint32_t i = sc_hash(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
    if (!m->keys[i]) return NULL;
    if (m->keys[i] == k) return &m->vals[i];
  }
}
static int sc_put(JSContext *ctx, sc_map *m, void *k, JSValue v) {
  if ((m->n + 1) * 10 >= m->cap * 7) {
    uint32_t nc = m->cap ? m->cap * 2 : 64;
    void **nk = calloc(nc, sizeof(void *));
    JSValue *nv = calloc(nc, sizeof(JSValue));
    if (!nk || !nv) { free(nk); free(nv); return -1; }
    for (uint32_t i = 0; i < m->cap; i++) if (m->keys[i]) {
      uint32_t j = sc_hash(m->keys[i]) & (nc - 1);
      while (nk[j]) j = (j + 1) & (nc - 1);
      nk[j] = m->keys[i]; nv[j] = m->vals[i];
    }
    free(m->keys); free(m->vals);
    m->keys = nk; m->vals = nv; m->cap = nc;
  }
  uint32_t i = sc_hash(k) & (m->cap - 1);
  while (m->keys[i]) i = (i + 1) & (m->cap - 1);
  m->keys[i] = k; m->vals[i] = JS_DupValue(ctx, v); m->n++;
  return 0;
}
static void sc_free(JSContext *ctx, sc_map *m) {
  for (uint32_t i = 0; i < m->cap; i++) if (m->keys[i]) JS_FreeValue(ctx, m->vals[i]);
  free(m->keys); free(m->vals);
}

static JSValue sc_clone(JSContext *ctx, JSValueConst v, sc_map *m, int depth) {
  if (!JS_IsObject(v)) {
    if (JS_IsSymbol(v)) return JS_ThrowTypeError(ctx, "Symbol could not be cloned");
    return JS_DupValue(ctx, v);
  }
  if (depth > 4000) return JS_ThrowRangeError(ctx, "structuredClone: object nesting too deep");
  void *key = JS_VALUE_GET_PTR(v);
  JSValue *hit = sc_find(m, key);
  if (hit) return JS_DupValue(ctx, *hit);
  if (JS_IsFunction(ctx, v)) return JS_ThrowTypeError(ctx, "function could not be cloned");
  int is_array = JS_IsArray(v) && !JS_IsProxy(v);
  if (!is_array && JS_GetClassID(v) != 1 /* JS_CLASS_OBJECT */) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue fb = JS_GetPropertyStr(ctx, g, "__scFallback");
    JS_FreeValue(ctx, g);
    JSValue r = JS_Call(ctx, fb, JS_UNDEFINED, 1, &v);
    JS_FreeValue(ctx, fb);
    if (!JS_IsException(r)) sc_put(ctx, m, key, r);
    return r;
  }
  JSValue out = is_array ? JS_NewArray(ctx) : JS_NewObject(ctx);
  if (JS_IsException(out) || sc_put(ctx, m, key, out)) return out;
  JSPropertyEnum *tab; uint32_t len;
  if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) { JS_FreeValue(ctx, out); return JS_EXCEPTION; }
  for (uint32_t i = 0; i < len; i++) {
    JSValue x = JS_GetProperty(ctx, v, tab[i].atom);
    if (JS_IsException(x)) { JS_FreePropertyEnum(ctx, tab, len); JS_FreeValue(ctx, out); return JS_EXCEPTION; }
    JSValue c = sc_clone(ctx, x, m, depth + 1);
    JS_FreeValue(ctx, x);
    if (JS_IsException(c)) { JS_FreePropertyEnum(ctx, tab, len); JS_FreeValue(ctx, out); return JS_EXCEPTION; }
    JS_DefinePropertyValue(ctx, out, tab[i].atom, c, JS_PROP_C_W_E);
  }
  JS_FreePropertyEnum(ctx, tab, len);
  if (is_array) {  // keeps trailing holes: length is the source's
    JSValue l = JS_GetPropertyStr(ctx, v, "length");
    JS_SetPropertyStr(ctx, out, "length", l);
  }
  return out;
}

static JSValue host_structured_clone(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_UNDEFINED;
  sc_map m = {0};
  JSValue r = sc_clone(ctx, argv[0], &m, 0);
  sc_free(ctx, &m);
  return r;
}

// JS calls __host.registerDispatch(fn) once the http server is up.
static JSValue host_register_dispatch(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  if (!JS_IsUndefined(g_dispatch)) JS_FreeValue(ctx, g_dispatch);
  g_dispatch = JS_DupValue(ctx, argv[0]);
  return JS_UNDEFINED;
}

static JSValue host_global_get(JSContext *ctx, const char *name) {
  JSValue g = JS_GetGlobalObject(ctx);
  JSValue v = JS_GetPropertyStr(ctx, g, name);
  JS_FreeValue(ctx, g);
  return v;
}

// Pump timers + microtasks + a bounded number of pending jobs. Called from the HTTP loop.
// A request or timer that runs away (an endless loop in some code path) must not take the whole
// backend down with it: JS gets interrupted once its deadline passes (0 = none, e.g. during boot).
static int64_t g_deadline_ns;
static int interrupt_handler(JSRuntime *rt, void *opaque) {
  if (!g_deadline_ns) return 0;
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec) > g_deadline_ns;
}
static void set_deadline(int seconds) {
  if (!seconds) { g_deadline_ns = 0; return; }
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
  g_deadline_ns = (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec + (int64_t)seconds * 1000000000LL;
}

static int g_rej_n;
static void report_rejections(JSContext *ctx);

void qjs_pump(void) {
  JSContext *c;
  int64_t saved = g_deadline_ns;
  if (!saved) set_deadline(60);
  while (JS_ExecutePendingJob(g_rt, &c) > 0) {}
  JSValue pump = host_global_get(g_ctx, "__pumpTimers");
  if (JS_IsFunction(g_ctx, pump)) {
    JSValue r = JS_Call(g_ctx, pump, JS_UNDEFINED, 0, NULL);
    JS_FreeValue(g_ctx, r);
  }
  JS_FreeValue(g_ctx, pump);
  while (JS_ExecutePendingJob(g_rt, &c) > 0) {}
  if (g_rej_n) report_rejections(g_ctx);  // still unhandled after the queue drained, as Node reports
  g_deadline_ns = saved;
}

// Deliver a signal (e.g. "SIGTERM") to process.on(...) handlers.
void qjs_signal(const char *name) {
  JSValue proc = host_global_get(g_ctx, "process");
  JSValue emit = JS_GetPropertyStr(g_ctx, proc, "emit");
  if (JS_IsFunction(g_ctx, emit)) {
    JSValue arg = JS_NewString(g_ctx, name);
    JSValue r = JS_Call(g_ctx, emit, proc, 1, &arg);
    if (JS_IsException(r)) { JSValue e = JS_GetException(g_ctx); JS_FreeValue(g_ctx, e); }
    JS_FreeValue(g_ctx, r);
    JS_FreeValue(g_ctx, arg);
  }
  JS_FreeValue(g_ctx, emit);
  JS_FreeValue(g_ctx, proc);
  qjs_pump();
}

// ms until the next JS timer is due, or -1 when none.
int qjs_next_timer_ms(void) {
  JSValue f = host_global_get(g_ctx, "__nextTimerDelay");
  int ms = -1;
  if (JS_IsFunction(g_ctx, f)) {
    JSValue r = JS_Call(g_ctx, f, JS_UNDEFINED, 0, NULL);
    double d = -1;
    if (!JS_IsException(r)) JS_ToFloat64(g_ctx, &d, r);
    else { JSValue e = JS_GetException(g_ctx); JS_FreeValue(g_ctx, e); }
    JS_FreeValue(g_ctx, r);
    ms = d < 0 ? -1 : (d > 60000 ? 60000 : (int)d);
  }
  JS_FreeValue(g_ctx, f);
  return ms;
}

// Rejections with no handler. QuickJS reports a rejection the moment it happens, even when a handler
// is attached a moment later (Promise.allSettled does exactly that). Node only reports promises still
// unhandled once the microtask queue has drained, so collect them here and report in qjs_pump().
// The backend must keep serving either way, so they are only logged.
#define MAX_PENDING_REJ 64
static JSValue g_rej_p[MAX_PENDING_REJ], g_rej_r[MAX_PENDING_REJ];

static void rejection_tracker(JSContext *ctx, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque) {
  if (is_handled) {
    for (int i = 0; i < g_rej_n; i++)
      if (JS_VALUE_GET_PTR(g_rej_p[i]) == JS_VALUE_GET_PTR(promise)) {
        JS_FreeValue(ctx, g_rej_p[i]); JS_FreeValue(ctx, g_rej_r[i]);
        g_rej_p[i] = g_rej_p[--g_rej_n]; g_rej_r[i] = g_rej_r[g_rej_n];
        break;
      }
    return;
  }
  if (g_rej_n < MAX_PENDING_REJ) { g_rej_p[g_rej_n] = JS_DupValue(ctx, promise); g_rej_r[g_rej_n] = JS_DupValue(ctx, reason); g_rej_n++; }
}

static void report_rejections(JSContext *ctx) {
  for (int i = 0; i < g_rej_n; i++) {
    JSValueConst reason = g_rej_r[i];
    const char *msg = JS_ToCString(ctx, reason);
    JSValue st = JS_IsObject(reason) ? JS_GetPropertyStr(ctx, reason, "stack") : JS_UNDEFINED;
    const char *stk = JS_IsString(st) ? JS_ToCString(ctx, st) : NULL;
#ifdef QJS_HOST_STANDALONE
    fprintf(stderr, "[js] unhandled rejection: %s\n", stk ? stk : (msg ? msg : "?"));
#else
    LOGW("js unhandled rejection: %s", stk ? stk : (msg ? msg : "?"));
#endif
    if (msg) JS_FreeCString(ctx, msg);
    if (stk) JS_FreeCString(ctx, stk);
    JS_FreeValue(ctx, st);
    JS_FreeValue(ctx, g_rej_p[i]); JS_FreeValue(ctx, g_rej_r[i]);
  }
  g_rej_n = 0;
}

static void install_host(JSContext *ctx) {
  JSValue g = JS_GetGlobalObject(ctx);
  JSValue h = JS_NewObject(ctx);
#define FN(name, fn, n) JS_SetPropertyStr(ctx, h, name, JS_NewCFunction(ctx, fn, name, n))
  FN("readFile", host_read_file, 1);
  FN("writeFile", host_write_file, 2);
  FN("exists", host_exists, 1);
  FN("stat", host_stat, 1);
  FN("readdir", host_readdir, 1);
  FN("mkdir", host_mkdir, 2);
  FN("unlink", host_unlink, 1);
  FN("rmrf", host_rmrf, 2);
  FN("rename", host_rename, 2);
  FN("openRead", host_open_read, 1);
  FN("pread", host_pread, 3);
  FN("fstat", host_fstat, 1);
  FN("closeFd", host_close_fd, 1);
  FN("lz4", host_lz4, 2);
  FN("kraken", host_kraken, 4);
#ifdef HS_HAVE_ZSTD
  FN("zstd", host_zstd, 2);
#endif
  FN("utf8Decode", host_utf8_decode, 1);
  FN("utf8Encode", host_utf8_encode, 1);
  FN("cwd", host_cwd, 0);
  FN("bundlePath", host_bundle_path, 0);
  FN("now_ms", host_now_ms, 0);
  FN("hrtime_ns", host_hrtime_ns, 0);
  FN("hrtimeBig", host_hrtime_big, 0);
  FN("hash", host_hash, 2);
  FN("hmac", host_hmac, 3);
  FN("random", host_random, 1);
  FN("print", host_print, 1);
  FN("env", host_env, 1);
  FN("registerDispatch", host_register_dispatch, 1);
  FN("exit", host_exit, 1);
  FN("httpFetch", host_http_fetch, 4);
  FN("structuredClone", host_structured_clone, 1);
#undef FN
  JS_SetPropertyStr(ctx, g, "__host", h);
  JS_FreeValue(ctx, g);
}

// The payload has no JS files on disk; it registers them here (basename -> source) so eval_file
// finds them. The Mac test leaves this empty and reads from disk.
#include "qjs_embed.h"
static const embedded_js *g_embedded_js;
void qjs_set_embedded(const embedded_js *tab) { g_embedded_js = tab; }
static const char *embedded_lookup(const char *label) {
  if (!g_embedded_js) return NULL;
  for (const embedded_js *e = g_embedded_js; e->name; e++) if (!strcmp(e->name, label)) return e->src;
  return NULL;
}

static int eval_file(JSContext *ctx, const char *path, const char *label) {
  size_t n;
  char *src = read_whole(path, &n);
  const char *emb = NULL;
  if (!src) {
    emb = embedded_lookup(label);
    if (!emb) {
#ifdef QJS_HOST_STANDALONE
      fprintf(stderr, "cannot read %s\n", path);
#else
      LOGE("cannot read %s (not embedded)", label);
#endif
      return -1;
    }
    n = strlen(emb);
  }
  JSValue r = JS_Eval(ctx, src ? src : emb, n, label, JS_EVAL_TYPE_GLOBAL);
  free(src);
  if (JS_IsException(r)) {
    JSValue e = JS_GetException(ctx);
    const char *msg = JS_ToCString(ctx, e);
    JSValue st = JS_GetPropertyStr(ctx, e, "stack");
    const char *stk = JS_IsUndefined(st) ? NULL : JS_ToCString(ctx, st);
#ifdef QJS_HOST_STANDALONE
    fprintf(stderr, "%s error: %s\n%s\n", label, msg ? msg : "?", stk ? stk : "");
#else
    LOGE("%s error: %s %s", label, msg ? msg : "?", stk ? stk : "");
#endif
    if (msg) JS_FreeCString(ctx, msg);
    if (stk) JS_FreeCString(ctx, stk);
    JS_FreeValue(ctx, st);
    JS_FreeValue(ctx, e);
    JS_FreeValue(ctx, r);
    return -1;
  }
  JS_FreeValue(ctx, r);
  return 0;
}

// Boot: create runtime, install host + shim, load the bundle. js_dir holds the shim files,
// bundle is chunk0.js, root is the working directory for Peacock's runtime data.
int qjs_boot(const char *js_dir, const char *bundle, const char *root) {
  snprintf(g_root, sizeof(g_root), "%s", root);
  if (bundle[0] == '/') snprintf(g_bundle, sizeof(g_bundle), "%s", bundle);
  else snprintf(g_bundle, sizeof(g_bundle), "%s/%s", root, bundle);
#ifdef HS_HAVE_CURL
  curl_global_init(CURL_GLOBAL_DEFAULT);
#endif
  g_rt = JS_NewRuntime();
  if (!g_rt) return -1;
  JS_SetMemoryLimit(g_rt, 0);                 // no artificial cap; the console has the RAM budget
  JS_SetMaxStackSize(g_rt, 4 * 1024 * 1024);
  g_ctx = JS_NewContext(g_rt);
  if (!g_ctx) return -1;
  g_dispatch = JS_UNDEFINED;
  JS_SetHostPromiseRejectionTracker(g_rt, rejection_tracker, NULL);
  JS_SetInterruptHandler(g_rt, interrupt_handler, NULL);
  install_host(g_ctx);

  char path[1200];
  // process global must exist before the shims run
  static const char *PRE =
      "globalThis.process = globalThis.process || { versions:{node:'20.19.0',v8:'0',modules:'0'},"
      " version:'v20.19.0', platform:'freebsd', arch:'x64', pid:1, ppid:0, title:'hitman-server',"
      " env:new Proxy({}, {get:(t,k)=>typeof k==='string'?(k in t?t[k]:(__host.env(k)??undefined)):undefined,"
      " set:(t,k,v)=>{t[k]=String(v);return true;}, deleteProperty:(t,k)=>{delete t[k];return true;},"
      " has:(t,k)=>(k in t)||(typeof k==='string'&&__host.env(k)!=null),"
      " ownKeys:(t)=>Reflect.ownKeys(t), getOwnPropertyDescriptor:(t,k)=>(k in t?Object.getOwnPropertyDescriptor(t,k):(typeof k==='string'&&__host.env(k)!=null?{value:__host.env(k),writable:true,enumerable:true,configurable:true}:undefined))}), argv:['node','chunk0.js'], argv0:'node',"
      " execPath:'/node', cwd:()=>__host.cwd(), chdir:()=>{}, exit:(c)=>{ __host.print('process.exit '+c); },"
      " on:function(){return this;}, once:function(){return this;}, off:function(){return this;},"
      " removeListener:function(){return this;}, emit:()=>false, nextTick:(f,...a)=>queueMicrotask(()=>f(...a)),"
      " hrtime:Object.assign((p)=>{const b=__host.hrtimeBig();const s=Number(b/1000000000n),ns=Number(b%1000000000n);"
      " if(p){let ds=s-p[0],dn=ns-p[1];if(dn<0){ds--;dn+=1e9;}return[ds,dn];}return[s,ns];},{bigint:()=>__host.hrtimeBig()}),"
      " stdout:{write:(s)=>{__host.print(('' + s).replace(/\\n$/,''));return true;},isTTY:false,on(){return this;},"
      " end(){},columns:80}, stderr:{write:(s)=>{__host.print(('' + s).replace(/\\n$/,''));return true;},isTTY:false,on(){return this;}},"
      " stdin:{on(){return this;},resume(){},pause(){},setEncoding(){},read:()=>null,isTTY:false},"
      " features:{}, config:{}, release:{name:'node'}, allowedNodeEnvironmentFlags:new Set(),"
      " getuid:()=>0, getgid:()=>0, umask:()=>0, memoryUsage:Object.assign(()=>({rss:0,heapTotal:0,heapUsed:0,external:0}),{rss:()=>0}),"
      " uptime:()=>__host.now_ms()/1000, setSourceMapsEnabled(){}, noDeprecation:true };"
      // axios detects Node via Object.prototype.toString.call(process) === '[object process]'.
      "try { process[Symbol.toStringTag]='process'; } catch(_){}"
      "globalThis.global = globalThis;"
      "try { delete globalThis.navigator; } catch(_) { try { Object.defineProperty(globalThis,'navigator',{value:undefined,configurable:true}); } catch(__){} }"
      "globalThis.console = { log:(...a)=>__host.print(a.map(x=>typeof x==='string'?x:JSON.stringify(x)).join(' ')),"
      " info:(...a)=>globalThis.console.log(...a), warn:(...a)=>globalThis.console.log(...a),"
      " error:(...a)=>globalThis.console.log(...a), debug:()=>{}, trace:()=>{}, dir:(o)=>globalThis.console.log(o),"
      " assert:()=>{}, group:()=>{}, groupEnd:()=>{}, table:()=>{}, time:()=>{}, timeEnd:()=>{}, count:()=>{} };"
      // QuickJS-ng has V8-style captureStackTrace/prepareStackTrace, but its CallSite lacks a few
      // methods that 'depd'/'debug' call (isEval, getEvalOrigin, getTypeName, ...). Add them.
      "(function(){ try { var o={}; var p=Error.prepareStackTrace; Error.prepareStackTrace=function(e,cs){return cs;};"
      " Error.captureStackTrace(o); var cs=o.stack; Error.prepareStackTrace=p;"
      " if (Array.isArray(cs) && cs[0]) { var P=Object.getPrototypeOf(cs[0]);"
      "  var add=function(n,f){ if(typeof P[n]!=='function') Object.defineProperty(P,n,{value:f,writable:true,configurable:true}); };"
      "  add('isEval',function(){return false;}); add('getEvalOrigin',function(){return undefined;});"
      "  add('getTypeName',function(){return null;}); add('getMethodName',function(){return this.getFunctionName?this.getFunctionName():null;});"
      "  add('getThis',function(){return undefined;}); add('isToplevel',function(){return true;});"
      "  add('isAsync',function(){return false;}); add('isPromiseAll',function(){return false;}); add('getPromiseIndex',function(){return null;});"
      "  add('getScriptNameOrSourceURL',function(){return this.getFileName();}); add('getPosition',function(){return 0;});"
      "  add('getEnclosingLineNumber',function(){return this.getLineNumber();}); add('getEnclosingColumnNumber',function(){return this.getColumnNumber();});"
      "  Object.defineProperty(P,'toString',{value:function(){ var f=this.getFunctionName&&this.getFunctionName(); var l=this.getFileName()+':'+this.getLineNumber()+':'+this.getColumnNumber(); return f?f+' ('+l+')':l; },writable:true,configurable:true});"
      " } } catch(_) {}"
      " if(Error.stackTraceLimit===undefined) Error.stackTraceLimit=10;"
      // Node prints err.stack as 'Name: message\\n    at ...'; libraries and Peacock's logger rely on it.
      " if (typeof Error.prepareStackTrace!=='function') Error.prepareStackTrace=function(e,cs){"
      "  var h=(e&&e.name)||'Error'; var m=e&&e.message; var s=m?h+': '+m:h;"
      "  for (var i=0;i<cs.length;i++){ try{ s+='\\n    at '+cs[i].toString(); }catch(_){} } return s; };"
      " })();"
      "globalThis.module = { exports:{} }; globalThis.exports = globalThis.module.exports;"
      // Node semantics: __filename is the bundle, __dirname its directory (Peacock finds resources/
      // there); the working directory (process.cwd) is the runtime data directory.
      "globalThis.__filename = __host.bundlePath(); globalThis.__dirname = __filename.replace(/\\/[^\\/]*$/, '') || '/';";
  JSValue pre = JS_Eval(g_ctx, PRE, strlen(PRE), "<pre>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(pre)) { JS_FreeValue(g_ctx, pre); eval_file(g_ctx, "<pre-failed>", "<pre>"); return -1; }
  JS_FreeValue(g_ctx, pre);

  snprintf(path, sizeof(path), "%s/node-shim.js", js_dir);
  if (eval_file(g_ctx, path, "node-shim.js")) return -1;
  snprintf(path, sizeof(path), "%s/v8sort.js", js_dir);
  if (eval_file(g_ctx, path, "v8sort.js")) return -1;
  snprintf(path, sizeof(path), "%s/node-helpers.js", js_dir);
  if (eval_file(g_ctx, path, "node-helpers.js")) return -1;
  snprintf(path, sizeof(path), "%s/vendor/buffer.js", js_dir);
  if (eval_file(g_ctx, path, "buffer.js")) return -1;
  snprintf(path, sizeof(path), "%s/node-modules.js", js_dir);
  if (eval_file(g_ctx, path, "node-modules.js")) return -1;
  // The PS5 resource package is built here from the console's own game files when missing or out
  // of date (js/ps5pkg.js), before Peacock starts serving.
  snprintf(path, sizeof(path), "%s/ps5pkg.js", js_dir);
  if (eval_file(g_ctx, path, "ps5pkg.js")) return -1;
  {
    static const char ENSURE[] = "try { if (!globalThis.__ps5pkgSkip) __ps5pkg.ensure(true); } catch (e) { __host.print('[ps5pkg] ' + (e && e.stack || e)); }";
    JSValue r = JS_Eval(g_ctx, ENSURE, sizeof(ENSURE) - 1, "<ps5pkg>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeValue(g_ctx, r);
  }
  // Peacock bundle (chunk0.js). It creates its http server; our http module captures it and calls
  // __host.registerDispatch via the bootstrap below.
  if (eval_file(g_ctx, bundle, "chunk0.js")) return -1;
  // After the bundle runs, register the dispatcher that bridges C requests into the JS server.
  static const char *POST =
      "__host.registerDispatch(function(reqJson, cb){"
      "  const s = globalThis.__httpServer;"
      "  if (!s) { cb(503, '', Buffer.from('backend not ready')); return; }"
      "  const req = JSON.parse(reqJson);"
      "  if (req.url && req.url.indexOf('dynamic_resources_ps5_release_rpkg') >= 0) { try { __ps5pkg.ensure(); } catch (e) {} }"
      "  if (req.body_b64) req.body = Buffer.from(req.body_b64, 'base64');"
      "  s._dispatch(req, function(resp){"
      "    let hb = '';"
      "    for (const k in resp.headers) { const v = resp.headers[k];"
      "      const vals = Array.isArray(v) ? v : [v];"
      "      for (const x of vals) hb += k + ': ' + String(x).replace(/[\\r\\n]/g,' ') + '\\r\\n'; }"
      "    const body = (resp.body && resp.body.length) ? resp.body : Buffer.alloc(0);"
      "    cb(resp.statusCode, hb, body);"
      "  });"
      "});";
  JSValue post = JS_Eval(g_ctx, POST, strlen(POST), "<post>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(post)) { JSValue e = JS_GetException(g_ctx); const char *m = JS_ToCString(g_ctx, e);
#ifdef QJS_HOST_STANDALONE
    fprintf(stderr, "<post> error: %s\n", m ? m : "?");
#else
    LOGE("<post> error: %s", m ? m : "?");
#endif
    if (m) JS_FreeCString(g_ctx, m); JS_FreeValue(g_ctx, e); JS_FreeValue(g_ctx, post); return -1; }
  JS_FreeValue(g_ctx, post);
  qjs_pump();
  return 0;
}

// Dispatch one HTTP request into the JS server. method/url/headers_json are C strings; body may be
// NULL. Fills *status, *out_headers_json (malloc'd), *out_body (malloc'd), *out_body_len. Returns 0.
struct qjs_response { int status; char *headers_json; uint8_t *body; size_t body_len; };

static struct qjs_response g_pending;
static int g_pending_set;

static JSValue dispatch_cb(JSContext *ctx, JSValueConst t, int argc, JSValueConst *argv) {
  int32_t status = 200;
  JS_ToInt32(ctx, &status, argv[0]);
  const char *hdrs = JS_ToCString(ctx, argv[1]);
  uint8_t *body; size_t blen = 0;
  const uint8_t *bsrc = NULL;
  if (get_bytes(ctx, argv[2], &body, &blen) == 0) bsrc = body;
  g_pending.status = status;
  g_pending.headers_json = hdrs ? strdup(hdrs) : strdup("{}");
  g_pending.body = malloc(blen ? blen : 1);
  if (bsrc && blen) memcpy(g_pending.body, bsrc, blen);
  g_pending.body_len = blen;
  g_pending_set = 1;
  if (hdrs) JS_FreeCString(ctx, hdrs);
  return JS_UNDEFINED;
}

int qjs_dispatch(const char *method, const char *url, const char *headers_json,
                 const uint8_t *body, size_t body_len, const char *remote,
                 int *status, char **out_headers_json, uint8_t **out_body, size_t *out_body_len) {
  if (JS_IsUndefined(g_dispatch)) { *status = 503; *out_headers_json = strdup("{}"); *out_body = NULL; *out_body_len = 0; return 0; }
  // Build the request JSON (body passed separately as base64 to stay binary-safe).
  JSValue reqo = JS_NewObject(g_ctx);
  JS_SetPropertyStr(g_ctx, reqo, "method", JS_NewString(g_ctx, method));
  JS_SetPropertyStr(g_ctx, reqo, "url", JS_NewString(g_ctx, url));
  JS_SetPropertyStr(g_ctx, reqo, "remoteAddress", JS_NewString(g_ctx, remote ? remote : "127.0.0.1"));
  JSValue hdrs = JS_ParseJSON(g_ctx, headers_json, strlen(headers_json), "<hdrs>");
  JS_SetPropertyStr(g_ctx, reqo, "headers", hdrs);
  if (body && body_len) {
    // base64 straight from the bytes. (A string made with JS_NewStringLen is read as UTF-8, so any
    // byte outside ASCII - a name or a curly quote in a game event - came out as a character btoa
    // refuses, and the request, then every later one with a body, went unanswered: 504.)
    static const char k64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t olen = (body_len + 2) / 3 * 4;
    char *b64s = malloc(olen + 1), *o = b64s;
    for (size_t i = 0; i < body_len; i += 3) {
      uint32_t v = (uint32_t)body[i] << 16;
      if (i + 1 < body_len) v |= (uint32_t)body[i + 1] << 8;
      if (i + 2 < body_len) v |= body[i + 2];
      *o++ = k64[v >> 18 & 63];
      *o++ = k64[v >> 12 & 63];
      *o++ = i + 1 < body_len ? k64[v >> 6 & 63] : '=';
      *o++ = i + 2 < body_len ? k64[v & 63] : '=';
    }
    *o = 0;
    JS_SetPropertyStr(g_ctx, reqo, "body_b64", JS_NewStringLen(g_ctx, b64s, olen));
    free(b64s);
  }
  JSValue reqJson = JS_JSONStringify(g_ctx, reqo, JS_UNDEFINED, JS_UNDEFINED);
  JS_FreeValue(g_ctx, reqo);

  g_pending_set = 0;
  set_deadline(60);
  JSValue cb = JS_NewCFunction(g_ctx, dispatch_cb, "cb", 3);
  JSValue args[2] = { reqJson, cb };
  JSValue r = JS_Call(g_ctx, g_dispatch, JS_UNDEFINED, 2, args);
  JS_FreeValue(g_ctx, reqJson);
  JS_FreeValue(g_ctx, cb);
  if (JS_IsException(r)) {
    JS_FreeValue(g_ctx, r);
    JSValue e = JS_GetException(g_ctx);
    const char *msg = JS_ToCString(g_ctx, e);
#ifdef QJS_HOST_STANDALONE
    fprintf(stderr, "[js] %s %s threw: %s\n", method, url, msg ? msg : "?");
#else
    LOGW("js %s %s threw: %s", method, url, msg ? msg : "?");
#endif
    if (msg) JS_FreeCString(g_ctx, msg);
    JS_FreeValue(g_ctx, e);
  } else {
    JS_FreeValue(g_ctx, r);
  }

  // Peacock responds synchronously for most routes, but some end() happens in a microtask. Pump
  // until the response arrives or a bounded number of turns pass.
  for (int i = 0; i < 100000 && !g_pending_set; i++) qjs_pump();
  set_deadline(0);

  if (!g_pending_set) { *status = 504; *out_headers_json = strdup("{}"); *out_body = NULL; *out_body_len = 0; return 0; }
  *status = g_pending.status;
  *out_headers_json = g_pending.headers_json;
  *out_body = g_pending.body;
  *out_body_len = g_pending.body_len;
  return 0;
}
