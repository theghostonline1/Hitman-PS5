// Peacock's player profiles on this console: hitman-qjs keeps them in /data/hitman-qjs/userdata,
// users/<profile id>.json, and links each PSN account to one in psnids/<account id>.json (the file
// holds just the profile id; Peacock reads it on every login).
//
// When the game logs in with an account that has no link, Peacock quietly makes a new, empty
// profile (server.log 12-13: a launch that logged in with the patcher's fallback account got one,
// and two hours of play went there). This file notices that happening and lets the player link the
// account back to the profile they meant:
//   GET  /admin/profiles                          the profiles (level, XP, last saved) and the links
//   POST /admin/relink?account=<id>&profile=<id>  points an account at an existing profile
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "hs.h"
#include "diag.h"

#define QJS_USERDATA "/data/hitman-qjs/userdata"

// The userdata folder of the Peacock this server forwards to, when it is on this console.
// HS_PEACOCK_USERDATA points elsewhere (tests on a computer).
static const char *userdata_dir(void) {
  const char *e = getenv("HS_PEACOCK_USERDATA");
  if (e && *e) return e;
  return backend_is_console() ? QJS_USERDATA : NULL;
}

static bool is_uuid(const char *s) {
  if (strlen(s) != 36) return false;
  for (int i = 0; i < 36; i++) {
    char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
    } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

static bool is_account(const char *s) {
  size_t n = strlen(s);
  if (!n || n > 20) return false;
  for (; *s; s++)
    if (*s < '0' || *s > '9') return false;
  return true;
}

// Profile ids in users/ (files named <uuid>.json).
static int list_profiles(const char *ud, char ids[][37], int max) {
  char dir[700];
  snprintf(dir, sizeof(dir), "%s/users", ud);
  DIR *d = opendir(dir);
  if (!d) return 0;
  int n = 0;
  for (struct dirent *e; (e = readdir(d)) && n < max;) {
    size_t len = strlen(e->d_name);
    if (len != 41 || strcmp(e->d_name + 36, ".json")) continue;
    char id[37];
    memcpy(id, e->d_name, 36);
    id[36] = '\0';
    if (is_uuid(id)) memcpy(ids[n++], id, 37);
  }
  closedir(d);
  return n;
}

bool profiles_snapshot(char *out, size_t n) {
  const char *ud = userdata_dir();
  if (!ud || !n) return false;
  static char ids[128][37];
  int count = list_profiles(ud, ids, 128);
  size_t o = 0;
  out[0] = '\0';
  for (int i = 0; i < count && o + 38 < n; i++) o += (size_t)snprintf(out + o, n - o, "%s\n", ids[i]);
  return true;
}

// The unique_name claim (Peacock's profile id) of a JWT, without checking its signature.
static bool token_profile(const char *jwt, char out[37]) {
  const char *a = strchr(jwt, '.');
  const char *b = a ? strchr(a + 1, '.') : NULL;
  if (!b || b - a - 1 > 4000) return false;
  static const char *const ALPHA = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  char json[3100];
  size_t o = 0;
  uint32_t acc = 0;
  int bits = 0;
  for (const char *p = a + 1; p < b && o + 1 < sizeof(json); p++) {
    const char *k = strchr(ALPHA, *p == '+' ? '-' : *p == '/' ? '_' : *p);
    if (*p == '=' || !k || !*p) break;
    acc = (acc << 6) | (uint32_t)(k - ALPHA);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      json[o++] = (char)((acc >> bits) & 0xff);
    }
  }
  json[o] = '\0';
  json_error_t err;
  json_t *j = json_loads(json, 0, &err);
  const char *u = json_string_value(json_object_get(j, "unique_name"));
  bool ok = u && is_uuid(u);
  if (ok) snprintf(out, 37, "%s", u);
  json_decref(j);
  return ok;
}

typedef struct {
  long long level, xp;
  time_t    modified;
} profile_info_t;

static bool profile_info(const char *ud, const char *id, profile_info_t *pi) {
  char path[800];
  snprintf(path, sizeof(path), "%s/users/%s.json", ud, id);
  struct stat st;
  if (stat(path, &st) != 0) return false;
  memset(pi, 0, sizeof(*pi));
  pi->level = pi->xp = -1;
  pi->modified = st.st_mtime;
  json_error_t err;
  json_t *j = json_load_file(path, 0, &err);
  json_t *xp = json_object_get(json_object_get(json_object_get(j, "Extensions"), "progression"), "PlayerProfileXP");
  if (json_is_integer(json_object_get(xp, "ProfileLevel"))) pi->level = json_integer_value(json_object_get(xp, "ProfileLevel"));
  if (json_is_number(json_object_get(xp, "Total"))) pi->xp = (long long)json_number_value(json_object_get(xp, "Total"));
  json_decref(j);
  return true;
}

static void when(time_t t, char *out, size_t n) {
  struct tm tmv;
  gmtime_r(&t, &tmv);
  strftime(out, n, "%Y-%m-%d %H:%M UTC", &tmv);
}

void profiles_after_login(const char *psn_account, const char *access_token, const char *before) {
  const char *ud = userdata_dir();
  char id[37];
  if (!ud || !token_profile(access_token, id) || strstr(before, id)) return;  // a profile it had before
  if (!before[0]) {
    LOGI("profiles: PSN account %s got profile %s, the first on this console", psn_account, id);
    return;
  }
  // A new profile while others exist: name the most recently saved other one, the likely intended.
  static char ids[128][37];
  int n = list_profiles(ud, ids, 128);
  const char *best = NULL;
  profile_info_t best_pi = {0}, pi;
  for (int i = 0; i < n; i++) {
    if (!strcmp(ids[i], id) || !profile_info(ud, ids[i], &pi)) continue;
    if (!best || pi.modified > best_pi.modified) { best = ids[i]; best_pi = pi; }
  }
  if (!best) return;
  char saved[40], level[32] = "";
  when(best_pi.modified, saved, sizeof(saved));
  if (best_pi.level >= 0) snprintf(level, sizeof(level), "level %lld, ", best_pi.level);
  LOGW("profiles: PSN account %s was given a NEW, empty profile %s. This console also has profile %s (%slast saved %s). "
       "If that one is yours: POST /admin/relink?account=%s&profile=%s, then restart the game",
       psn_account, id, best, level, saved, psn_account, best);
  // The app's Server tab lists these (240 characters at most).
  diag_warn("This login got a new, empty profile. Your earlier profile %.8s (%slast saved %s) is still there: "
            "relink it with /admin/relink (README, Troubleshooting)", best, level, saved);
  notify("HITMAN: this login got a new, empty profile. Your earlier profile is still there, see the server's warnings");
}

void profiles_list(http_req_t *req, http_res_t *res) {
  if (strcmp(req->method, "GET")) {
    http_res_error(res, 405, "method_not_allowed", "GET only");
    return;
  }
  const char *ud = userdata_dir();
  if (!ud) {
    http_res_error(res, 404, "no_local_profiles", "Peacock does not run on this console (upstream is elsewhere)");
    return;
  }
  json_t *profiles = json_array(), *links = json_array();
  static char ids[128][37];
  int n = list_profiles(ud, ids, 128);
  for (int i = 0; i < n; i++) {
    profile_info_t pi;
    if (!profile_info(ud, ids[i], &pi)) continue;
    char saved[40];
    when(pi.modified, saved, sizeof(saved));
    json_array_append_new(profiles, json_pack("{s:s, s:I, s:I, s:s}", "id", ids[i], "level", (json_int_t)pi.level, "xp",
                                              (json_int_t)pi.xp, "lastSaved", saved));
  }
  char dir[700];
  snprintf(dir, sizeof(dir), "%s/psnids", ud);
  DIR *d = opendir(dir);
  if (d) {
    for (struct dirent *e; (e = readdir(d));) {
      size_t len = strlen(e->d_name);
      if (len < 6 || len > 25 || strcmp(e->d_name + len - 5, ".json")) continue;
      char account[24], path[800], prof[64] = "";
      snprintf(account, sizeof(account), "%.*s", (int)(len - 5), e->d_name);
      if (!is_account(account)) continue;
      snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
      FILE *f = fopen(path, "r");
      if (!f) continue;
      size_t got = fread(prof, 1, sizeof(prof) - 1, f);
      fclose(f);
      prof[got] = '\0';
      prof[strcspn(prof, " \r\n\"")] = '\0';
      json_array_append_new(links, json_pack("{s:s, s:s}", "psnAccount", account, "profile", prof));
    }
    closedir(d);
  }
  http_res_json(res, 200, json_pack("{s:s, s:o, s:o}", "userdata", ud, "profiles", profiles, "psnLinks", links));
}

void profiles_relink(http_req_t *req, http_res_t *res) {
  if (strcmp(req->method, "POST")) {
    http_res_error(res, 405, "method_not_allowed", "POST only");
    return;
  }
  const char *ud = userdata_dir();
  if (!ud) {
    http_res_error(res, 404, "no_local_profiles", "Peacock does not run on this console (upstream is elsewhere)");
    return;
  }
  char account[32] = "", profile[64] = "";
  http_form_get(req->query, "account", account, sizeof(account));
  http_form_get(req->query, "profile", profile, sizeof(profile));
  if (!is_account(account) || !is_uuid(profile)) {
    http_res_error(res, 400, "invalid_request", "account=<PSN account id, digits> and profile=<profile id> are required");
    return;
  }
  char path[800], tmp[820];
  struct stat st;
  snprintf(path, sizeof(path), "%s/users/%s.json", ud, profile);
  if (stat(path, &st) != 0) {
    http_res_error(res, 404, "no_such_profile", "that profile id is not in userdata/users");
    return;
  }
  // The link as it was, kept under this server's data folder (not in psnids, which Peacock reads).
  snprintf(path, sizeof(path), "%s/psnids/%s.json", ud, account);
  char previous[64] = "";
  FILE *f = fopen(path, "r");
  if (f) {
    size_t got = fread(previous, 1, sizeof(previous) - 1, f);
    fclose(f);
    previous[got] = '\0';
    previous[strcspn(previous, " \r\n\"")] = '\0';
    char dir[700], stamp[32], keep[900];
    time_t t = time(NULL);
    struct tm tmv;
    gmtime_r(&t, &tmv);
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv);
    snprintf(dir, sizeof(dir), "%s/relinks", g_cfg.data_dir);
    mkdir(dir, 0755);
    snprintf(keep, sizeof(keep), "%s/psn-%s-%s.json", dir, account, stamp);
    FILE *k = fopen(keep, "w");
    if (k) {
      fputs(previous, k);
      fclose(k);
    }
  }
  char dir[700];
  snprintf(dir, sizeof(dir), "%s/psnids", ud);
  mkdir(dir, 0755);
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  f = fopen(tmp, "w");
  bool written = f && fputs(profile, f) >= 0;
  if (f && fclose(f) != 0) written = false;
  if (!written || rename(tmp, path) != 0) {
    int e = errno;
    remove(tmp);
    http_res_error(res, 500, "write_failed", strerror(e));
    return;
  }
  LOGI("profiles: PSN account %s relinked to profile %s (was %s); restart the game to log in with it", account, profile,
       previous[0] ? previous : "none");
  http_res_json(res, 200, json_pack("{s:b, s:s, s:s, s:s, s:s}", "ok", 1, "psnAccount", account, "profile", profile, "previous",
                                    previous, "next", "restart the game"));
}
