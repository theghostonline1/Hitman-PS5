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
//
// The linker is the kernel's. For every library it opens the game's read-only data, writes the slots that library
// binds and closes it again. When the page is closed under it, its write fails and it ends the process; two
// reports of 0.5.2 crashed at the start, and the kernel log of one (USA, 2026-11-23) has these lines:
//   [rtld] <212> ERROR reloc_jmpslot:6569: copyout() failed. where=0x2964470
//   [rtld] <212> ERROR relocate_one_object:4543: C: relocation error #2 (eboot.bin)
//   # exception: 0xa0020104 (PRX_PROCESS_STARTUP_FAILURE)
// With EBOOT=<a decrypted eboot.bin of 01.043.000> the scenes of that build run on the real file: its strings,
// import slots and padding instead of stand-ins.
#include <assert.h>
#include <dirent.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// The add-ons of other titles, which the patcher looks up under /user/addcont.
static DIR *sim_opendir(const char *path);
static int  sim_stat(const char *path, struct stat *st);
#define opendir sim_opendir
#define stat(p, s) sim_stat(p, s)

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
  int64_t     libs_until;        // the start loads one library after another until then (0: until just before init)
  int64_t     game_libs[4];      // libraries the game loads itself later on
  bool        unbound;           // the slots are bound at "rebind" only, not at the start
  bool        addons;            // add-ons are installed for another HITMAN title; the game asks for its list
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
static int      g_writes_early;   // writes to the read-only data before the linker had been quiet, game still starting
static int64_t  g_linker_at;      // the linker's last step
static int      g_prot = PROT_READ;  // the protection of the game's read-only data (strings, import slots), one map entry
static char     g_death[160];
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
// Its own list: one add-on with an activated account, an error without.
static int real_list(unsigned label, uint8_t *list, uint32_t n, uint32_t *hit) {
  (void)label;
  if (!S->real_works) return SIGNED_OUT;
  if (list && n) { memset(list, 0, ENT_ENTRY); strcpy((char *)list, "H1LEGACYSTANDARD"); list[20] = 3; list[24] = 4; }
  *hit = 1;
  return 0;
}
static void *const REAL[NHOOKS] = {real_online, real_account, real_country, real_state, real_fails, real_fails, real_fails,
                                   real_fails, real_fails, real_fails, real_fails, real_fails, real_fails, real_fails, real_list};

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
    // The add-on stub holds the address of its table in the game, which is elsewhere here.
    uint64_t table = (uint64_t)(BASE + B->ent_table), here = (uint64_t)(uintptr_t)at(B->ent_table);
    for (size_t o = 0; o + 8 <= STUB_AREA_LEN; o++) if (!memcmp(code + o, &table, 8)) memcpy(code + o, &here, 8);
    mprotect(code, 2 * PAGE, PROT_READ | PROT_EXEC);
    fn = code + (to - BASE - B->stub_area);
  }
  return ((int (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t))fn)(a, b, c, d);
}

// ---------------------------------------------------------------- the game
static void bind_slots(int from, int to) {
  for (int i = from; i < to; i++) { intptr_t v = (intptr_t)REAL[i]; memcpy(at(B->got[i]), &v, sizeof(v)); }
}
// One library: open, a write every 0.25 ms, close. "at" is where in the page the slots it binds are.
#define LIB_US 2000LL
#define LIB_STEPS (LIB_US / 250)
static intptr_t import_page(void) { return B->got[0] & ~(intptr_t)(PAGE - 1); }
static void link_step(int lib, int step, int64_t t) {
  g_linker_at = g_t0 + t;
  if (step == 0) { g_prot = PROT_READ | PROT_WRITE; return; }
  if (step == LIB_STEPS) { g_prot = PROT_READ; return; }
  intptr_t slot = import_page() + 0x20 + 8 * ((lib * 7 + step) % 160);
  if (!(g_prot & PROT_WRITE)) {
    snprintf(g_death, sizeof(g_death), "reloc_jmpslot: copyout() failed. where=0x%lx, %.2f ms after the start", (long)(BASE + slot), (double)t / 1e3);
    longjmp(g_done, 2);
  }
  uint64_t v = 0x800000000ULL + (uint64_t)lib * 0x10000 + (uint64_t)step;
  memcpy(at(slot), &v, sizeof(v));
}
static int64_t g_phase;  // shifts the linker against the patcher (the sweep in main)
static int lib_start(int lib, int64_t *start) {  // 0 when there is no such library
  int64_t until = S->libs_until ? S->libs_until : S->init - 5 * MS;
  int     n = (int)(until / (3 * MS));
  if (lib < n) { *start = lib * 3 * MS + g_phase; return 1; }
  lib -= n;
  for (int i = 0; i < 4; i++)
    if (S->game_libs[i] && lib-- == 0) { *start = S->game_libs[i] + g_phase; return 1; }
  return 0;
}
static void link_to(int64_t t) {
  static int lib, step;
  int64_t start;
  while (lib_start(lib, &start) && start + step * 250 <= t) {
    link_step(lib, step, start + step * 250);
    if (++step > LIB_STEPS) { step = 0; lib++; }
  }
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

// ---------------------------------------------------------------- the add-ons
static char g_addcont[64];
static const char *const ADDONS[] = {"000000000000EG05", "00000H3ELUSIVE11", "00000H3ELUSIVE99"};  // the last: not in the game
static const char *addcont_path(const char *path, char *out, size_t n) {
  snprintf(out, n, "%s%s", g_addcont[0] ? g_addcont : "/nowhere", path);
  return out;
}
#undef opendir
#undef stat
static DIR *sim_opendir(const char *path) { char p[256]; return opendir(addcont_path(path, p, sizeof(p))); }
static int  sim_stat(const char *path, struct stat *st) { char p[256]; return stat(addcont_path(path, p, sizeof(p)), st); }
static void addons_install(bool install) {
  char p[256];
  if (install) { strcpy(g_addcont, "/tmp/hs-addcont-XXXXXX"); assert(mkdtemp(g_addcont)); }
  const char *const DIRS[] = {"/user", "/user/addcont", "/user/addcont/PPSA01768"};
  for (int i = 0; i < 3 && install; i++) assert(!mkdir(addcont_path(DIRS[i], p, sizeof(p)), 0700));
  for (size_t i = 0; i < sizeof(ADDONS) / sizeof(ADDONS[0]); i++) {
    char dir[96], pkg[112];
    snprintf(dir, sizeof(dir), "/user/addcont/PPSA01768/%s", ADDONS[i]);
    snprintf(pkg, sizeof(pkg), "%s/ac.pkg", dir);
    if (install) { assert(!mkdir(addcont_path(dir, p, sizeof(p)), 0700)); fclose(fopen(addcont_path(pkg, p, sizeof(p)), "w")); }
    else { unlink(addcont_path(pkg, p, sizeof(p))); rmdir(addcont_path(dir, p, sizeof(p))); }
  }
  for (int i = 2; i >= 0 && !install; i--) rmdir(addcont_path(DIRS[i], p, sizeof(p)));
  if (!install) rmdir(g_addcont);
}
// The game asks twice, for the number and then for the entries.
static char g_listed[256];
static void ask_addons(void) {
  uint32_t n = 0, got = 0;
  uint8_t  list[8][ENT_ENTRY];
  memset(list, 0, sizeof(list));
  if (call_np(14, 0, 0, 0, (uintptr_t)&n) || n > 8) { snprintf(g_listed, sizeof(g_listed), "the first call failed (%u)", n); return; }
  if (call_np(14, 0, (uintptr_t)list, n, (uintptr_t)&got) || got != n) { snprintf(g_listed, sizeof(g_listed), "the second call failed (%u, %u)", n, got); return; }
  g_listed[0] = 0;
  for (uint32_t i = 0; i < n; i++) snprintf(g_listed + strlen(g_listed), sizeof(g_listed) - strlen(g_listed), "%s%.16s", i ? " " : "", list[i]);
}

static void frame(int64_t t) {
  int st = rd32(B->online_state);
  if (st == 5) set_state(6);
  else if (st == 6) preauthenticate(t);
  else if (st == 7 && !S->no_route) { g_requests++; set_state(10); }
  else if (st == 10 && S->addons && !g_listed[0]) ask_addons();
  else if (st == 10) set_state(B->nlabels == 23 ? 38 : 40);
}

static void run_to(int64_t now) {
  static int64_t next_frame;
  int64_t t = now - g_t0;
  link_to(t);
  if (g_step == 0 && t >= S->bind) {
    if (!S->unbound) bind_slots(0, S->auth ? 10 : 14);
    if (S->addons && !S->unbound) bind_slots(14, 15);
    g_step++;
  }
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
  if (S->rebind && !rebound && t >= S->rebind) { bind_slots(0, S->addons ? 15 : 14); rebound = true; }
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

// The strings and the import slots: the pages between the code and the variables.
static bool read_only(intptr_t va) {
  return va >= ((B->stub_area + PAGE) & ~(intptr_t)(PAGE - 1)) && va < ((B->ent_table + PAGE) & ~(intptr_t)(PAGE - 1));
}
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
  pass(300);
  if (read_only(a - BASE)) {
    if (!(g_prot & PROT_WRITE)) return -1;
    if (rd32(B->online_state) == 0 && g_now - g_linker_at < 90 * MS) g_writes_early++;
  }
  for (int i = 0; i < NHOOKS; i++)
    if (a - BASE == B->got[i] && g_now - g_t0 < linked()) g_got_writes_linking++;
  memcpy(at(a - BASE), buf, n);
  pass(300);  // with the calls around it about the 1.5 ms a write takes on the console
  return 0;
}
int kernel_proc_copyout(pid_t p, intptr_t a, void *b, size_t n) { return mdbg_copyout(p, a, b, n); }
int kernel_proc_copyin(pid_t p, const void *b, intptr_t a, size_t n) { return mdbg_copyin(p, b, a, n); }
// Both walk the kernel's list of mappings from outside, without its lock: anything can happen in between.
int kernel_get_vmem_protection(pid_t p, intptr_t a, size_t n) {
  (void)p; (void)n;
  pass(200);
  return read_only(a - BASE) ? g_prot : PROT_READ | PROT_WRITE;
}
int kernel_mprotect(pid_t p, intptr_t a, size_t n, int prot) {
  (void)p; (void)n;
  pass(200);
  if (read_only(a - BASE)) g_prot = prot;
  return 0;
}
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
#define EU41B "PPSA16387", "01.041.000 backport"
#define LATE_LOGIN 467 * MS, 750 * MS, 12000 * MS, 13000 * MS, 21700 * MS, 45000 * MS
#define EU43 "PPSA16387", "01.043.000"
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
    {"01.043.000: the library is found late", EU43, 0, 380 * MS, 300 * MS, TIMES, .users_elsewhere = true, .connects = true},
    {"01.043.000, activated account, add-ons of another title", EU43, 0, 5 * MS, 300 * MS, TIMES, .users_elsewhere = true, .addons = true,
     .real_works = true, .connects = true, .log = "2 add-on(s) from other titles"},
    {"01.043.000: never found by name, slots bound late, add-ons of another title", EU43, 0, -1, 4000 * MS, 467 * MS, 750 * MS, 6000 * MS,
     7000 * MS, 21700 * MS, 45000 * MS, .libs_until = 4100 * MS, .users_elsewhere = true, .addons = true, .connects = true, .log = "2 add-on(s) from other titles"},
    {"01.043.000: the same, activated account", EU43, 0, -1, 4000 * MS, 467 * MS, 750 * MS, 6000 * MS, 7000 * MS, 21700 * MS, 45000 * MS,
     .libs_until = 4100 * MS, .users_elsewhere = true, .addons = true, .real_works = true, .connects = true, .log = "2 add-on(s) from other titles"},
    {"01.043.000: the real account functions turn up after the stubs", EU43, 0, -1, 300 * MS, LATE_LOGIN, .unbound = true, .rebind = 15000 * MS,
     .users_elsewhere = true, .addons = true, .real_works = true, .connects = true, .log = "taken from its GOT slot"},
    {"01.043.000: the same, and they fail: the fallback identity", EU43, 0, -1, 300 * MS, LATE_LOGIN, .unbound = true, .rebind = 15000 * MS,
     .users_elsewhere = true, .addons = true, .connects = true, .log = "taken from its GOT slot"},
    {"01.041.000: the real account functions turn up after the stubs", EU41, 0, -1, 300 * MS, LATE_LOGIN, .unbound = true, .rebind = 15000 * MS,
     .users_elsewhere = true, .real_works = true, .connects = true, .log = "taken from its GOT slot"},
    {"01.041.000, add-ons of another title", EU41, 0, 5 * MS, 300 * MS, TIMES, .users_elsewhere = true, .addons = true, .real_works = true, .connects = true,
     .log = "no add-ons installed"},
    // The two crash reports. The first is the USA start that died, with the times of the start before it, which didn't.
    {"USA start that crashed: seen at once, libraries still loading", USA, 0, 60 * MS, 150 * MS, 195 * MS, 520 * MS, 800 * MS,
     1050 * MS, 21700 * MS, 45000 * MS, .auth = 160 * MS, .connects = true, .not_log = "signed out"},
    {"01.041.000 backport that crashed: every slot bound, more libraries to come", EU41B, 250 * MS, 5 * MS, 240 * MS, 700 * MS,
     1900 * MS, 3000 * MS, 4900 * MS, 21700 * MS, 45000 * MS, .libs_until = 760 * MS, .users_elsewhere = true, .connects = true,
     .not_log = "not bound yet"},
    {"the console's own account, and libraries the game loads after its static init", EU41, 0, 5 * MS, 300 * MS, TIMES,
     .auth = 600 * MS, .game_libs = {520 * MS, 560 * MS, 598 * MS, 700 * MS}, .real_works = true, .users_elsewhere = true, .connects = true},
    {"one library after another up to the login: the stubs still go in before it", USA, 0, 5 * MS, 300 * MS, TIMES, .libs_until = 1300 * MS,
     .connects = true, .not_log = "signed out"},
};
#define SWEPT 4  // the last ones are played with the linker shifted in small steps against the patcher

// Whether two lists have the same words, in any order (readdir has none).
static bool same_words(const char *a, const char *b) {
  if (strlen(a) != strlen(b)) return false;
  for (const char *w = b; *w; w += 17) { char x[17]; snprintf(x, sizeof(x), "%.16s", w); if (!strstr(a, x)) return false; if (strlen(w) <= 16) break; }
  return true;
}

// The eboot's loadable segments at their addresses.
static void load_eboot(const char *path) {
  FILE *f = fopen(path, "rb");
  struct { uint32_t type, flags; uint64_t off, va, pa, filesz, memsz, align; } ph;
  uint64_t phoff;
  uint16_t phnum;
  assert(f && !fseek(f, 0x20, SEEK_SET) && fread(&phoff, 8, 1, f) == 1 && !fseek(f, 0x38, SEEK_SET) && fread(&phnum, 2, 1, f) == 1);
  for (int i = 0; i < phnum; i++) {
    assert(!fseek(f, (long)(phoff + (uint64_t)i * sizeof(ph)), SEEK_SET) && fread(&ph, sizeof(ph), 1, f) == 1);
    if (ph.type != 1) continue;
    assert(ph.va + ph.memsz <= (uint64_t)B->span);
    assert(!fseek(f, (long)ph.off, SEEK_SET) && fread(at((intptr_t)ph.va), 1, ph.filesz, f) == ph.filesz);
  }
  fclose(f);
}

static int play(const scene_t *s) {
  S = s;
  for (size_t i = 0; i < NBUILDS; i++) if (!strcmp(BUILDS[i].version, s->version)) B = &BUILDS[i];
  assert(B);
  g_mem = mmap(NULL, (size_t)B->span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  assert(g_mem != MAP_FAILED);
  const char *eboot = !strcmp(s->version, "01.043.000") ? getenv("EBOOT") : NULL;
  if (eboot) load_eboot(eboot);
  else {
    strcpy(at(B->scheme), "https://{0}");
    strcpy(at(B->auth_host), "https://auth.hitman.io");
    strcpy(at(B->domain_def), "config.hitman.io");
  }
  for (int i = 0; i < NHOOKS && eboot; i++) {  // the file's slots point at their PLT entry, the loader adds the base
    intptr_t v;
    memcpy(&v, at(B->got[i]), sizeof(v));
    assert(v > 0 && v < B->stub_area);
    v += BASE;
    memcpy(at(B->got[i]), &v, sizeof(v));
  }
  for (int i = 0; i < NHOOKS && !eboot; i++) { intptr_t lazy = BASE + B->stub_area - 0x2e8a + 16 * i; memcpy(at(B->got[i]), &lazy, sizeof(lazy)); }
  snprintf(g_cfg.title_id, sizeof(g_cfg.title_id), "PPSA16387,PPSA16388,PPSA02124");
  snprintf(g_cfg.patch_domain, sizeof(g_cfg.patch_domain), "127.0.0.1:8000");
  snprintf(g_cfg.psn_country, sizeof(g_cfg.psn_country), "gb");
  g_cfg.port = 8000;
  g_cfg.psn_bypass = true;
  if (s->addons) { snprintf(g_cfg.dlc_titles, sizeof(g_cfg.dlc_titles), "PPSA01768"); addons_install(true); }
  g_now = 1000000 * 1000000LL;
  g_t0 = g_now;
  g_linker_at = g_t0;
  if (!setjmp(g_done)) {
    while (g_now - g_t0 < s->seen) pass(1 * MS);
    patcher_main(NULL);
  }
  if (s->addons) addons_install(false);
  int state = rd32(B->online_state), bad = 0;
  bool connected = g_requests > 0 && state >= 38;
#define FAIL(...) do { printf("    " __VA_ARGS__); printf("\n"); bad++; } while (0)
  if (g_death[0]) { FAIL("the linker ended the game: %s", g_death); return 2; }
  if (g_writes_early) FAIL("%d writes to the read-only data before the linker had been quiet", g_writes_early);
  if (connected != s->connects)
    FAIL("%s: online state %d, %u requests, sign-in window %s", connected ? "connected" : "did not connect", state, g_requests,
         *(uint8_t *)at(SIGNIN_OPEN) ? "open" : "not open");
  if (g_got_writes_linking) FAIL("%d GOT writes while the linker was still working on that page", g_got_writes_linking);
  const char *list = B->nlabels < 40 ? "H1LEGACYSTANDARD" : s->real_works ? "H1LEGACYSTANDARD 000000000000EG05 00000H3ELUSIVE11" : "000000000000EG05 00000H3ELUSIVE11";
  if (s->addons && !same_words(g_listed, list)) FAIL("the game's add-on list is \"%s\", not \"%s\"", g_listed, list);
  if (strstr(g_all_log, "does not fit") || strstr(g_all_log, "do not fit") || strstr(g_all_log, "no room for")) FAIL("a stub had no room");
  if (s->log && !strstr(g_all_log, s->log)) FAIL("the log doesn't say \"%s\"", s->log);
  if (s->not_log && strstr(g_all_log, s->not_log)) FAIL("the log says \"%s\"", s->not_log);
  if (s->connects && strstr(g_all_log, "asked this server for nothing") && !s->window_closed) FAIL("a stall was reported for a start that connects");
  if (s->warn && !strstr(g_all_warn, s->warn)) FAIL("no warning in the app with \"%s\"", s->warn);
  return bad;
}

// The patcher keeps its state in statics: every start gets a fresh process.
static pid_t run(size_t i, int64_t phase, bool quiet) {
  fflush(stdout);
  pid_t p = fork();
  if (!p) {
    g_phase = phase;
    if (quiet && !freopen("/dev/null", "w", stdout)) _exit(4);
    int bad = play(&SCENES[i]);
    printf("%s %zu %s\n", bad ? "FAIL" : "ok  ", i + 1, SCENES[i].name);
    fflush(stdout);
    _exit(bad > 2 ? 1 : bad);
  }
  return p;
}

static int result(size_t i, pid_t p) {  // 0 fine, 1 failed, 2 the linker ended the game
  int st = 0;
  waitpid(p, &st, 0);
  if (WIFEXITED(st)) return WEXITSTATUS(st);
  printf("FAIL %zu %s: signal %d\n", i + 1, SCENES[i].name, WTERMSIG(st));
  return 1;
}

int main(int argc, char **argv) {
  g_verbose = argc > 1;
  int    failed = 0;
  size_t n = sizeof(SCENES) / sizeof(SCENES[0]);
  for (size_t i = 0; i < n; i++) {
    if (argc > 1 && atoi(argv[1]) != (int)i + 1 && strcmp(argv[1], "-v")) continue;
    failed += result(i, run(i, 0, false)) != 0;
    if (argc > 1 || i < n - SWEPT) continue;
    enum { STEPS = 40, AT_ONCE = 4 };
    int count[3] = {0};
    for (int k = 1; k <= STEPS; k += AT_ONCE) {
      pid_t p[AT_ONCE];
      for (int j = 0; j < AT_ONCE; j++) p[j] = run(i, (k + j) * 80, true);
      for (int j = 0; j < AT_ONCE; j++) count[result(i, p[j]) % 3]++;
    }
    printf("%s    and shifted %d times by 0.08 ms: %d failed, in %d more the linker ended the game\n",
           count[1] + count[2] ? "FAIL" : "ok  ", STEPS, count[1], count[2]);
    failed += count[1] + count[2];
  }
  printf("patcher_test: %s\n", failed ? "FAILED" : "ok");
  return failed ? 1 : 0;
}
