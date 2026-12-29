// The patcher (src/patcher.c, the code the console runs) against a simulated HITMAN 3: its memory, the
// dynamic linker binding the GOT, the player's sign-in and the online flow, on a virtual clock. The stubs
// the patcher writes are really executed, so this builds for x86-64 (Rosetta on Apple silicon).
//
// What the simulated game does comes from the 01.017.000 eboot (addresses in it):
//   0x103bd2a  at the player's login the game asks sceNpGetState once and keeps the answer (1 signed out,
//              2 signed in) at user object + 0xcd + 0x20 * index; + 0x328 is its "signed in" flag
//   0xc82c08   online state 6 (PREAUTHENTICATE): not 2 -> it opens Sony's sign-in window and waits there,
//              without a request; 2 -> online id, account id, PSN auth code, then the first request (state 7)
// The times are those of the report where a USA 01.017.000 stayed on "connecting" (0.5.2, 2026-11-19).
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>

#ifndef PATCHER_C
#define PATCHER_C "../src/patcher.c"
#endif
#include PATCHER_C

#define MS 1000LL
#define GAME_PID 1401
#define BASE 0x400000L
#define USERS 0x3d2e280L        // 01.017.000: the user object
#define SIGNIN_OPEN (0x3c6b7c0L + 0x85f)

hs_config_t g_cfg;

typedef struct {
  const char *name;
  const char *title, *version;   // which row of BUILDS the game is
  int64_t     seen;              // how long the game has run when the server starts
  int64_t     lib, bind;         // libSceNpManager can be looked up by name (-1 never); the linker has bound its slots
  int64_t     init, manager;     // static init fills the domain; the online manager exists (state -5)
  int64_t     login, menu;       // the player's login; online state 1
  int64_t     connect, end;      // "connect" on the title screen; the end of the simulation
  int64_t     auth;              // the game loads libSceNpAuth itself, its four slots are bound then (0: with the others,
                                 // -1: only at the first call)
  int64_t     rebind;            // the linker writes the GOT page back with the real functions (0: no)
  int64_t     window_closed;     // the player closes the sign-in window (0: never)
  bool        real_works;        // the console's own account functions answer (activated account)
  bool        no_route;          // the first request never arrives
  bool        users_elsewhere;   // the user object isn't where 01.017.000 has it
  // expected
  bool        connects;
  const char *log, *not_log, *warn;  // text the log must have, must not have, and the app's warning
} scene_t;

static const scene_t *S;
static const build_t *B;
static uint8_t *g_mem;            // the game's image, B->span bytes
static int64_t  g_now, g_t0;      // virtual clock, the game's start
static jmp_buf  g_done;
static int      g_step;
static unsigned g_requests;
static int      g_got_writes_linking;
static bool     g_signed_in_unknown_place;
static char     g_all_log[1 << 17], g_all_warn[4096];
static bool     g_verbose;

static void *at(intptr_t va) { return g_mem + va; }
static int32_t rd32(intptr_t va) { int32_t v; memcpy(&v, at(va), 4); return v; }
static void wr32(intptr_t va, int32_t v) { memcpy(at(va), &v, 4); }
static void set_state(int s) { wr32(B->online_state, s); }

// ---------------------------------------------------------------- the console's own NP functions (no PSN)
#define SIGNED_OUT ((int)0x80550006)
static int real_online(int u, char *id) { (void)u; if (!S->real_works) return SIGNED_OUT; strcpy(id, "RealPlayer"); return 0; }
static int real_account(int u, uint64_t *id) { (void)u; if (!S->real_works) return SIGNED_OUT; *id = 4711; return 0; }
static int real_country(int u, char *cc) { (void)u; if (!S->real_works) return SIGNED_OUT; strcpy(cc, "us"); return 0; }
static int real_state(int u, int *st) { (void)u; *st = 1; return 0; }  // SCE_NP_STATE_SIGNED_OUT
static int real_fails(void) { return SIGNED_OUT; }
static void *const REAL[NHOOKS] = {real_online, real_account, real_country, real_state, real_fails, real_fails, real_fails,
                                   real_fails, real_fails, real_fails, real_fails, real_fails, real_fails, real_fails, real_fails};

// Calls import i the way the game does, through its GOT slot. The stub area is run from a copy.
static int call_np(int i, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
  static uint8_t *code;
  intptr_t to;
  memcpy(&to, at(B->got[i]), sizeof(to));
  void *fn = REAL[i];
  if (to >= BASE + B->stub_area && to < BASE + B->stub_area + PAGE) {
    if (!code) code = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(code != MAP_FAILED);
    mprotect(code, 2 * PAGE, PROT_READ | PROT_WRITE);
    memcpy(code, at(B->stub_area), STUB_AREA_LEN);
    mprotect(code, 2 * PAGE, PROT_READ | PROT_EXEC);
    fn = code + (to - BASE - B->stub_area);
  }
  return ((int (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t))fn)(a, b, c, d);
}

// ---------------------------------------------------------------- the game
static void bind_slots(int from, int to) {
  for (int i = from; i < to; i++) { intptr_t v = (intptr_t)REAL[i]; memcpy(at(B->got[i]), &v, sizeof(v)); }
}
static int64_t linked(void) { return S->auth > S->bind ? S->auth : S->bind; }  // the linker is done with the page

static bool cached_signed_in(void) {
  if (S->users_elsewhere) return g_signed_in_unknown_place;
  return *(uint8_t *)at(USERS + 0xcd + 0x20 * rd32(USERS + 0xb4)) == 2;
}

static void login(void) {
  int st = 0;
  int rc = call_np(3, 0x1c6f05cc, (uintptr_t)&st, 0, 0);
  bool in = rc == 0 && st == 2;
  if (S->users_elsewhere) { g_signed_in_unknown_place = in; return; }
  for (int i = 0; i < 8; i++) wr32(USERS + 0xc8 + 0x20 * i, i);
  wr32(USERS + 0xb4, 0);
  wr32(USERS + 0x318, 0x1c6f05cc);
  *(uint8_t *)at(USERS + 0x328) = in;
  *(uint8_t *)at(USERS + 0xcd) = in ? 2 : 1;
}

// 0xc82c08, once per frame in state 6
static void preauthenticate(int64_t t) {
  uint8_t *window = at(SIGNIN_OPEN);
  if (*window) {
    if (S->window_closed && t >= S->window_closed) *window = 0;
    return;
  }
  if (!cached_signed_in()) { *window = 1; return; }
  char     id[24] = "", code[136] = "";
  uint64_t account = 0;
  int      issuer = 0, result = -1;
  if (call_np(0, 1, (uintptr_t)id, 0, 0) || call_np(1, 1, (uintptr_t)&account, 0, 0)) { set_state(4); return; }
  int req = call_np(10, 0, 0, 0, 0);
  if (call_np(11, (uintptr_t)req, 0, (uintptr_t)code, (uintptr_t)&issuer) || call_np(12, (uintptr_t)req, (uintptr_t)&result, 0, 0) ||
      result || !code[0]) { set_state(4); return; }
  assert(!strcmp(id, S->real_works ? "RealPlayer" : "Agent47"));
  assert(!S->real_works || account == 4711);
  set_state(7);
}

static void frame(int64_t t) {
  int st = rd32(B->online_state);
  if (st == 5) set_state(6);
  else if (st == 6) preauthenticate(t);
  else if (st == 7 && !S->no_route) { g_requests++; set_state(10); }
  else if (st == 10) set_state(B->nlabels == 23 ? 38 : 40);
}

static void run_to(int64_t now) {
  static int64_t next_frame;
  int64_t t = now - g_t0;
  if (g_step == 0 && t >= S->bind) { bind_slots(0, S->auth ? 10 : 14); g_step++; }
  if (g_step == 1 && t >= S->init) {
    strcpy(at(B->domain_var), at(B->domain_def));
    if (B->res_disable) { uint64_t p = 1; memcpy(at(B->res_disable), &p, 8); wr32(B->res_disable + 0x18, 1); }
    g_step++;
  }
  if (g_step == 2 && t >= S->manager) { set_state(-5); g_step++; }
  if (g_step == 3 && t >= S->login) { login(); g_step++; }
  if (g_step == 4 && t >= S->menu) { set_state(1); g_step++; }
  if (g_step == 5 && t >= S->connect) { set_state(5); g_step++; next_frame = t; }
  static bool rebound, auth_bound;
  if (S->auth > 0 && !auth_bound && t >= S->auth) { bind_slots(10, 14); auth_bound = true; }
  if (S->rebind && !rebound && t >= S->rebind) { bind_slots(0, 14); rebound = true; }
  if (g_step == 6) for (; next_frame <= t; next_frame += 50 * MS) frame(next_frame);
}

static void pass(int64_t us) {
  g_now += us;
  if (g_now - g_t0 >= S->end) longjmp(g_done, 1);
  run_to(g_now);
}

int     sim_usleep(useconds_t us) { pass(us); return 0; }
int64_t now_micros(void) { return g_now; }

// ---------------------------------------------------------------- the console as the patcher sees it
int sysctl(int *name, unsigned n, void *old, size_t *len, const void *nw, size_t nl) {
  (void)name; (void)n; (void)nw; (void)nl;
  struct kinfo_proc k = {.ki_structsize = sizeof(k), .ki_pid = GAME_PID, .ki_comm = "eboot.bin"};
  if (old && *len >= sizeof(k)) memcpy(old, &k, sizeof(k));
  *len = sizeof(k);
  return 0;
}
int sceKernelGetAppInfo(pid_t pid, app_info_t *info) { (void)pid; snprintf(info->title_id, 10, "%s", S->title); return 0; }

static bool inside(intptr_t a, size_t n) { return a >= BASE && a + (intptr_t)n <= BASE + B->span; }
int mdbg_copyout(pid_t pid, intptr_t a, void *buf, size_t n) {
  (void)pid;
  if (!inside(a, n)) return -1;
  memcpy(buf, at(a - BASE), n);
  return 0;
}
int mdbg_copyin(pid_t pid, const void *buf, intptr_t a, size_t n) {
  (void)pid;
  if (!inside(a, n)) return -1;
  for (int i = 0; i < NHOOKS; i++)
    if (a - BASE == B->got[i] && g_now - g_t0 < linked()) g_got_writes_linking++;
  memcpy(at(a - BASE), buf, n);
  pass(1500);  // about what a write takes on the console
  return 0;
}
int kernel_proc_copyout(pid_t p, intptr_t a, void *b, size_t n) { return mdbg_copyout(p, a, b, n); }
int kernel_proc_copyin(pid_t p, const void *b, intptr_t a, size_t n) { return mdbg_copyin(p, b, a, n); }
int kernel_get_vmem_protection(pid_t p, intptr_t a, size_t n) { (void)p; (void)a; (void)n; return PROT_READ; }
int kernel_mprotect(pid_t p, intptr_t a, size_t n, int prot) { (void)p; (void)a; (void)n; (void)prot; return 0; }
intptr_t kernel_dynlib_mapbase_addr(pid_t p, uint32_t h) { (void)p; (void)h; return BASE; }
int kernel_dynlib_handle(pid_t p, const char *n, uint32_t *h) {
  (void)p; (void)n;
  if (S->lib < 0 || g_now - g_t0 < S->lib) return -1;
  *h = 7;
  return 0;
}
intptr_t kernel_dynlib_dlsym(pid_t p, uint32_t h, const char *sym) {
  (void)p; (void)h;
  for (int i = 0; i < 3; i++) if (!strcmp(sym, g_hooks[i].name)) return (intptr_t)REAL[i];
  return 0;
}
int sceUserServiceInitialize(void *p) { (void)p; return 0; }
int sceUserServiceGetForegroundUser(int *u) { *u = 1; return 0; }
int sceUserServiceGetUserName(int u, char *n, size_t s) { (void)u; if (s) n[0] = 0; return 0; }

// ---------------------------------------------------------------- the rest of the server
static void add(char *dst, size_t n, const char *s) { size_t l = strlen(dst); if (l + strlen(s) + 2 < n) sprintf(dst + l, "%s\n", s); }
void log_msg(int level, const char *fmt, ...) {
  char m[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m, sizeof(m), fmt, ap);
  va_end(ap);
  if (g_verbose && level > LOG_DEBUG) printf("  %7.3f %s\n", (double)(g_now - g_t0) / 1e6, m);
  add(g_all_log, sizeof(g_all_log), m);
  // Every line has to fit the app's log (diag.c, LINE_LEN 360 with the time and level).
  if (level > LOG_DEBUG && strlen(m) > 325) { printf("line too long for the app (%zu): %s\n", strlen(m), m); _exit(3); }
}
void notify(const char *fmt, ...) { (void)fmt; }
void diag_phase(const char *fmt, ...) { (void)fmt; }
void diag_site(const char *n, const char *fmt, ...) { (void)n; (void)fmt; }
void diag_sites_clear(void) {}
void diag_warn(const char *fmt, ...) {
  char m[2048];
  va_list ap;
  va_start(ap, fmt);
  int len = vsnprintf(m, sizeof(m), fmt, ap);
  va_end(ap);
  if (len >= 240) { printf("warning too long for the app (%d): %s\n", len, m); _exit(3); }
  if (g_verbose) printf("  warning in the app: %s\n", m);
  add(g_all_warn, sizeof(g_all_warn), m);
}
void diag_set(const char *k, const char *fmt, ...) { (void)k; (void)fmt; }
void diag_game(pid_t pid, const char *t) { (void)pid; (void)t; }
bool proxy_last_psn_identity(char a[24], char o[17]) { (void)a; (void)o; return false; }
unsigned http_game_requests(void) { return g_requests; }

// ---------------------------------------------------------------- scenes
#define USA "PPSA16388", "01.017.000 USA"
#define EU17 "PPSA16387", "01.017.000"
#define EU41 "PPSA16387", "01.041.000"
#define TIMES 467 * MS, 750 * MS, 1200 * MS, 1650 * MS, 21700 * MS, 45000 * MS  // init .. end, as in the report

static const scene_t SCENES[] = {
    {"USA start of the report: the library is found late", USA, 0, 380 * MS, 300 * MS, TIMES, .connects = true,
     .not_log = "asked this server for nothing"},
    {"the library is found before the linker has bound the slots", USA, 0, 0, 300 * MS, TIMES, .connects = true},
    {"the library is never found by name", USA, 0, -1, 300 * MS, TIMES, .connects = true},
    {"never found by name, activated account: the game keeps it", USA, 0, -1, 300 * MS, TIMES, .real_works = true, .connects = true},
    {"EU 01.017.000, activated account", EU17, 0, 380 * MS, 300 * MS, TIMES, .real_works = true, .connects = true},
    {"the server starts after the player's login", USA, 9000 * MS, 5 * MS, 300 * MS, TIMES, .connects = true, .log = "signed out"},
    {"the server starts with the sign-in window already open", EU17, 25000 * MS, 5 * MS, 300 * MS, TIMES,
     .window_closed = 33000 * MS, .connects = true, .log = "signed out"},
    {"the linker writes the page back after the hooks", USA, 0, 5 * MS, 300 * MS, TIMES, .rebind = 700 * MS, .connects = true},
    {"01.041.000: the library is found late", EU41, 0, 380 * MS, 300 * MS, TIMES, .users_elsewhere = true, .connects = true},
    {"01.041.000: never found by name", EU41, 0, -1, 300 * MS, TIMES, .users_elsewhere = true, .connects = true},
    {"01.041.000, the server starts after the login: the log says why nothing comes", EU41, 9000 * MS, 5 * MS, 300 * MS, TIMES,
     .users_elsewhere = true, .connects = false, .log = "asked this server for nothing", .warn = "start the server first"},
    {"01.041.000: the game loads libSceNpAuth after its static init", EU41, 0, 5 * MS, 300 * MS, TIMES, .auth = 600 * MS,
     .users_elsewhere = true, .connects = true, .not_log = "not bound yet"},
    {"USA: libSceNpAuth comes just before the online manager", USA, 0, 5 * MS, 300 * MS, TIMES, .auth = 740 * MS, .connects = true,
     .not_log = "signed out"},
    {"libSceNpAuth is only bound at its first call", USA, 0, 5 * MS, 300 * MS, TIMES, .auth = -1, .connects = true,
     .log = "not bound yet", .not_log = "signed out"},
    {"the first request never arrives: the log says so", USA, 0, 380 * MS, 300 * MS, TIMES, .no_route = true, .connects = false,
     .log = "asked this server for nothing", .warn = "online state 7"},
};

static int play(const scene_t *s) {
  S = s;
  for (size_t i = 0; i < NBUILDS; i++) if (!strcmp(BUILDS[i].version, s->version)) B = &BUILDS[i];
  assert(B);
  g_mem = mmap(NULL, (size_t)B->span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(g_mem != MAP_FAILED);
  strcpy(at(B->scheme), "https://{0}");
  strcpy(at(B->auth_host), "https://auth.hitman.io");
  strcpy(at(B->domain_def), "config.hitman.io");
  for (int i = 0; i < NHOOKS; i++) { intptr_t lazy = BASE + B->stub_area - 0x2e8a + 16 * i; memcpy(at(B->got[i]), &lazy, sizeof(lazy)); }
  snprintf(g_cfg.title_id, sizeof(g_cfg.title_id), "PPSA16387,PPSA16388,PPSA02124");
  snprintf(g_cfg.patch_domain, sizeof(g_cfg.patch_domain), "127.0.0.1:8000");
  snprintf(g_cfg.psn_country, sizeof(g_cfg.psn_country), "gb");
  g_cfg.port = 8000;
  g_cfg.psn_bypass = true;
  g_now = 1000000 * 1000000LL;
  g_t0 = g_now;
  if (!setjmp(g_done)) {
    while (g_now - g_t0 < s->seen) pass(1 * MS);
    patcher_main(NULL);
  }
  int state = rd32(B->online_state), bad = 0;
  bool connected = g_requests > 0 && state >= 38;
#define FAIL(...) do { printf("    " __VA_ARGS__); printf("\n"); bad++; } while (0)
  if (connected != s->connects)
    FAIL("%s: online state %d, %u requests, sign-in window %s", connected ? "connected" : "did not connect", state, g_requests,
         *(uint8_t *)at(SIGNIN_OPEN) ? "open" : "not open");
  if (g_got_writes_linking) FAIL("%d GOT writes while the linker was still working on that page", g_got_writes_linking);
  if (s->log && !strstr(g_all_log, s->log)) FAIL("the log doesn't say \"%s\"", s->log);
  if (s->not_log && strstr(g_all_log, s->not_log)) FAIL("the log says \"%s\"", s->not_log);
  if (s->connects && strstr(g_all_log, "asked this server for nothing") && !s->window_closed) FAIL("a stall was reported for a start that connects");
  if (s->warn && !strstr(g_all_warn, s->warn)) FAIL("no warning in the app with \"%s\"", s->warn);
  return bad;
}

int main(int argc, char **argv) {
  g_verbose = argc > 1;
  int failed = 0;
  for (size_t i = 0; i < sizeof(SCENES) / sizeof(SCENES[0]); i++) {
    if (argc > 1 && atoi(argv[1]) != (int)i + 1 && strcmp(argv[1], "-v")) continue;
    fflush(stdout);
    pid_t p = fork();  // the patcher keeps its state in statics: every scene gets a fresh one
    if (!p) { int bad = play(&SCENES[i]); printf("%s %zu %s\n", bad ? "FAIL" : "ok  ", i + 1, SCENES[i].name); fflush(stdout); _exit(bad ? 1 : 0); }
    int st = 0;
    waitpid(p, &st, 0);
    if (st) { if (!WIFEXITED(st)) printf("FAIL %zu %s: signal %d\n", i + 1, SCENES[i].name, WTERMSIG(st)); failed++; }
  }
  printf("patcher_test: %s\n", failed ? "FAILED" : "ok");
  return failed ? 1 : 0;
}
