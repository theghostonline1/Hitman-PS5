// SPDX-License-Identifier: GPL-3.0-or-later
// Decoder for the Kraken blocks of a PS5 package's inner image, for games run from their .pkg (ps5pkg.js).
// A plain C port of the decoder in ps5-dump-forge and kraken-mount by quer3q (crates/kraken-mount-pkg/src/decoder,
// https://github.com/quer3q/kraken-mount, GPL-3.0-or-later), made for hitman-ps5 on 2026-12-30.
//
// A block is at most 256 KiB, in two halves of at most 128 KiB. Each half is raw bytes, one Huffman-coded array, or an
// LZ body: literals, commands, offset codes and lengths as arrays, then two bit streams (offsets, long lengths), each
// read from both ends towards the middle. Every read and write is checked: the data comes from a file.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define KR_HALF  0x20000u
#define KR_BLOCK 0x40000u
#define KR_BITS  11  // longest Huffman code

// Bits from the top, forward from start or backward from end; zeros past the range.
typedef struct { const uint8_t *s; size_t start, end, left, fed; int back; uint64_t acc; unsigned n; } kr_msb;

static kr_msb kr_open(const uint8_t *s, size_t start, size_t end, int back) {
  kr_msb r = {s, start, end, end - start, 0, back, 0, 0};
  return r;
}
static void kr_refill(kr_msb *r) {
  while (r->n <= 56) {
    uint8_t b = 0;
    if (r->left) {
      b = r->back ? r->s[r->start + r->left - 1] : r->s[r->end - r->left];
      r->left--;
    }
    r->acc |= (uint64_t)b << (56 - r->n);
    r->n += 8;
    r->fed += 8;
  }
}
static unsigned kr_zeros(kr_msb *r) { kr_refill(r); return r->acc ? (unsigned)__builtin_clzll(r->acc) : 64; }
static uint32_t kr_get(kr_msb *r, unsigned bits) {  // at most 32
  if (!bits) return 0;
  kr_refill(r);
  uint32_t v = (uint32_t)(r->acc >> (64 - bits));
  r->acc <<= bits;
  r->n -= bits;
  return v;
}
// Where the reader has got to; two readers of one stream have to end at the same byte.
static long kr_seam(const kr_msb *r) {
  long used = (long)((r->fed - r->n + 7) / 8);
  return r->back ? (long)r->end - used : (long)r->start + used;
}

// ---- Huffman arrays

// Bits from the bottom, forward or backward; pad counts the zero bytes past the range.
typedef struct { const uint8_t *s; size_t len, at, pad; int back; uint64_t acc; unsigned n; } kr_lsb;

static uint8_t kr_symbol(kr_lsb *r, const uint16_t *lut, unsigned mask) {
  while (r->n < KR_BITS) {
    uint8_t b = 0;
    if (r->at < r->len) { b = r->back ? r->s[r->len - 1 - r->at] : r->s[r->at]; r->at++; }
    else r->pad++;
    r->acc |= (uint64_t)b << r->n;
    r->n += 8;
  }
  uint16_t e = lut[r->acc & mask];
  r->acc >>= e & 0xff;
  r->n -= e & 0xff;
  return (uint8_t)(e >> 8);
}
static size_t kr_used(const kr_lsb *r) { return (8 * (r->at + r->pad) - r->n + 7) / 8; }

static int kr_gamma(kr_msb *r) {  // -1: not a run
  unsigned z = kr_zeros(r);
  return z > 7 ? -1 : (int)kr_get(r, 2 * (z + 1)) - 1;
}

static int kr_huffman(const uint8_t *src, size_t n, uint8_t *out, size_t len) {
  kr_msb   r = kr_open(src, 0, n, 0);
  uint8_t  sym[256], bits[256];
  unsigned count = 0, longest = 0;
  if (kr_get(&r, 1)) return -1;
  if (kr_get(&r, 1)) {
    unsigned fb = kr_get(&r, 2), limit = 20u >> fb;
    int      skip = (int)kr_get(&r, 1), s = 0, avg = 32;
    while (s != 256) {
      if (!skip) {
        int run = kr_gamma(&r);
        if (run < 0) return -1;
        if ((s += run) >= 256) break;
      }
      skip = 0;
      int run = kr_gamma(&r);
      if (run < 0 || s + run > 256) return -1;
      while (run--) {
        unsigned z = kr_zeros(&r);
        if (z > limit) return -1;
        kr_get(&r, z + 1);
        int v = (int)(z << fb | kr_get(&r, fb));
        int l = (-(v & 1) ^ (v >> 1)) + ((avg + 2) >> 2);
        if (l < 1 || l > KR_BITS) return -1;
        avg = l + ((3 * avg + 2) >> 2);
        sym[count] = (uint8_t)s++;
        bits[count++] = (uint8_t)l;
      }
    }
    if (s != 256 || count < 2) return -1;
  } else {
    count = kr_get(&r, 8);
    if (!count) return -1;
    if (count == 1) {
      uint8_t s = (uint8_t)kr_get(&r, 8);
      if (kr_seam(&r) != (long)n) return -1;
      memset(out, s, len);
      return 0;
    }
    unsigned cb = kr_get(&r, 3);
    if (cb > 4) return -1;
    for (unsigned i = 0; i < count; i++) {
      sym[i] = (uint8_t)kr_get(&r, 8);
      unsigned l = kr_get(&r, cb) + 1;
      if (l > KR_BITS) return -1;
      bits[i] = (uint8_t)l;
    }
  }
  for (unsigned i = 0; i < count; i++) if (bits[i] > longest) longest = bits[i];

  // Canonical codes, shortest first, in table order; the table is indexed by the code's bits in reading order.
  uint16_t lut[1 << KR_BITS];
  unsigned size = 1u << longest, slot = 0;
  for (unsigned l = 1; l <= longest; l++)
    for (unsigned i = 0; i < count; i++) {
      if (bits[i] != l) continue;
      if (slot + (size >> l) > size) return -1;
      unsigned base = 0;
      for (unsigned b = 0; b < longest; b++) base |= (slot >> b & 1) << (longest - 1 - b);
      for (unsigned j = base; j < size; j += 1u << l) lut[j] = (uint16_t)(l | sym[i] << 8);
      slot += size >> l;
    }
  if (slot != size) return -1;

  // Three streams, symbol i from stream i % 3: A | C forward, B backward from the end.
  long at = kr_seam(&r);
  if (at < 0 || (size_t)at + 3 > n) return -1;
  size_t split = src[at] | (size_t)src[at + 1] << 8, body = (size_t)at + 2;
  if (body + split > n) return -1;
  size_t rest = n - body - split;
  kr_lsb a = {src + body, split, 0, 0, 0, 0, 0}, b = {src + body + split, rest, 0, 0, 1, 0, 0}, c = {src + body + split, rest, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < len; i++) out[i] = kr_symbol(i % 3 == 0 ? &a : i % 3 == 1 ? &b : &c, lut, size - 1);
  return kr_used(&a) == split && kr_used(&b) + kr_used(&c) == rest ? 0 : -1;
}

// ---- arrays: raw (used where they are) or Huffman (decoded into buf)
typedef struct { const uint8_t *p; size_t n; } kr_array;

// Reads the array at *at (moved past it) of at most max bytes.
static int kr_read_array(const uint8_t *s, size_t *at, size_t end, size_t max, uint8_t *buf, kr_array *out) {
  size_t p = *at;
  if (end < p + 3) {  // the short raw form needs two bytes only
    if (end < p + 2 || s[p] < 0x80 || (s[p] >> 4 & 7) != 0) return -1;
  }
  unsigned b0 = s[p], type = b0 >> 4 & 7;
  if (type == 0) {
    size_t n, h;
    if (b0 >= 0x80) { n = (b0 << 8 | s[p + 1]) & 0xfff; h = 2; }
    else { n = (size_t)b0 << 16 | (size_t)s[p + 1] << 8 | s[p + 2]; h = 3; if (n > 0x3ffff) return -1; }
    if (n > max || n > end - p - h) return -1;
    out->p = s + p + h;
    out->n = n;
    *at = p + h + n;
    return 0;
  }
  if (type != 2) return -1;
  size_t from, to, h;
  if (b0 >= 0x80) {
    size_t v = (size_t)b0 << 16 | (size_t)s[p + 1] << 8 | s[p + 2];
    from = v & 0x3ff; to = from + (v >> 10 & 0x3ff) + 1; h = 3;
  } else {
    if (end < p + 5) return -1;
    size_t v = (size_t)s[p + 1] << 24 | (size_t)s[p + 2] << 16 | (size_t)s[p + 3] << 8 | s[p + 4];
    from = v & 0x3ffff; to = ((v >> 18 | (size_t)b0 << 14) & 0x3ffff) + 1; h = 5;
  }
  if (from >= to || to > max || from > end - p - h) return -1;
  if (kr_huffman(s + p + h, from, buf, to)) return -1;
  out->p = buf;
  out->n = to;
  *at = p + h + from;
  return 0;
}

// ---- LZ
typedef struct { uint8_t lits[KR_HALF], cmds[KR_HALF], offs[KR_HALF], lens[KR_HALF / 4]; } kr_scratch;

// A length byte, 255 going on in the length streams (the k-th of those from stream k % 2); -1 when there is none.
typedef struct { kr_array a; size_t k; unsigned esc; kr_msb s[2]; } kr_lengths;
static long kr_length(kr_lengths *l) {
  if (l->k >= l->a.n) return -1;
  uint8_t v = l->a.p[l->k++];
  if (v != 255) return v;
  kr_msb  *r = &l->s[l->esc++ & 1];
  unsigned z = kr_zeros(r);
  if (z > 12) return -1;
  kr_get(r, z);
  return 255 + (long)kr_get(r, z + 7) - 64;
}

// out[at..at + len] from src; out[0..at] is what a match may reach back to.
static int kr_lz(const uint8_t *src, size_t n, uint8_t *out, size_t at, size_t len, int delta, kr_scratch *w) {
  size_t p = 0, dst = at, end = at + len;
  if (at == 0) {
    if (n < 8 || len < 8) return -1;
    memcpy(out, src, 8);
    p = dst = 8;
  }
  if (n < p + 13 || (src[p] & 0xc0) != 0x80) return -1;
  size_t excess = src[p++] & 0x3f;
  if (excess > 0x1f) excess += src[p++] * (size_t)0x20;
  if (excess > n - p) return -1;
  size_t   stop = n - excess;
  kr_array lits, cmds, codes;
  kr_lengths lens = {{0, 0}, 0, 0, {kr_open(src, stop, n, 0), kr_open(src, stop, n, 1)}};
  if (kr_read_array(src, &p, stop, len, w->lits, &lits) || kr_read_array(src, &p, stop, len, w->cmds, &cmds) || p >= stop) return -1;
  int scaled = src[p] == 0x80;
  p += (size_t)scaled;
  if (kr_read_array(src, &p, stop, cmds.n, w->offs, &codes) || kr_read_array(src, &p, stop, len / 4, w->lens, &lens.a)) return -1;
  kr_msb off[2] = {kr_open(src, p, stop, 0), kr_open(src, p, stop, 1)};

  size_t lit = 0, code = 0, recent[3] = {8, 8, 8};
  for (size_t i = 0; i < cmds.n; i++) {
    uint8_t f = cmds.p[i];
    size_t  run = f & 3, match = (f >> 2 & 15) + 2, dist;
    long    more;
    if (run == 3) {
      if ((more = kr_length(&lens)) < 0) return -1;
      run += (size_t)more;
    }
    if (run > lits.n - lit || run > end - dst) return -1;
    for (size_t k = 0; k < run; k++, dst++) out[dst] = (uint8_t)(lits.p[lit++] + (delta ? out[dst - recent[0]] : 0));
    unsigned kind = f >> 6;
    if (kind == 3) {
      if (code >= codes.n) return -1;
      uint8_t c = codes.p[code];
      kr_msb *r = &off[code++ & 1];
      if (scaled) {
        unsigned nb = c >> 3;
        if (nb > 26) return -1;
        dist = ((size_t)(8 + (c & 7)) << nb | kr_get(r, nb)) - 8;
      } else {
        if (c >= 0xf0) return -1;
        unsigned nb = (c >> 4) + 4u;
        dist = (((size_t)1 << nb | kr_get(r, nb)) << 4) + (c & 15) - 248;
      }
    } else {
      dist = recent[kind];
    }
    if (kind >= 2) recent[2] = recent[1];
    if (kind >= 1) recent[1] = recent[0];
    recent[0] = dist;
    if (match == 17) {
      if ((more = kr_length(&lens)) < 0) return -1;
      match += (size_t)more;
    }
    if (dist < 8 || dist > dst || match > end - dst) return -1;
    for (size_t k = 0; k < match; k++, dst++) out[dst] = out[dst - dist];
  }
  if (lits.n - lit != end - dst) return -1;
  for (; dst < end; dst++) out[dst] = (uint8_t)(lits.p[lit++] + (delta ? out[dst - recent[0]] : 0));
  return code == codes.n && lens.k == lens.a.n && kr_seam(&off[0]) == kr_seam(&off[1]) && kr_seam(&lens.s[0]) == kr_seam(&lens.s[1]) ? 0 : -1;
}

static int kr_half(const uint8_t *src, size_t n, uint8_t *out, size_t at, size_t len, int lz, int delta, kr_scratch *w) {
  if (lz) return kr_lz(src, n, out, at, len, delta, w);
  if (n == len) { memcpy(out + at, src, n); return 0; }
  kr_array a;
  size_t   p = 0;
  if (kr_read_array(src, &p, n, len, w->lits, &a) || p != n || a.n != len) return -1;
  memcpy(out + at, a.p, len);
  return 0;
}

// One block into exactly len bytes; 0 when it decodes. even_len: the stored bytes of the first half. mode, per half:
// bits 0 and 3 literals are deltas, bits 1 and 4 the half is LZ.
static int kraken_block(const uint8_t *src, size_t n, size_t even_len, unsigned mode, uint8_t *out, size_t len) {
  if (!n || !len || len > KR_BLOCK || even_len > n) return -1;
  kr_scratch *w = malloc(sizeof(*w));
  if (!w) return -1;
  size_t first = len < KR_HALF ? len : KR_HALF;
  int    bad = kr_half(src, even_len, out, 0, first, mode >> 1 & 1, mode & 1, w);
  if (!bad && len > KR_HALF) bad = kr_half(src + even_len, n - even_len, out, KR_HALF, len - KR_HALF, mode >> 4 & 1, mode >> 3 & 1, w);
  else if (!bad && even_len != n) bad = -1;
  free(w);
  return bad;
}
