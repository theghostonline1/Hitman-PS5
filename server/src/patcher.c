// Points the running game at this server, in memory, with no file changes (network map 6.1/6.2):
//   "https://{0}"            -> "http://{0}"          config URL scheme (sub_c44010)
//   "https://auth.hitman.io" -> "http://<domain>"     fallback global auth host (sub_c50246)
//   "config.hitman.io"       -> "<domain>"            default of online_VersionConfigDomain
//   online_VersionConfigDomain (char[256])            set to "<domain>" once static init filled it
// Every target is compared with the expected bytes first; nothing is written to another build.
#include "hs.h"
#include "diag.h"

#ifndef __PROSPERO__

void patcher_start(void) {
  LOGI("patcher: host build, not patching anything");
}

void patcher_status(char *out, size_t n) {
  snprintf(out, n, "not available in host builds");
}

// Tests set the build the proxy announces upstream.
const char *patcher_build(void) {
  const char *b = getenv("HS_TEST_BUILD");
  return b && *b ? b : NULL;
}

uint64_t patcher_fallback_account(void) { return 0; }

#else

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <dirent.h>
#include <sys/stat.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "x86stub.h"

// The title id starts at byte 16 (seen on FW 13.60: the SDK ps sample's struct, with a 64-bit
// field at offset 8, reads it 4 bytes late). Oversized so the kernel never writes past it.
typedef struct {
  uint32_t app_id;
  uint32_t unknown1[2];
  uint32_t app_type;
  char     title_id[10];
  char     rest[0x200];
} app_info_t;

int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

#define NHOOKS 15

// Eboot virtual addresses of one game build. The build is recognised by the three strings at
// scheme/auth_host/domain_def, so a build not listed here is never written to.
typedef struct {
  const char *version;
  intptr_t    scheme, auth_host, domain_def;
  intptr_t    domain_var;    // online_VersionConfigDomain (char[256])
  intptr_t    online_state;  // ZOnlineManager+0x18, the connection state the gate in 2 checks
  intptr_t    stub_area;     // after the last function of the text segment, to the end of its page
  intptr_t    ent_table;     // unused padding at the end of the RELRO segment
  intptr_t    span;          // end of the eboot's highest segment
  size_t      nlabels;       // add-on labels this build knows (a prefix of KNOWN_LABELS)
  intptr_t    got[NHOOKS];   // GOT slots, in g_hooks order (from the PLT stubs' jmp [rip+x])
  intptr_t    res_disable;   // OnlineResources_Disable console variable (name pointer; int value at +0x18), 0 if none
  const char *title;         // only for this title (a region whose eboot differs), NULL for any
  int         connected;     // the online state that means connected
  intptr_t    users;         // the game's user object (cached sign-in state, see fix_signin), 0 if not known
} build_t;

static const build_t BUILDS[] = {
    // 01.017.000 USA (PPSA16388): the same build as below with 0x70 more code, so its stub area
    // starts at 0x1c03d50 and only 0x2b0 bytes are left before the page ends. Found by Scriv.
    // The PLT and the data are where the EU build has them (the lazy GOT values in reports show it).
    {"01.017.000 USA", 0x1c88dc5, 0x1c558a0, 0x1c240d4, 0x3c6b510, 0x3c6b7d8, 0x1c03d50, 0x2572000, 0x5718000, 23,
     {0x25645c0, 0x25645c8, 0x25645d0, 0x2564a28, 0x2564968, 0x2564888, 0x2564600, 0x2564608, 0x25645f8, 0x25645f0,
      0x2564648, 0x2564650, 0x2564658, 0x2564660, 0x25645b8}, 0, "PPSA16388", 38, 0x3d2e280},
    // 01.017.000, eboot.bin sha256 4a7aad32...5bed. Text ends at 0x1c03cdc; the RELRO segment ends
    // at 0x25719b0 in the file, its pages run to 0x2574000 (TLS template 0x25719c0-0x2571a68).
    {"01.017.000", 0x1c88dc5, 0x1c558a0, 0x1c240d4, 0x3c6b510, 0x3c6b7d8, 0x1c03ce0, 0x2572000, 0x5718000, 23,
     {0x25645c0, 0x25645c8, 0x25645d0, 0x2564a28, 0x2564968, 0x2564888, 0x2564600, 0x2564608, 0x25645f8, 0x25645f0,
      0x2564648, 0x2564650, 0x2564658, 0x2564660, 0x25645b8}, 0, NULL, 38, 0x3d2e280},
    // 01.041.000 (client 8.23.0), eboot.bin (fself) sha256 7a2626a4...1bca. Text ends at 0x1b7821c;
    // the RELRO segment's file part ends at 0x24a4440 (SCE_PROCPARAM last), its pages run to
    // 0x24a8000, and nothing in the eboot points into that tail.
    {"01.041.000", 0x20f6945, 0x20bad89, 0x2105374, 0x3bbe9d8, 0x3c648b8, 0x1b78220, 0x24a5000, 0x567c000, 34,
     {0x2494c08, 0x2494c10, 0x2494c40, 0x2494f98, 0x2494fc8, 0x2494f80, 0x2494c60, 0x2494c68, 0x2494c70, 0x2494c58,
      0x2494c18, 0x2494c20, 0x2494c30, 0x2494c28, 0x2494c78},
     // OnlineResources_Disable defaults to 1 here (static init at 0xcbcfc3), which skips the dynamic
     // resources fetch (0xcf9067), so the hitman-server package never mounts.
     0x3bbf258, NULL, 40, 0},
    // The "v01.041 -4xx" backport (fakelib + libc for low firmware) ships a newer eboot than
    // 01.041.000: client 8.25.0, eboot.bin (fself) sha256 7064b7d4...7d07. Text ends at 0x1bd073c;
    // the RELRO segment's file part ends at 0x25245e0 (SCE_PROCPARAM last), its pages run to
    // 0x2528000. OnlineResources_Disable defaults to 1 here too (static init at 0xce6423).
    // The USA disc release PPSA02124 01.041.000 runs this same build (fself sha256 40e7988b...9086:
    // same segments, strings and GOT slots).
    {"01.041.000 backport", 0x21670dc, 0x212ae9d, 0x2175d38, 0x3c46e58, 0x3cedcf8, 0x1bd0740, 0x2525000, 0x5720000, 38,
     {0x25147d0, 0x25147d8, 0x2514808, 0x2514b60, 0x2514b90, 0x2514b48, 0x2514828, 0x2514830, 0x2514838, 0x2514820,
      0x25147e0, 0x25147e8, 0x25147f8, 0x25147f0, 0x2514840},
     0x3c476d8, NULL, 40, 0},
    // 01.043.000 (client 8.26.0), eboot.bin (decrypted ELF) sha256 d4da4d2b...4677, from malla. Text ends at
    // 0x1be3e0c, so only 0x1f0 bytes are left for stubs (see stub_packed). The RELRO segment's file part ends at
    // 0x253a390 (SCE_PROCPARAM last), its pages run to 0x253c000. OnlineResources_Disable defaults to 1 here too
    // (static init at 0xcf6571), and state 40 is connected (UI_CONNECTION_STATUS_* table at 0x23e40b0).
    {"01.043.000", 0x217a287, 0x213dc09, 0x2189049, 0x3c5c138, 0x3d034b8, 0x1be3e10, 0x253b000, 0x5738000, 40,
     {0x252a518, 0x252a520, 0x252a550, 0x252a8a8, 0x252a8d8, 0x252a890, 0x252a570, 0x252a578, 0x252a580, 0x252a568,
      0x252a528, 0x252a530, 0x252a540, 0x252a538, 0x252a588},
     0x3c5c9b8, NULL, 40, 0},
};
#define NBUILDS (sizeof(BUILDS) / sizeof(BUILDS[0]))

static const build_t *g_build;  // the build of the process being patched
static char           g_title[10];  // its title id

const char *patcher_build(void) { return g_build ? g_build->version : NULL; }

// Whether a title id is in the title_id list (comma separated: HITMAN 3 EU and USA by default).
static bool title_wanted(const char *t) {
  char list[sizeof(g_cfg.title_id)];
  snprintf(list, sizeof(list), "%s", g_cfg.title_id);
  for (char *save = NULL, *x = strtok_r(list, ", ", &save); x; x = strtok_r(NULL, ", ", &save))
    if (!strncmp(t, x, 9) && strlen(x) == 9) return true;
  return false;
}

#define PAGE           0x4000
#define POLL_US        20000
#define GIVE_UP_US     (90 * 1000000)

static pthread_mutex_t g_status_lock = PTHREAD_MUTEX_INITIALIZER;
static char            g_status[256] = "not started";

static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_status(const char *fmt, ...) {
  char buf[sizeof(g_status)];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  pthread_mutex_lock(&g_status_lock);
  bool changed = strcmp(buf, g_status) != 0;
  memcpy(g_status, buf, sizeof(g_status));
  pthread_mutex_unlock(&g_status_lock);
  if (changed) {
    LOGD("patcher: %s", buf);
    diag_phase("%s", buf);
  }
}

void patcher_status(char *out, size_t n) {
  pthread_mutex_lock(&g_status_lock);
  snprintf(out, n, "%s", g_status);
  pthread_mutex_unlock(&g_status_lock);
}

typedef struct {
  const char *what;
  intptr_t    va;
  const char *orig;      // expected bytes, compared including the NUL
  char        repl[32];  // written over the same length, NUL padded
} patch_t;

// UI_CONNECTION_STATUS_*, as the game itself names its states (01.017.000: sub_c493dc takes entry state - 1
// of the table at 0x241b828). Up to 0.5.3 this list was one off: 6 was logged as FETCH_API_VERSION, but it is
// the sign-in check, which sends nothing. The 01.041 clients number 25 to 28 and the end differently.
static const char *state_name(int s) {
  static const char *const N[37] = {
      "not started", "OFFLINE", "OFFLINE", "BEGIN_CONNECTION_FLOW", "DISCONNECTED", "BEGIN_CONNECTION_FLOW", "PREAUTHENTICATE",
      "FETCH_API_VERSION", "FETCH_API_VERSION", "API_VERSION_RECEIVED", "FETCHING_CONFIGURATION",
      "CONFIGURATION_RECEIVED", "ONLINE_CONSENT_CONFIRMATION", "BEGIN_CONNECTION_FLOW", "BEGIN_CONNECTION_FLOW",
      "AUTHENTICATING", "AUTHENTICATION_RECEIVED", "ENTITLEMENTS_SYNCHRONIZE", "ENTITLEMENTS_SYNCHRONIZE",
      "AUTHENTICATING_GAMESERVICE", "AUTHENTICATING_GAMESERVICE_RECEIVED", "FSP_IOI_ACCOUNT_SIGNUP",
      "FETCHING_OFFLINE_CACHE_DB_DIFF", "OFFLINE_CACHE_DB_DIFF_RECEIVED", "FETCHING_DYNAMIC_RESOURCES",
      "DYNAMIC_RESOURCES_MOUNTED", "BEGIN_CONNECTION_FLOW", "FETCHING_PLATFORM_USERINFO", "PLATFORM_USERINFO_RECEIVED",
      "BEGIN_CONNECTION_FLOW", "BEGIN_CONNECTION_FLOW", "FETCHING_PROFILE", "PROFILE_RECEIVED", "SYNCHRONIZING_PROFILE",
      "PROFILE_SYNCHRONIZED", "RETRIEVING_EVENTS", "EVENTS_RETRIEVED"};
  if (s == g_build->connected) return "CONNECTED";
  if (g_build->connected != 38 && s >= 25 && s <= 28) return "?";
  return s >= 0 && s < 37 ? N[s] : "?";
}

// The game is stopped while a Media app (the console app) is in front: its memory reads back
// zeros or stale pages and writes don't land, so the patcher waits (console 11-16).
static bool g_game_stopped;

static pid_t find_game(void) {
  int    mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t size = 0;
  if (sysctl(mib, 4, NULL, &size, NULL, 0)) return -1;
  size += 32 * sizeof(struct kinfo_proc);
  char *buf = malloc(size);
  if (!buf) return -1;
  pid_t found = -1;
  int   seen = 0;
  if (sysctl(mib, 4, buf, &size, NULL, 0) != 0) {
    set_status("process scan failed: %s", strerror(errno));
  } else {
    for (char *p = buf; p < buf + size;) {
      struct kinfo_proc *ki = (struct kinfo_proc *)p;
      if (ki->ki_structsize <= 0) break;
      p += ki->ki_structsize;
      if (strcmp(ki->ki_comm, "eboot.bin")) continue;
      app_info_t info;
      memset(&info, 0, sizeof(info));
      int rc = sceKernelGetAppInfo(ki->ki_pid, &info);
      seen++;
      if (rc == 0 && title_wanted(info.title_id)) {
        found = ki->ki_pid;
        g_game_stopped = ki->ki_stat == SSTOP;
        snprintf(g_title, sizeof(g_title), "%.9s", info.title_id);
        break;
      }
      set_status("waiting for %s; eboot.bin pid %d has title \"%.9s\" (app info rc 0x%x)", g_cfg.title_id,
                 ki->ki_pid, info.title_id, (unsigned)rc);
    }
    if (!seen && found < 0) set_status("waiting for %s; no game running", g_cfg.title_id);
  }
  free(buf);
  return found;
}

static int mem_read(pid_t pid, intptr_t addr, void *buf, size_t n) {
  if (mdbg_copyout(pid, addr, buf, n) == 0) return 0;
  return kernel_proc_copyout(pid, addr, buf, n) == 0 ? 0 : -1;
}

static bool mem_equals(pid_t pid, intptr_t addr, const void *want, size_t n) {
  char got[256];
  for (size_t o = 0, k; o < n; o += k) {
    k = n - o < sizeof(got) ? n - o : sizeof(got);
    if (mem_read(pid, addr + (intptr_t)o, got, k) || memcmp(got, (const char *)want + o, k)) return false;
  }
  return true;
}

// The process whose read-only data mem_write has opened.
static pid_t g_opened = -1;

// Debugger write first; if it did not take (read-only data), open the page up and write again.
//
// The page stays open, on purpose. For every library it loads the kernel's linker opens the game's read-only
// data, writes the import slots and closes it again, and kernel_mprotect changes the same mapping from outside,
// without the kernel's lock. Up to 0.5.3 the protection was put back after each write. When the linker had
// opened the page in between, that closed it under the linker: "[rtld] reloc_jmpslot: copyout() failed", and the
// game was gone 1 to 2 s after its start (USA 01.017.000, 2026-11-23, PRX_PROCESS_STARTUP_FAILURE). A page that
// is open does no harm: in 28 of 111 logged starts the restore had failed, and those games ran on.
static int mem_write(pid_t pid, intptr_t addr, const void *buf, size_t n) {
  if (mdbg_copyin(pid, buf, addr, n) == 0 && mem_equals(pid, addr, buf, n)) return 0;
  intptr_t page = addr & ~(intptr_t)(PAGE - 1);
  size_t   span = (size_t)(((addr + (intptr_t)n + PAGE - 1) & ~(intptr_t)(PAGE - 1)) - page);
  int      prot = kernel_get_vmem_protection(pid, page, span);
  if (prot <= 0) {
    // Seen at game start while its own linker re-protects the GOT page; every caller retries on the
    // next tick (psn_hooks reports a slot that keeps failing), so this is a debug line.
    LOGD("patcher: protection of 0x%lx unknown (%d), not changing it", (long)page, prot);
    return -1;
  }
  if (!(prot & PROT_WRITE)) {
    if (kernel_mprotect(pid, page, span, prot | PROT_READ | PROT_WRITE)) return -1;
    g_opened = pid;
  }
  return kernel_proc_copyin(pid, buf, addr, n) == 0 && mem_equals(pid, addr, buf, n) ? 0 : -1;
}

// 1 already patched, 0 original bytes, -1 unreadable (not mapped yet), -2 unexpected bytes.
static int check(pid_t pid, intptr_t base, const patch_t *p) {
  size_t n = strlen(p->orig) + 1;
  char cur[32], repl[32];
  if (mem_read(pid, base + p->va, cur, n)) return -1;
  // A suspended game (a Media app in front) reads back zeros: not readable yet, not another build.
  {
    size_t z = 0;
    while (z < n && !cur[z]) z++;
    if (z == n) return -1;
  }
  memset(repl, 0, sizeof(repl));
  memcpy(repl, p->repl, strlen(p->repl));
  if (!memcmp(cur, repl, n)) return 1;
  if (!memcmp(cur, p->orig, n)) return 0;
  return -2;
}

static int write_patch(pid_t pid, intptr_t base, const patch_t *p) {
  size_t n = strlen(p->orig) + 1;
  char repl[32];
  memset(repl, 0, sizeof(repl));
  memcpy(repl, p->repl, strlen(p->repl));
  return mem_write(pid, base + p->va, repl, n);
}

static bool still_running(pid_t pid) {
  return find_game() == pid;
}

// ---------------------------------------------------------------- PSN bypass
// Before the online flow ever fetches the config it needs PSN: the game's cached sign-in state
// (sceNpGetState and the NP state callback, sub_103bd2a / sub_1039b9e), sceNpCheckNpReachability
// (sub_c824f0), the online id (sub_c83062, which opens the sign-in dialog when the cached state
// isn't 2) and a PSN auth code for /oauth/token (sub_c83194). With the console offline from PSN
// these fail and the game shows NW-102261-2. The game's GOT slots for those imports are pointed at
// small stubs written into the unused tail of its last code page (build_t.stub_area). Only the
// game's own calls go through these slots, the system libraries are untouched.

// mov eax, value; ret
static size_t stub_return(code_t *c, uint32_t value) {
  size_t at = align16(c);
  if (value) {
    E(0xB8);
    e32(c, value);
  } else {
    E(0x31, 0xC0);
  }
  E(0xC3);
  return at;
}

// mov dword [rsi], value; xor eax, eax; ret
static size_t stub_out32(code_t *c, uint32_t value) {
  size_t at = align16(c);
  E(0xC7, 0x06);
  e32(c, value);
  E(0x31, 0xC0, 0xC3);
  return at;
}

// mov byte [rsi], value; xor eax, eax; ret
static size_t stub_out8(code_t *c, uint8_t value) {
  size_t at = align16(c);
  E(0xC6, 0x06, value, 0x31, 0xC0, 0xC3);
  return at;
}

// sceNpAuthGetAuthorizationCodeV3(req, param, code*, issuer*): write the code (into the buffer the
// caller zeroed) and the issuer id, report success.
static size_t stub_auth_code(code_t *c, const char code[16], uint32_t issuer) {
  size_t at = align16(c);
  E(0x48, 0xB8);
  emit(c, code, 8);
  E(0x48, 0x89, 0x02);  // mov [rdx], rax
  E(0x48, 0xB8);
  emit(c, code + 8, 8);
  E(0x48, 0x89, 0x42, 0x08);  // mov [rdx+8], rax
  E(0xC7, 0x01);
  e32(c, issuer);  // mov dword [rcx], issuer
  E(0x31, 0xC0, 0xC3);
  return at;
}

typedef enum { FILL_ONLINE_ID, FILL_ACCOUNT_ID, FILL_COUNTRY } fill_t;

// Calls the real function first (when its address is known); if that fails, writes the fallback
// value to *rsi and reports success.
static size_t stub_with_fallback(code_t *c, intptr_t real, fill_t fill, const void *value) {
  size_t at = align16(c);
  size_t jz = 0;
  if (real > 0) {
    E(0x56);  // push rsi (keeps the stack 16-byte aligned for the call)
    E(0x48, 0xB8);
    e64(c, (uint64_t)real);  // mov rax, real
    E(0xFF, 0xD0);           // call rax
    E(0x5E);                 // pop rsi
    E(0x85, 0xC0, 0x74, 0x00);
    jz = c->n - 1;  // jz done, patched below
  }
  const uint8_t *v = value;
  switch (fill) {
    case FILL_ONLINE_ID:  // SceNpOnlineId { char data[16]; char term; char dummy[3]; }
      E(0x48, 0xB8);
      emit(c, v, 8);
      E(0x48, 0x89, 0x06);
      E(0x48, 0xB8);
      emit(c, v + 8, 8);
      E(0x48, 0x89, 0x46, 0x08);
      E(0xC7, 0x46, 0x10);
      e32(c, 0);
      break;
    case FILL_ACCOUNT_ID:  // SceNpAccountId, uint64
      E(0x48, 0xB8);
      emit(c, v, 8);
      E(0x48, 0x89, 0x06);
      break;
    case FILL_COUNTRY:  // SceNpCountryCode { char data[2]; char term; char padding; }
      E(0xC7, 0x06);
      emit(c, v, 4);
      break;
  }
  E(0x31, 0xC0);
  if (jz) c->b[jz] = (uint8_t)(c->n - (jz + 1));
  E(0xC3);
  return at;
}

// The short form for packed stubs: calls the real function, and if that fails goes on in the stub with only the
// fallback value, which is `fallback` bytes from the start of this code.
static size_t stub_real_first(code_t *c, intptr_t real, intptr_t fallback) {
  size_t at = align16(c);
  E(0x56);  // push rsi (keeps the stack 16-byte aligned for the call)
  E(0x48, 0xB8);
  e64(c, (uint64_t)real);  // mov rax, real
  E(0xFF, 0xD0);           // call rax
  E(0x5E);                 // pop rsi
  E(0x85, 0xC0);           // test eax, eax
  E(0x0F, 0x85);           // jnz fallback
  e32(c, (uint32_t)(fallback - (intptr_t)(c->n + 4)));
  E(0xC3);
  return at;
}

typedef struct {
  const char *name;  // the GOT slot is build_t.got[] at the same index
  size_t      stub;  // offset of the stub in the code buffer
} hook_t;

static hook_t g_hooks[NHOOKS] = {
    {"sceNpGetOnlineId", 0},
    {"sceNpGetAccountIdA", 0},
    {"sceNpGetAccountCountryA", 0},
    {"sceNpGetState", 0},
    {"sceNpHasSignedUp", 0},
    {"sceNpRegisterStateCallbackA", 0},
    {"sceNpCreateAsyncRequest", 0},
    {"sceNpCheckNpReachability", 0},
    {"sceNpPollAsync", 0},
    {"sceNpDeleteRequest", 0},
    {"sceNpAuthCreateAsyncRequest", 0},
    {"sceNpAuthGetAuthorizationCodeV3", 0},
    {"sceNpAuthPollAsync", 0},
    {"sceNpAuthDeleteRequest", 0},
    {"sceNpEntitlementAccessGetAddcontEntitlementInfoList", 0},  // only with add-ons to add
};
#define HOOK_ENTITLEMENTS 14

int sceUserServiceInitialize(void *params);
int sceUserServiceGetForegroundUser(int *user_id);
int sceUserServiceGetUserName(int user_id, char *name, size_t size);

// The identity used when the real NP calls fail: config values, else the account the game last
// logged in with through the real NP functions (proxy.c), else the PS5 user name. Falling back to
// the real account keeps an early-patched launch on the player's own Peacock profile.
static void psn_identity(char online_id[17], uint64_t *account_id, char country[4]) {
  char last_account[24] = "", last_online[17] = "";
  bool have_last = proxy_last_psn_identity(last_account, last_online);
  memset(online_id, 0, 17);
  if (g_cfg.psn_online_id[0]) {
    snprintf(online_id, 17, "%s", g_cfg.psn_online_id);
  } else if (have_last && last_online[0]) {
    snprintf(online_id, 17, "%s", last_online);
  } else {
    int  user = -1;
    char name[64] = "";
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetForegroundUser(&user) == 0) sceUserServiceGetUserName(user, name, sizeof(name));
    size_t o = 0;
    for (const char *p = name; *p && o < 16; p++) {
      char ch = *p;
      if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')
        online_id[o++] = ch;
    }
    if (o < 3) snprintf(online_id, 17, "Agent47");
  }
  *account_id = strtoull(g_cfg.psn_account_id, NULL, 10);
  if (!*account_id && have_last) *account_id = strtoull(last_account, NULL, 10);
  if (!*account_id) {  // stable per online id: FNV-1a, kept positive as a signed 64-bit value
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = online_id; *p; p++) h = (h ^ (uint8_t)*p) * 1099511628211ULL;
    *account_id = (h & 0x0fffffffffffffffULL) | 0x1000000000000000ULL;
  }
  memset(country, 0, 4);
  memcpy(country, g_cfg.psn_country, strlen(g_cfg.psn_country) < 2 ? strlen(g_cfg.psn_country) : 2);
}

static pid_t    g_hooked_pid = -1;
static uint64_t g_fallback_account;  // the account id in the stubs of g_hooked_pid
// The fallback values in those stubs, and the real getters they call (0: not known). A getter the
// libSceNpManager lookup did not give is taken from its GOT slot once the game has it bound there.
static char     g_fb_online[17], g_fb_country[4];
static intptr_t g_real_getter[3];

uint64_t patcher_fallback_account(void) { return g_fallback_account; }

// When the stubs go in. The game asks sceNpGetState once, when the player logs in (sub_103bd2a, a second or so
// after the start), and keeps the answer: "signed out" there and online state 6 later opens Sony's sign-in
// window and waits in it, without one request to this server (reports of 0.5.2: USA 01.017.000 stayed on
// "connecting"). There the stubs went in while the dynamic linker was still at work, the linker bound the slots
// over them, and they were pointed back 3 s later (REBIND_SETTLE_US), after the login. So they go in once, after
// the linker: patch_process returns when the game's static init has filled online_VersionConfigDomain, and
// linker_done() then waits for the libraries the game loads itself (libSceNpAuth's four slots were bound 0.1 to
// 0.5 s after that in reports of 01.041.000). In every report all slots were bound before online state 1.
//
// The stubs call the real getters, whose addresses come from libSceNpManager. On some launches that lookup
// fails although the library is in, and the game then logged in with the fallback identity and got a new, empty
// Peacock profile (server.log 12-13 05:22). The slots the linker has bound hold the same addresses, so they are
// used then. Only when they don't either (another instance's stubs are in them) the lookup is tried for a while.
#define NP_WAIT_US (10 * 1000000)
static pid_t    g_np_wait_pid = -1;
static int64_t  g_np_wait_since;
// Ticks each GOT slot has failed in a row: the game's linker re-protects that page while it binds
// functions at start, so a slot that fails once goes in on a later tick (server.log 11-02: three slots
// failed and all were in 250 ms later). Only one still failing after HOOK_GIVE_UP ticks (~3 s) is an error.
#define HOOK_GIVE_UP 30
static int      g_hook_fails[NHOOKS];
static bool     g_hook_done[NHOOKS];      // pointed at its stub once in this process
static intptr_t g_hook_seen[NHOOKS];      // the value a rebound slot was last seen holding
static int64_t  g_hook_seen_at[NHOOKS];   // and since when
#define REBIND_SETTLE_US (3 * 1000000)
static int      g_hook_retries;
static bool     g_hooks_in;               // every PSN slot held its stub on the last tick
static intptr_t g_stub_addr[NHOOKS];
static size_t   g_stub_used;       // bytes of the stub area the PSN stubs use
static int      g_ent_state;       // 0 not tried, 1 installed, -1 gave up (fits or table failed)

// ---------------------------------------------------------------- add-on entitlements
// The game asks sceNpEntitlementAccessGetAddcontEntitlementInfoList which add-ons it owns and
// knows these labels (the table in sub_122fcd0: 23 in 01.017.000; 01.041.000 adds the last 11, in
// its own order, at 0x126fa6f). The system only lists add-ons installed for
// the running title, so add-ons installed for another HITMAN 3 title (PPSA01768 and the other
// SKUs the eboot names) are invisible to PPSA16387. The patcher looks for those under
// /user/addcont/<title>/<label>/ac.pkg and has the hook add them (x86stub.h).
static const char *const KNOWN_LABELS[] = {
    "H1LEGACYSTANDARD", "H1LEGACYEXPANSIO", "H2LEGACYSTANDARD", "H2LEGACYEXPANSIO", "00000H3PREORDERB",
    "HITMANDELXPACK03", "DLC0000000000020", "DLC0000000000021", "DLC0000000000022", "DLC0000000000023",
    "DLC0000000000024", "DLC0000000000025", "0000000007SINS01", "0000000007SINS02", "0000000007SINS03",
    "0000000007SINS04", "0000000007SINS05", "0000000007SINS06", "0000000007SINS07", "0000000007SINSSP",
    "H3TRILOGYPREMIUM", "000000000000EG01", "000000000000EG02",
    // 01.041.000
    "000000H3SAPIENZA", "00000000000VR2AC", "000000H3SARAJEVO", "00000H3ELUSIVE01", "00000H3ELUSIVE02",
    "00000H3ELUSIVE03", "00000H3ELUSIVE04", "00000H3ELUSIVE05", "00000H3ELUSIVE06", "00000H3ELUSIVE07",
    "00000H3ELUSIVE08",
    // client 8.25.0
    "000000000000EG03", "000000000000EG04", "00000H3ELUSIVE09", "00000H3ELUSIVE10",
    // client 8.26.0
    "000000000000EG05", "00000H3ELUSIVE11",
};
#define NKNOWN (sizeof(KNOWN_LABELS) / sizeof(KNOWN_LABELS[0]))

// The stub's label table lives in unused, mapped, readable padding at the end of the RELRO
// segment (build_t.ent_table), because the code page is execute-only.
#define ENT_TABLE_MAX 64

typedef struct {
  char     magic[4];  // "HSEN"
  uint32_t count;
  uint8_t  entries[ENT_TABLE_MAX][ENT_ENTRY];
} ent_table_t;

static bool known_label(const char *s) {
  for (size_t i = 0; i < g_build->nlabels && i < NKNOWN; i++)
    if (!strcmp(s, KNOWN_LABELS[i])) return true;
  return false;
}

// Add-ons installed for the other titles in dlc_titles, as hook table entries. Returns the count.
static uint32_t collect_addons(ent_table_t *t, char *names, size_t names_len) {
  memset(t, 0, sizeof(*t));
  memcpy(t->magic, "HSEN", 4);
  names[0] = '\0';
  size_t no = 0;
  char titles[sizeof(g_cfg.dlc_titles)];
  snprintf(titles, sizeof(titles), "%s", g_cfg.dlc_titles);
  for (char *save = NULL, *title = strtok_r(titles, ", ", &save); title; title = strtok_r(NULL, ", ", &save)) {
    if (!strcmp(title, g_title) || strlen(title) != 9) continue;  // the system lists those itself
    char dir[64];
    snprintf(dir, sizeof(dir), "/user/addcont/%s", title);
    DIR *d = opendir(dir);
    if (!d) continue;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
      if (strlen(e->d_name) != 16 || !known_label(e->d_name)) continue;
      char pkg[128];
      struct stat st;
      snprintf(pkg, sizeof(pkg), "%s/%s/ac.pkg", dir, e->d_name);
      if (stat(pkg, &st) || !S_ISREG(st.st_mode)) continue;
      bool dup = false;
      for (uint32_t i = 0; i < t->count; i++)
        if (!memcmp(t->entries[i], e->d_name, 16)) dup = true;
      if (dup || t->count >= ENT_TABLE_MAX) continue;
      memcpy(t->entries[t->count++], e->d_name, 16);  // label + NUL; type and status 0
      if (no + 20 < names_len) no += (size_t)snprintf(names + no, names_len - no, "%s%s/%s", no ? " " : "", title, e->d_name);
    }
    closedir(d);
  }
  return t->count;
}

// Writes the table into the game's padding, after checking the padding is unused (zero) or holds
// an earlier table. Returns false when it is neither.
static bool write_ent_table(pid_t pid, intptr_t base, const ent_table_t *t) {
  uint8_t cur[sizeof(*t)];
  if (mem_read(pid, base + g_build->ent_table, cur, sizeof(cur))) {
    LOGE("patcher: add-on table area 0x%lx is not readable", (long)(base + g_build->ent_table));
    return false;
  }
  bool ours = !memcmp(cur, "HSEN", 4), zero = true;
  for (size_t i = 0; i < sizeof(cur) && zero; i++) zero = cur[i] == 0;
  if (!ours && !zero) {
    LOGE("patcher: add-on table area 0x%lx is in use, add-ons not added", (long)(base + g_build->ent_table));
    return false;
  }
  if (mem_write(pid, base + g_build->ent_table, t, sizeof(*t)) == 0) return true;
  LOGE("patcher: writing the add-on table at 0x%lx failed, add-ons not added", (long)(base + g_build->ent_table));
  return false;
}

// Code writes go through the debugger path, which keeps the page executable. The PLT shares this
// page, so its protection must keep execute. XOM pages may not read back; a successful debug write
// is accepted then.
static int code_write(pid_t pid, intptr_t addr, const void *buf, size_t n) {
  if (mdbg_copyin(pid, buf, addr, n) != 0) {
    intptr_t page = addr & ~(intptr_t)(PAGE - 1);
    size_t   span = (size_t)(((addr + (intptr_t)n + PAGE - 1) & ~(intptr_t)(PAGE - 1)) - page);
    int      prot = kernel_get_vmem_protection(pid, page, span);
    if (prot <= 0 || !(prot & PROT_EXEC)) {
      LOGE("patcher: code page 0x%lx protection %d is not the expected executable mapping", (long)page, prot);
      return -1;
    }
    if (kernel_mprotect(pid, page, span, prot | PROT_READ | PROT_WRITE | PROT_EXEC)) return -1;
    int rc = kernel_proc_copyin(pid, buf, addr, n);
    if (kernel_mprotect(pid, page, span, prot)) {
      LOGE("patcher: could not restore protection %d on code page 0x%lx", prot, (long)page);
      rc = -1;
    }
    if (rc) return -1;
  }
  uint8_t back[STUB_AREA_LEN];
  if (n <= sizeof(back) && mem_read(pid, addr, back, n) == 0 && memcmp(back, buf, n)) return -1;
  return 0;
}

// The stubs go into the padding after the last function of the text segment. Only write there
// when it still is padding (zero or int3 bytes) or already holds these exact stubs; anything
// else means this is not the memory layout the addresses were taken from.
// Room for stubs in this build: from its stub area to the end of that code page.
static size_t stub_room(void) {
  size_t room = (size_t)(((g_build->stub_area + PAGE - 1) & ~(intptr_t)(PAGE - 1)) - g_build->stub_area);
  return room < STUB_AREA_LEN ? room : STUB_AREA_LEN;
}

// The PSN stubs (339 bytes) and the add-on stub (296) with 16-byte alignment need more than 01.043.000 has. A
// build with less room than this gets them packed: no padding, and functions with the same answer share one stub.
#define ROOM_ALIGNED 0x2b0
static bool stub_packed(void) { return stub_room() < ROOM_ALIGNED; }

static bool stub_area_free(pid_t pid, intptr_t addr, const uint8_t *code, size_t n) {
  uint8_t cur[STUB_AREA_LEN];
  size_t  room = stub_room();
  if (mem_read(pid, addr, cur, room)) return true;  // execute-only: cannot check, the debug write decides
  if (!memcmp(cur, code, n)) return true;
  // Written by an earlier hitman-server (a handoff reload, maybe with another identity): it
  // starts with the first stub's "push rsi; mov rax, imm64".
  if (n >= 3 && !memcmp(cur, code, 3) && code[0] == 0x56 && code[1] == 0x48 && code[2] == 0xB8) return true;
  for (size_t i = 0; i < room; i++)
    if (cur[i] != 0x00 && cur[i] != 0xCC) return false;
  return true;
}

// Getter i (online id, account id, country) has a stub without the real function, and the game's GOT
// slot holds a library address: the dynamic linker bound the slot to the real function (on a rebind,
// or a call before the hook). Write a stub that calls it after the ones in use and point g_stub_addr
// at it; the caller then points the slot there. Returns false when it does not fit.
static bool upgrade_getter(pid_t pid, intptr_t base, size_t i, intptr_t real) {
  static code_t c;
  memset(&c, 0, sizeof(c));
  c.packed = stub_packed();
  static const fill_t FILL[3] = {FILL_ONLINE_ID, FILL_ACCOUNT_ID, FILL_COUNTRY};
  const void *value = i == 0 ? (const void *)g_fb_online : i == 1 ? (const void *)&g_fallback_account : (const void *)g_fb_country;
  intptr_t at = base + g_build->stub_area + (intptr_t)g_stub_used;
  size_t   off = stub_packed() ? stub_real_first(&c, real, g_stub_addr[i] - at) : stub_with_fallback(&c, real, FILL[i], value);
  if (g_stub_used + c.n > stub_room()) {
    LOGW("patcher: %s: no room for a stub calling the real function (%zu + %zu bytes); it keeps the fallback",
         g_hooks[i].name, g_stub_used, c.n);
    g_real_getter[i] = -1;  // do not try again for this process
    return false;
  }
  if (code_write(pid, at, c.b, c.n)) {
    LOGW("patcher: %s: writing a stub calling the real function failed; it keeps the fallback", g_hooks[i].name);
    g_real_getter[i] = -1;
    return false;
  }
  g_stub_used += c.n;
  g_stub_addr[i] = at + (intptr_t)off;
  g_real_getter[i] = real;
  LOGI("patcher: %s: real function 0x%lx taken from its GOT slot (libSceNpManager lookup had failed); the stub calls it now",
       g_hooks[i].name, (long)real);
  return true;
}

// Whether the dynamic linker has left the game's read-only data alone for QUIET_US. Each library it loads fills
// slots on the import page, so a page that stays the same means no library is being loaded; the whole start takes
// it 0.2 to 0.5 s in the reports. Nothing is written there for the first time before that. Once the online
// manager exists (state not 0) the player's login is next, and the stubs have to be in by then: from there on
// LATE_US is the longest wait. Call it only while something waits to be written; the first call starts the clock.
#define QUIET_US (100 * 1000)
#define LATE_US  (200 * 1000)
static bool linker_quiet(pid_t pid, intptr_t base) {
  static struct { pid_t pid; uint64_t sum; bool open; int64_t since, late; } q = {.pid = -1};
  static uint64_t words[PAGE / sizeof(uint64_t)];
  intptr_t page = base + (g_build->got[0] & ~(intptr_t)(PAGE - 1));
  int64_t  t = now_micros();
  if (mem_read(pid, page, words, sizeof(words))) {
    q.pid = -1;
    return false;
  }
  uint64_t sum = 1469598103934665603ULL;
  for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) sum = (sum ^ words[i]) * 1099511628211ULL;
  // Writable although nothing here opened it: the linker is at work right now.
  int  prot = g_opened == pid ? 0 : kernel_get_vmem_protection(pid, page, PAGE);
  bool open = prot > 0 && (prot & PROT_WRITE);
  if (q.pid != pid || q.sum != sum || q.open != open) {
    if (q.pid != pid) q.late = 0;
    q.pid = pid;
    q.sum = sum;
    q.open = open;
    q.since = t;
  }
  int32_t state = 0;
  if (t - q.since < QUIET_US) {
    if (mem_read(pid, base + g_build->online_state, &state, sizeof(state)) || !state) return false;
    if (!q.late) q.late = t;
    if (t - q.late < LATE_US) return false;
  }
  q.late = 0;
  return true;
}

// True when no PSN slot waits for the dynamic linker any more. An unbound slot points back into the eboot (its
// PLT entry). Past online state 0 the game is done loading: what is still unbound then binds at its first call,
// so it can be written.
static bool linker_done(pid_t pid, intptr_t base) {
  int32_t state = 0;
  if (mem_read(pid, base + g_build->online_state, &state, sizeof(state)) || state != 0) return true;
  for (int i = 0; i < HOOK_ENTITLEMENTS; i++) {
    intptr_t now = 0;
    if (mem_read(pid, base + g_build->got[i], &now, sizeof(now)) || !now ||
        (now >= base && now < base + g_build->stub_area))
      return false;
  }
  return true;
}

// Writes the stubs once per game process and (re)points the GOT slots at them. Safe to call on
// every tick: a slot the dynamic linker rebinds is pointed back. Returns the number of slots set.
static int psn_hooks(pid_t pid, intptr_t base) {
  if (!g_cfg.psn_bypass) return 0;
  int quiet = -1;  // the linker is quiet: not asked yet on this tick
  if (g_hooked_pid != pid) {
    g_hooks_in = false;
    if (!linker_done(pid, base) || !linker_quiet(pid, base)) return 0;  // psn_hooks runs again on the next tick
    uint32_t np = 0;
    bool     have_np = kernel_dynlib_handle(pid, "libSceNpManager.sprx", &np) == 0;
    intptr_t bound[3] = {0, 0, 0};
    bool     from_slots = !have_np;
    for (int i = 0; i < 3 && from_slots; i++)
      from_slots = !mem_read(pid, base + g_build->got[i], &bound[i], sizeof(bound[i])) && bound[i] &&
                   (bound[i] < base || bound[i] >= base + g_build->span);
    if (!have_np && !from_slots) {
      int64_t t = now_micros();
      if (g_np_wait_pid != pid) {
        g_np_wait_pid = pid;
        g_np_wait_since = t;
        LOGI("patcher: libSceNpManager not found yet, retrying for up to %d s before writing the PSN stubs",
             NP_WAIT_US / 1000000);
      }
      if (t - g_np_wait_since < NP_WAIT_US) return 0;  // psn_hooks runs again on the next tick
      LOGW("patcher: libSceNpManager still not found after %d s; the PSN stubs use the fallback identity only",
           NP_WAIT_US / 1000000);
    } else if (g_np_wait_pid == pid) {
      LOGI("patcher: libSceNpManager found after %lld ms", (long long)((now_micros() - g_np_wait_since) / 1000));
    }

    char     online_id[17], country[4];
    uint64_t account_id;
    psn_identity(online_id, &account_id, country);
    intptr_t real_online = have_np ? kernel_dynlib_dlsym(pid, np, "sceNpGetOnlineId") : from_slots ? bound[0] : 0;
    intptr_t real_account = have_np ? kernel_dynlib_dlsym(pid, np, "sceNpGetAccountIdA") : from_slots ? bound[1] : 0;
    intptr_t real_country = have_np ? kernel_dynlib_dlsym(pid, np, "sceNpGetAccountCountryA") : from_slots ? bound[2] : 0;
    LOGI("patcher: PSN bypass, fallback identity %s / %llu / %s; libSceNpManager %s, real getters %lx %lx %lx",
         online_id, (unsigned long long)account_id, country,
         have_np ? "found" : from_slots ? "not found, taken from the game's slots" : "not found", (long)real_online,
         (long)real_account, (long)real_country);
    memcpy(g_fb_online, online_id, sizeof(g_fb_online));
    memcpy(g_fb_country, country, sizeof(g_fb_country));
    g_real_getter[0] = real_online;
    g_real_getter[1] = real_account;
    g_real_getter[2] = real_country;

    static code_t code;
    memset(&code, 0, sizeof(code));
    code_t *c = &code;
    c->packed = stub_packed();
    static const char auth[16] = {'h', 'i', 't', 'm', 'a', 'n', '-', 'p', 's', '5', '-', 'l', 'o', 'c', 'a', 'l'};
    g_hooks[0].stub = stub_with_fallback(c, real_online, FILL_ONLINE_ID, online_id);
    g_hooks[1].stub = stub_with_fallback(c, real_account, FILL_ACCOUNT_ID, &account_id);
    g_hooks[2].stub = stub_with_fallback(c, real_country, FILL_COUNTRY, country);
    g_hooks[3].stub = stub_out32(c, 2);      // SCE_NP_STATE_SIGNED_IN
    g_hooks[4].stub = stub_out8(c, 1);       // has signed up
    g_hooks[5].stub = stub_return(c, 0);     // no state callback, so nothing reports "signed out"
    g_hooks[6].stub = stub_return(c, 0x1);   // request id
    bool share = c->packed;
    g_hooks[7].stub = share ? g_hooks[5].stub : stub_return(c, 0);     // reachability started
    g_hooks[8].stub = stub_out32(c, 0);                                // finished, result 0 (reachable)
    g_hooks[9].stub = share ? g_hooks[5].stub : stub_return(c, 0);     // delete request
    g_hooks[10].stub = share ? g_hooks[6].stub : stub_return(c, 0x1);  // auth request id
    g_hooks[11].stub = stub_auth_code(c, auth, 256);
    g_hooks[12].stub = share ? g_hooks[8].stub : stub_out32(c, 0);  // auth poll finished, result 0
    g_hooks[13].stub = share ? g_hooks[5].stub : stub_return(c, 0);

    if (code.n >= stub_room()) {
      LOGE("patcher: PSN stubs do not fit (%zu bytes, %zu free)", code.n, stub_room());
      return -1;
    }
    if (!stub_area_free(pid, base + g_build->stub_area, code.b, code.n)) {
      LOGE("patcher: the stub area at 0x%lx is not empty padding, PSN bypass not installed",
           (long)(base + g_build->stub_area));
      return -1;
    }
    if (code_write(pid, base + g_build->stub_area, code.b, code.n)) {
      LOGE("patcher: writing PSN stubs failed");
      return -1;
    }
    for (size_t i = 0; i < NHOOKS; i++) g_stub_addr[i] = base + g_build->stub_area + (intptr_t)g_hooks[i].stub;
    g_stub_addr[HOOK_ENTITLEMENTS] = 0;  // installed later, once the game binds the real function
    g_stub_used = code.n;
    g_ent_state = 0;  // the entitlement hook is installed later, once the game binds that function
    g_hooked_pid = pid;
    g_fallback_account = account_id;
    memset(g_hook_fails, 0, sizeof(g_hook_fails));
    memset(g_hook_done, 0, sizeof(g_hook_done));
    memset(g_hook_seen, 0, sizeof(g_hook_seen));
    g_hook_retries = 0;
    LOGI("patcher: %zu bytes of PSN stubs at 0x%lx", code.n, (long)(base + g_build->stub_area));
    quiet = 1;
  }

  int set = 0, waiting = 0, in = 0;
  g_hooks_in = false;
  for (size_t i = 0; i < NHOOKS; i++) {
    if (!g_stub_addr[i]) continue;
    intptr_t slot = base + g_build->got[i], now = 0;
    if (mem_read(pid, slot, &now, sizeof(now))) continue;
    // A suspended game (the console app or another Media app in front) reads back zeros: nothing to
    // point back, and no write would land (console 11-16: 14 hooks "failed" behind the app).
    if (!now) continue;
    if (now == g_stub_addr[i]) {
      g_hook_fails[i] = 0;  // a write whose protection restore failed still went in
      g_hook_done[i] = true;
      in += i < HOOK_ENTITLEMENTS;
      continue;
    }
    // A slot the dynamic linker rebound (a library loading binds every jmpslot to it) is pointed back
    // only once its new value has held for REBIND_SETTLE_US: the linker relocates the next library onto
    // the same GOT page right after, and a write landing in that moment made its copyout fail and the
    // game die with SIGBUS (console 11-16, libSceSaveDataDialog onto 0x2894000).
    if (g_hook_done[i]) {
      int64_t t = now_micros();
      if (now != g_hook_seen[i]) { g_hook_seen[i] = now; g_hook_seen_at[i] = t; continue; }
      if (t - g_hook_seen_at[i] < REBIND_SETTLE_US) continue;
    }
    if (quiet < 0) quiet = linker_quiet(pid, base);
    if (!quiet) { waiting++; continue; }
    // The slot of a getter whose stub lacks the real function holds that function now (outside the
    // eboot, so not its lazy-binding stub): use it, so the game gets the console's own account.
    if (i < 3 && g_real_getter[i] == 0 && (now < base || now >= base + g_build->span))
      upgrade_getter(pid, base, i, now);
    if (mem_write(pid, slot, &g_stub_addr[i], sizeof(intptr_t)) == 0) {
      g_hook_done[i] = true;
      set++;
      in += i < HOOK_ENTITLEMENTS;
      // A slot still pointing into the eboot is not bound yet; one pointing into a library was bound by the
      // dynamic linker, which says nothing about whether the game has called it.
      bool early = now >= base && now < base + g_build->stub_area;
      LOGI("patcher: %s -> stub (was 0x%lx, %s%s)", g_hooks[i].name, (long)now,
           early ? "not bound yet" : "bound by the linker", g_hook_fails[i] ? ", on a retry" : "");
      g_hook_fails[i] = 0;
    } else {
      waiting++;
      g_hook_retries++;
      if (++g_hook_fails[i] == 1)
        LOGI("patcher: %s not hooked yet (its GOT page is busy), retrying", g_hooks[i].name);
      else if (g_hook_fails[i] == HOOK_GIVE_UP)
        LOGW("patcher: hooking %s still fails after %d tries; it keeps the game's own function for now",
             g_hooks[i].name, HOOK_GIVE_UP);
    }
  }
  g_hooks_in = in == HOOK_ENTITLEMENTS;
  if (!waiting && g_hook_retries) {
    LOGI("patcher: every PSN hook is in (%d retries on a busy page)", g_hook_retries);
    g_hook_retries = 0;
  }
  return set;
}

// Installs the add-on entitlement hook once the game has bound the real function (its GOT slot
// points into a library, not the eboot's lazy stub). Called on each tick until it succeeds or is
// ruled out, because the game binds that function late (ENTITLEMENTS_SYNCHRONIZE), after the PSN
// stubs go in. The entitlement stub is written after the PSN stubs in the same padding.

static void entitlement_hook(pid_t pid, intptr_t base) {
  // Not before this process has its PSN stubs (they may wait for libSceNpManager): the entitlement
  // stub goes after them, and g_ent_state/g_stub_used still describe the previous process until then.
  if (!g_cfg.psn_bypass || !g_cfg.dlc_titles[0] || g_hooked_pid != pid || g_ent_state != 0) return;

  intptr_t slot = base + g_build->got[HOOK_ENTITLEMENTS], real = 0;
  if (mem_read(pid, slot, &real, sizeof(real))) return;
  // A library address (outside the eboot) means the function is bound; an in-eboot address is the
  // lazy stub, bound once the game first calls it (ENTITLEMENTS_SYNCHRONIZE). Log the wait once.
  static bool logged_wait;
  if (real == 0 || (real >= base && real < base + g_build->span)) {
    if (!logged_wait) {
      LOGD("patcher: entitlement slot 0x%lx not bound yet (0x%lx), waiting", (long)slot, (long)real);
      logged_wait = true;
    }
    return;
  }

  if (!linker_quiet(pid, base)) return;

  ent_table_t table;
  char        names[512];
  if (!collect_addons(&table, names, sizeof(names))) {
    LOGI("patcher: no add-ons installed for the titles in dlc_titles (%s)", g_cfg.dlc_titles);
    g_ent_state = -1;
    return;
  }
  if (!write_ent_table(pid, base, &table)) {
    g_ent_state = -1;
    return;
  }

  static code_t ent;
  memset(&ent, 0, sizeof(ent));
  ent.packed = stub_packed();
  size_t off = stub_entitlements(&ent, (uint64_t)real, (uint64_t)(base + g_build->ent_table));
  if (g_stub_used + ent.n > stub_room()) {
    LOGE("patcher: entitlement stub does not fit (%zu + %zu bytes)", g_stub_used, ent.n);
    g_ent_state = -1;
    return;
  }
  intptr_t at = base + g_build->stub_area + (intptr_t)g_stub_used;
  if (code_write(pid, at, ent.b, ent.n)) {
    LOGE("patcher: writing the entitlement stub failed");
    g_ent_state = -1;
    return;
  }
  intptr_t stub = at + (intptr_t)off;
  if (mem_write(pid, slot, &stub, sizeof(stub))) {
    LOGE("patcher: pointing the entitlement slot at the stub failed");
    g_ent_state = -1;
    return;
  }
  g_stub_used += ent.n;
  g_stub_addr[HOOK_ENTITLEMENTS] = stub;  // psn_hooks re-points it if the game rebinds the slot
  g_ent_state = 1;
  LOGI("patcher: %u add-on(s) from other titles listed to the game (real fn 0x%lx): %s", table.count, (long)real,
       names);
}

// ---------------------------------------------------------------- the sign-in state the game keeps
// Read from the 01.017.000 eboot. At the player's login (sub_103bd2a) the game asks sceNpGetState and keeps the
// answer per player: 1 signed out, 2 signed in. Online state 6 (sub_c82c08) only goes on with 2; otherwise it opens
// Sony's sign-in window (sub_c83062) and waits for it. A server started after that login finds "signed out" there,
// and no stub is asked again. Its offsets in the user object (build_t.users):
#define USER_INDEX    0xb4   // int32, the player in use, -1 for none
#define USER_ENTRY    0xc8   // eight entries, 0x20 apart, each starting with its own number (0 to 7)
#define USER_SIGNIN   0xcd   // the kept answer, in the entry (0 not asked yet)
#define USER_FLAG     0x328  // "signed in", from which the game sets that answer again on a login event
#define USER_LEN      0x280  // bytes read from USER_INDEX on
#define SIGNIN_WINDOW 0x847  // from online_state: Sony's sign-in window is open (online manager + 0x85f)

// The kept answer (0, 1, 2), or -1 when it isn't known for this build or no player is there yet. The eight
// numbered entries prove that this is the user object; *at is the answer's address.
static int signin_state(pid_t pid, intptr_t base, intptr_t *at) {
  uint8_t u[USER_LEN];
  int32_t index, number;
  if (!g_build->users || mem_read(pid, base + g_build->users + USER_INDEX, u, sizeof(u))) return -1;
  memcpy(&index, u, sizeof(index));
  if (index < 0 || index > 7) return -1;
  for (int i = 0; i < 8; i++) {
    memcpy(&number, u + USER_ENTRY - USER_INDEX + 0x20 * i, sizeof(number));
    if (number != i) return -1;
  }
  intptr_t off = USER_SIGNIN + 0x20 * index;
  if (at) *at = base + g_build->users + off;
  uint8_t v = u[off - USER_INDEX];
  return v <= 2 ? v : -1;
}

// Once every stub is in, "signed out" becomes what the stubs would have answered.
static void fix_signin(pid_t pid, intptr_t base) {
  static pid_t told = -1;
  intptr_t     at = 0;
  if (!g_cfg.psn_bypass || g_hooked_pid != pid || !g_hooks_in || signin_state(pid, base, &at) != 1) return;
  uint8_t flag = 1, in = 2;
  if (mem_write(pid, base + g_build->users + USER_FLAG, &flag, 1) || mem_write(pid, at, &in, 1)) return;
  if (told == pid) return;
  told = pid;
  LOGI("patcher: the game had noted \"signed out\" at the player's login, before the PSN stubs were in; it is signed in now");
}

// ---------------------------------------------------------------- connecting, but nothing arrives
// Online states 5 to 9 lead up to the first answer from this server. A game that stays there without a request
// left nothing in the log up to 0.5.3: say once what it is waiting on, in the log and in the app.
#define STALL_US (10 * 1000000)
static int64_t  g_stall_since;    // 0: not in those states, or the game was suspended
static unsigned g_stall_requests, g_game_requests;  // the game's requests when it got there, and when it started

static void report_stall(pid_t pid, intptr_t base, int state) {
  char    scheme[12] = {0}, host[23] = {0}, def[17] = {0}, domain[33] = {0};
  uint8_t window = 0;
  int     signin = signin_state(pid, base, NULL);
  mem_read(pid, base + g_build->scheme, scheme, sizeof(scheme) - 1);
  mem_read(pid, base + g_build->auth_host, host, sizeof(host) - 1);
  mem_read(pid, base + g_build->domain_def, def, sizeof(def) - 1);
  mem_read(pid, base + g_build->domain_var, domain, sizeof(domain) - 1);
  if (g_build->users) mem_read(pid, base + g_build->online_state + SIGNIN_WINDOW, &window, 1);
  static const char *const SIGNIN[] = {"not known", "not asked yet", "signed out", "signed in"};
  LOGW("patcher: the game has been in online state %d (%s) for %d s and asked this server for nothing (%u requests since "
       "it started, port %d); sign-in the game noted: %s; Sony's sign-in window: %s",
       state, state_name(state), STALL_US / 1000000, http_game_requests() - g_game_requests, g_cfg.port,
       SIGNIN[signin + 1], !g_build->users ? "not known" : window ? "open" : "not open");
  LOGI("patcher: in the game's memory: scheme \"%s\", auth host \"%s\", default domain \"%s\", domain \"%s\"", scheme, host, def, domain);
  for (int half = 0; half < 2; half++) {
    char   line[320] = "";
    size_t n = 0;
    for (int i = half * 7; i < half * 7 + 7 && n < sizeof(line); i++) {
      intptr_t now = 0;
      char     v[24] = "unreadable";
      if (!mem_read(pid, base + g_build->got[i], &now, sizeof(now)))
        snprintf(v, sizeof(v), now && now == g_stub_addr[i] ? "stub" : "0x%lx", (long)now);
      n += (size_t)snprintf(line + n, sizeof(line) - n, "%s%s %s", n ? ", " : "", g_hooks[i].name + 5, v);
    }
    LOGI("patcher: PSN slots: %s", line);
  }
  if (window)
    diag_warn("Sony's sign-in window is open in HITMAN 3 and the game waits for it. Close that window. If you don't see one, "
              "close the game and start it again.");
  else if (state <= 6)
    diag_warn("HITMAN 3 waits for the PSN sign-in (online state %d) and asked this server for nothing. Close the game, "
              "start the server first, then the game.", state);
  else
    diag_warn("HITMAN 3 has been connecting for %d s (online state %d) and nothing reached this server. Start the game "
              "again. If it stays like this, send a report.", STALL_US / 1000000, state);
}

static void watch_stall(pid_t pid, intptr_t base, int state) {
  static pid_t told = -1;
  if (state < 5 || state > 9) {
    g_stall_since = 0;
    if (told == pid) told = -1;  // a later try to connect is reported again
    return;
  }
  int64_t t = now_micros();
  if (!g_stall_since) {
    g_stall_since = t;
    g_stall_requests = http_game_requests();
  } else if (told != pid && t - g_stall_since >= STALL_US && http_game_requests() == g_stall_requests) {
    told = pid;
    report_stall(pid, base, state);
  }
}

typedef enum { PATCH_OK, PATCH_RETRY, PATCH_WRONG_BUILD, PATCH_GONE } patch_rc_t;

static void build_patches(const build_t *b, patch_t p[3]) {
  patch_t def[3] = {
      {"config scheme", b->scheme, "https://{0}", "http://{0}"},
      {"auth fallback host", b->auth_host, "https://auth.hitman.io", ""},
      {"default config domain", b->domain_def, "config.hitman.io", ""},
  };
  snprintf(def[1].repl, sizeof(def[1].repl), "http://%s", g_cfg.patch_domain);
  snprintf(def[2].repl, sizeof(def[2].repl), "%s", g_cfg.patch_domain);
  memcpy(p, def, sizeof(def));
}

// Patches pid. PATCH_OK sets *base_out and g_build; PATCH_WRONG_BUILD is final for this process;
// PATCH_RETRY means it did not complete in time and may be tried again.
static patch_rc_t patch_process(pid_t pid, intptr_t *base_out) {
  patch_t patches[3];

  LOGI("patcher: %s is running as pid %d", g_title, pid);
  set_status("patching pid %d", pid);
  intptr_t base = 0;
  bool     known = false, quiet = false;
  for (long waited = 0; waited < GIVE_UP_US; waited += POLL_US, usleep(POLL_US)) {
    if (waited % 1000000 == 0 && waited && !still_running(pid)) {
      LOGW("patcher: pid %d exited before it was patched", pid);
      set_status("pid %d exited before it was patched", pid);
      return PATCH_GONE;
    }
    if (!base) {
      base = kernel_dynlib_mapbase_addr(pid, 0);
      if (base <= 0) { base = 0; continue; }
      LOGI("patcher: eboot base 0x%lx", (long)base);
    }

    if (!known) {
      // The build is the one whose three strings are all original or already patched. Until one
      // build's sites are all readable, rodata is not mapped yet.
      int            state[3];
      const build_t *match = NULL;
      bool           readable = false;
      for (size_t b = 0; b < NBUILDS && !match; b++) {
        if (BUILDS[b].title && strcmp(BUILDS[b].title, g_title)) continue;
        patch_t p[3];
        build_patches(&BUILDS[b], p);
        bool all_read = true, ours = true;
        for (int i = 0; i < 3; i++) {
          state[i] = check(pid, base, &p[i]);
          if (state[i] == -1) all_read = false;
          if (state[i] < 0) ours = false;
        }
        readable |= all_read;
        if (all_read) {
          static const char *const WORD[] = {"other bytes", "unreadable", "original", "patched"};
          diag_site(BUILDS[b].version, "%s %s, %s %s, %s %s", p[0].what, WORD[state[0] + 2], p[1].what,
                    WORD[state[1] + 2], p[2].what, WORD[state[2] + 2]);
        }
        if (ours) {
          match = &BUILDS[b];
          memcpy(patches, p, sizeof(p));
        }
      }
      if (!match && !readable) continue;
      if (!match) {
        char known[128] = "";
        for (size_t b = 0, o = 0; b < NBUILDS && o < sizeof(known); b++)
          o += (size_t)snprintf(known + o, sizeof(known) - o, "%s%s", b ? ", " : "", BUILDS[b].version);
        LOGE("patcher: the game strings are not where any known build has them (%s), so nothing was patched",
             known);
        notify("HITMAN local server: unknown game version, not patched");
        set_status("pid %d: unknown game build (known: %s), not patched", pid, known);
        return PATCH_WRONG_BUILD;
      }
      if (g_build != match) LOGI("patcher: game build %s", match->version);
      g_build = match;
      known = true;
    }

    // Everything below is written once the game's static init has run (it fills online_VersionConfigDomain from
    // the default, so the libraries the game starts with are in) and the linker is quiet. The game reads the
    // strings when it connects, long after that.
    char     cur[17];
    uint64_t name = 0;
    int32_t  disabled = 0, zero = 0;
    if (mem_read(pid, base + g_build->domain_var, cur, sizeof(cur)) || !cur[0]) continue;
    // OnlineResources_Disable: its static init stores the name pointer, then the default value.
    if (g_build->res_disable &&
        (mem_read(pid, base + g_build->res_disable, &name, sizeof(name)) || !name ||
         mem_read(pid, base + g_build->res_disable + 0x18, &disabled, sizeof(disabled))))
      continue;
    if (!linker_quiet(pid, base)) continue;
    if (!quiet) LOGI("patcher: the game's start is through, %ld ms after it was seen", waited / 1000);
    quiet = true;

    // A write can fail transiently when the page is not yet committed. Retry on the next poll rather than
    // aborting; a stuck target shows up as the "gave up" timeout below.
    bool all_written = true;
    for (int i = 0; i < 3 && all_written; i++) {
      int st = check(pid, base, &patches[i]);
      if (st == 1) continue;
      if (st != 0 || write_patch(pid, base, &patches[i])) {
        set_status("pid %d: writing %s not ready, retrying", pid, patches[i].what);
        all_written = false;
      } else {
        LOGI("patcher: %s -> %s", patches[i].what, patches[i].repl);
      }
    }
    if (!all_written) continue;

    size_t dn = strlen(g_cfg.patch_domain) + 1;
    if (!memcmp(cur, g_cfg.patch_domain, dn)) {
      LOGI("patcher: online_VersionConfigDomain = %s", g_cfg.patch_domain);
    } else if (!memcmp(cur, "config.hitman.io", 17)) {
      if (mem_write(pid, base + g_build->domain_var, g_cfg.patch_domain, dn)) {
        set_status("pid %d: writing online_VersionConfigDomain not ready, retrying", pid);
        continue;  // retry on the next poll
      }
      LOGI("patcher: online_VersionConfigDomain config.hitman.io -> %s", g_cfg.patch_domain);
    } else {
      cur[16] = '\0';
      LOGW("patcher: online_VersionConfigDomain is already \"%s\" (set elsewhere), leaving it", cur);
    }
    if (disabled) {
      if (mem_write(pid, base + g_build->res_disable + 0x18, &zero, sizeof(zero))) {
        set_status("pid %d: writing OnlineResources_Disable not ready, retrying", pid);
        continue;
      }
      LOGI("patcher: OnlineResources_Disable %d -> 0", disabled);
    }
    notify("HITMAN 3 online -> local server (%s)", g_cfg.patch_domain);
    set_status("pid %d patched, game uses http://%s", pid, g_cfg.patch_domain);
    *base_out = base;
    return PATCH_OK;
  }
  LOGW("patcher: pid %d not patched within %d s (online_VersionConfigDomain never initialised or a write kept "
       "failing)", pid, GIVE_UP_US / 1000000);
  set_status("pid %d: not patched within %d s", pid, GIVE_UP_US / 1000000);
  return PATCH_RETRY;
}

// Re-checks the three string sites of a patched process. A site back at its original bytes is
// written again; anything else is only reported.
static void verify_patch(pid_t pid, intptr_t base) {
  patch_t patches[3];
  build_patches(g_build, patches);
  for (int i = 0; i < 3; i++) {
    int st = check(pid, base, &patches[i]);
    if (st == 0) {
      LOGW("patcher: %s was back to its original bytes, writing it again", patches[i].what);
      if (write_patch(pid, base, &patches[i])) LOGE("patcher: rewriting %s failed", patches[i].what);
    } else if (st == -2) {
      LOGE("patcher: %s holds unexpected bytes after patching", patches[i].what);
    }
  }
}

#define MAX_ATTEMPTS 3

static void *patcher_main(void *arg) {
  (void)arg;
  bool was_stopped = false;
  pid_t    handled = -1;
  intptr_t base = 0;
  int      last_state = -1000, attempts = 0, ticks = 0, hook_errors = 0;
  bool     final = false;
  for (;;) {
    pid_t pid = find_game();
    if (pid <= 0) {
      if (handled > 0) diag_game(0, NULL);
      handled = -1;
      base = 0;
      usleep(500 * 1000);
      continue;
    }
    if (pid != handled) {  // a new game process
      if (handled > 0) diag_game(0, NULL);
      diag_sites_clear();
      diag_game(pid, g_title);
      handled = pid;
      base = 0;
      attempts = 0;
      final = false;
      last_state = -1000;
      hook_errors = 0;
      g_stall_since = 0;
      g_game_requests = http_game_requests();
    }
    if (g_game_stopped) {
      set_status("pid %d is suspended behind an app, waiting", pid);
      was_stopped = true;
      g_stall_since = 0;  // the game stands still behind the app: that is not a stall
      usleep(500 * 1000);
      continue;
    }
    if (was_stopped) {  // back in front: say the state again
      was_stopped = false;
      set_status("pid %d is back in front", pid);
      last_state = -1000;
    }
    // A patch that did not complete is tried again (a few times, a few seconds apart) instead
    // of leaving this process unpatched until the game restarts. A wrong build is never retried.
    if (!base && !final && attempts < MAX_ATTEMPTS) {
      attempts++;
      patch_rc_t rc = patch_process(pid, &base);
      if (rc == PATCH_WRONG_BUILD || rc == PATCH_GONE) {
        final = true;
      } else if (rc == PATCH_RETRY) {
        if (attempts < MAX_ATTEMPTS) {
          LOGW("patcher: attempt %d of %d on pid %d did not complete, retrying in 5 s", attempts, MAX_ATTEMPTS, pid);
          usleep(5 * 1000 * 1000);
        } else {
          LOGE("patcher: pid %d not patched after %d attempts; restart the game to try again", pid, MAX_ATTEMPTS);
          notify("HITMAN local server: game not patched, see server.log");
          set_status("pid %d: not patched after %d attempts", pid, MAX_ATTEMPTS);
        }
      }
    }
    if (base) {
      // A few tries: the reason is logged each time, and stubs that don't fit won't fit later either.
      if (hook_errors < 5 && psn_hooks(pid, base) < 0 && ++hook_errors == 5)
        notify("HITMAN local server: PSN bypass failed, see server.log");
      fix_signin(pid, base);
      entitlement_hook(pid, base);  // installs once the game binds the entitlement function
      if (++ticks % 50 == 0) verify_patch(pid, base);  // every ~5 s
    }
    // Follow the game's connection state so the log shows how far the online flow gets.
    int32_t state;
    bool have_state = base && mem_read(pid, base + g_build->online_state, &state, sizeof(state)) == 0;
    if (have_state) watch_stall(pid, base, state);
    if (have_state && state != last_state) {
      // Re-read what the config URL is built from, in case the game rewrote it after the patch.
      char scheme[12] = {0}, domain[33] = {0};
      mem_read(pid, base + g_build->scheme, scheme, sizeof(scheme) - 1);
      mem_read(pid, base + g_build->domain_var, domain, sizeof(domain) - 1);
      LOGI("patcher: game online state %d (%s), url base \"%s\" with \"%s\"", state, state_name(state), scheme,
           domain);
      set_status("pid %d patched for http://%s; online state %d (%s)", pid, g_cfg.patch_domain, state,
                 state_name(state));
      diag_set("onlineState", "%d %s", state, state_name(state));
      last_state = state;
    }
    // Quicker while the PSN stubs wait for the linker: the player's login follows within a second.
    usleep(base && g_cfg.psn_bypass && g_hooked_pid != pid && hook_errors == 0 ? POLL_US : 100 * 1000);
  }
  return NULL;
}

void patcher_start(void) {
  pthread_t th;
  if (pthread_create(&th, NULL, patcher_main, NULL) == 0) {
    pthread_detach(th);
    LOGI("patcher: watching for %s (domain %s)", g_cfg.title_id, g_cfg.patch_domain);
  } else {
    LOGE("patcher: cannot start thread");
  }
}

#endif
