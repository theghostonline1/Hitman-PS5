// kraken.h against blocks a real encoder wrote (kraken_blocks.bin, made by tests/ps5pkg_packs.py --fixture with
// ps5-dump-forge 0.7.3), and against the same blocks damaged: those may be refused or decode to something else, but
// nothing may be read or written out of bounds. Every buffer lies against a page that can't be touched, at its end or
// at its start, so a step outside stops the test. (The address sanitizer isn't used: on macOS 27.2 with Apple clang 17
// even an empty program built with it never gets to main.)
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static unsigned block, turn;
static void outside(int sig) {
  char s[120];
  int n = snprintf(s, sizeof(s), "FAIL block %u, damaged copy %u: memory outside a buffer was touched (signal %d)\n", block, turn, sig);
  if (write(1, s, (size_t)n)) {}
  _exit(1);
}

// n bytes between two pages without access, against the one behind them, or (low) the one before.
typedef struct { uint8_t *p, *map; size_t all; } guarded;
static guarded guard(size_t n, int low) {
  size_t page = (size_t)getpagesize(), body = (n + page - 1) / page * page;
  guarded g = {NULL, mmap(NULL, body + 2 * page, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0), body + 2 * page};
  if (g.map == MAP_FAILED || (body && mprotect(g.map + page, body, PROT_READ | PROT_WRITE))) { perror("mmap"); exit(2); }
  g.p = g.map + page + (low ? 0 : body - n);
  return g;
}
static void unguard(guarded g) { munmap(g.map, g.all); }

// The decoder's own working memory too.
static guarded work;
static void *work_get(size_t n) { if (!work.p) work = guard(n, 0); return work.p; }
static void work_put(void *p) { (void)p; }
#define malloc work_get
#define free   work_put
#include "kraken.h"
#undef malloc
#undef free

static uint32_t crc(const uint8_t *p, size_t n) {
  uint32_t c = ~0u;
  while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & -(c & 1)); }
  return ~c;
}

int main(int argc, char **argv) {
  FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
  uint32_t h[5], seed = 47;
  unsigned bad = 0, damaged = 0, refused = 0, modes = 0;
  signal(SIGSEGV, outside);
  signal(SIGBUS, outside);
  while (f && fread(h, 4, 5, f) == 5) {
    uint8_t *src = malloc(h[0]);
    if (!src || fread(src, 1, h[0], f) != h[0]) return 2;
    guarded out[2] = {guard(h[3], 0), guard(h[3], 1)};
    for (int low = 0; low < 2; low++) {
      guarded in = guard(h[0], low);
      memcpy(in.p, src, h[0]);
      int rc = kraken_block(in.p, h[0], h[1], h[2], out[low].p, h[3]);
      if (rc || crc(out[low].p, h[3]) != h[4]) { printf("FAIL block %u (mode %u, %u bytes): %s\n", block, h[2], h[3], rc ? "refused" : "other bytes"); bad++; }
      unguard(in);
    }
    for (turn = 0; turn < 400; turn++, damaged++) {
      seed = seed * 1664525u + 1013904223u;
      size_t n = turn % 4 == 3 ? seed % h[0] + 1 : h[0];  // every fourth is cut short instead
      int low = turn >> 2 & 1;
      guarded hurt = guard(n, low);
      memcpy(hurt.p, src, n);
      if (n == h[0]) hurt.p[(turn % 4 == 0 ? seed >> 8 : (seed >> 8) % 64) % n] ^= (uint8_t)(1u << (seed >> 29));
      refused += kraken_block(hurt.p, n, turn % 16 == 5 ? seed % (h[0] + 2) : h[1], turn % 32 == 9 ? seed >> 27 : h[2], out[low].p, h[3]) != 0;
      unguard(hurt);
    }
    modes |= 1u << h[2];
    block++;
    free(src);
    unguard(out[0]);
    unguard(out[1]);
  }
  if (block < 5 || !(modes & 1u << 2) || !(modes & 1u << 18) || !(modes & 1u << 27)) { printf("FAIL: %u blocks, modes %x\n", block, modes); bad++; }
  printf("kraken_test: %u blocks, %u damaged ones (%u refused): %s\n", block, damaged, refused, bad ? "FAILED" : "ok");
  return bad != 0;
}
