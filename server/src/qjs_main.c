// HITMAN PS5 QuickJS backend payload: boots the embedded Peacock bundle (qjs_host.c) and serves
// HTTP on a port, so the hitman-server payload can proxy to it. No PC, no Node. One ELF: the shim
// and chunk0.js are built in (qjs_embed.h / tools/embed_js.py). Data lives under /data/hitman-qjs.
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdbool.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "qjs_embed.h"

int qjs_diag_route(int fd, const char *method, const char *url, const char *peer);

void log_msg(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGI(...) log_msg(1, __VA_ARGS__)
#define LOGW(...) log_msg(2, __VA_ARGS__)

int  qjs_boot(const char *js_dir, const char *bundle, const char *root);
void qjs_pump(void);
void qjs_signal(const char *name);
int  qjs_next_timer_ms(void);
int  qjs_exit_requested(int *code);
void qjs_set_embedded(const embedded_js *tab);
int  qjs_dispatch(const char *method, const char *url, const char *headers_json,
                  const unsigned char *body, size_t body_len, const char *remote,
                  int *status, char **out_headers_json, unsigned char **out_body, size_t *out_body_len);

// PS5 notification (same shape used across these payloads).
typedef struct { char pad0[0x10]; int type; char pad1[0x2c]; char message[3075]; } notify_req_t;
int sceKernelSendNotificationRequest(int, notify_req_t *, size_t, int);
static void notify(const char *fmt, ...) {
  notify_req_t r; memset(&r, 0, sizeof(r));
  va_list ap; va_start(ap, fmt); vsnprintf(r.message, sizeof(r.message) - 1, fmt, ap); va_end(ap);
  sceKernelSendNotificationRequest(0, &r, sizeof(r), 0);
}

#define DATA_DIR "/data/hitman-qjs"
#ifndef HQ_VERSION
#define HQ_VERSION "0.5.5"
#endif
#define DEFAULT_PORT 8411

static void json_escape(const char *s, char *out, size_t cap) {
  size_t o = 0;
  for (; *s && o + 7 < cap; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = c; }
    else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
    else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
    else if (c == '\t') { out[o++] = '\\'; out[o++] = 't'; }
    else if (c < 0x20) { o += (size_t)snprintf(out + o, cap - o, "\\u%04x", c); }
    else out[o++] = (char)c;
  }
  out[o] = 0;
}

static int read_line(int fd, char *buf, int cap) {
  int n = 0;
  while (n < cap - 1) { char c; ssize_t r = recv(fd, &c, 1, 0); if (r <= 0) return n ? n : -1; buf[n++] = c; if (c == '\n') break; }
  buf[n] = 0; return n;
}

// Peacock's data files ship inside the ELF; write them under DATA_DIR when the set changed (a new
// build). Only resources/ and webui/ are touched, never the player's data.
static int mkdirs_for(const char *path) {
  char tmp[1024];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
  return 0;
}

static int install_files(void) {
  char marker[512], have[64] = "";
  snprintf(marker, sizeof(marker), "%s/resources/.files-id", DATA_DIR);
  FILE *f = fopen(marker, "r");
  if (f) { if (!fgets(have, sizeof(have), f)) have[0] = 0; fclose(f); have[strcspn(have, "\r\n")] = 0; }
  if (!strcmp(have, EMBEDDED_FILES_ID)) return 0;
  int n = 0;
  for (const embedded_file *e = EMBEDDED_FILES; e->path; e++, n++) {
    char dst[1024], tmp[1100];
    snprintf(dst, sizeof(dst), "%s/%s", DATA_DIR, e->path);
    snprintf(tmp, sizeof(tmp), "%s.new", dst);
    mkdirs_for(dst);
    FILE *o = fopen(tmp, "wb");
    if (!o) { LOGW("cannot write %s", tmp); return -1; }
    size_t len = (size_t)(e->end - e->start);
    if (fwrite(e->start, 1, len, o) != len) { fclose(o); LOGW("short write %s", tmp); return -1; }
    fflush(o);
    fsync(fileno(o));
    fclose(o);
    if (rename(tmp, dst) != 0) { LOGW("cannot replace %s", dst); return -1; }
  }
  f = fopen(marker, "w");
  if (f) { fprintf(f, "%s\n", EMBEDDED_FILES_ID); fclose(f); }
  LOGI("installed %d Peacock data files (set %s)", n, EMBEDDED_FILES_ID);
  return 0;
}

// An empty .json under userdata (the console went off mid-write) stops Peacock's bootstrap with
// "Unexpected end of JSON input" every time, so the game can't connect at all. Move such files
// aside as <name>.empty: Peacock then makes a fresh one and starts.
static int set_aside_empty_json(const char *dir, int depth) {
  DIR *d = opendir(dir);
  if (!d) return 0;
  int n = 0;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    struct stat st;
    if (stat(p, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) { if (depth < 4) n += set_aside_empty_json(p, depth + 1); continue; }
    size_t len = strlen(e->d_name);
    if (!S_ISREG(st.st_mode) || st.st_size != 0 || len < 6 || strcmp(e->d_name + len - 5, ".json")) continue;
    char to[1100];
    snprintf(to, sizeof(to), "%s.empty", p);
    if (rename(p, to) == 0) { LOGW("%s was empty (cut off by a crash?), moved it to %s", p, to); n++; }
  }
  closedir(d);
  return n;
}

// ---------------------------------------------------------------- userdata backups
// A copy of userdata (profiles, the account -> profile links) is made each time the backend starts,
// under backups/userdata-<UTC time>, and the newest BACKUP_KEEP are kept. A profile that was replaced
// or went to another account id (server.log 12-13) can then be put back by copying it over.
#define BACKUP_KEEP 10
#define BACKUP_MAX_BYTES (64L * 1024 * 1024)  // skip the copy when userdata is unexpectedly large

static long tree_bytes(const char *dir, int depth) {
  DIR *d = opendir(dir);
  if (!d) return 0;
  long total = 0;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
    struct stat st;
    if (stat(p, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) { if (depth < 6) total += tree_bytes(p, depth + 1); }
    else if (S_ISREG(st.st_mode)) total += (long)st.st_size;
  }
  closedir(d);
  return total;
}

static int copy_file(const char *from, const char *to) {
  FILE *in = fopen(from, "rb");
  if (!in) return -1;
  FILE *out = fopen(to, "wb");
  if (!out) { fclose(in); return -1; }
  char buf[16384];
  size_t n;
  int rc = 0;
  while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
    if (fwrite(buf, 1, n, out) != n) { rc = -1; break; }
  if (ferror(in)) rc = -1;
  fclose(in);
  if (fclose(out) != 0) rc = -1;
  return rc;
}

// Copies the contents of from into the existing directory to.
static int copy_tree(const char *from, const char *to, int depth) {
  DIR *d = opendir(from);
  if (!d) return -1;
  int rc = 0;
  struct dirent *e;
  while ((e = readdir(d)) && !rc) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char a[1024], b[1024];
    snprintf(a, sizeof(a), "%s/%s", from, e->d_name);
    snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
    struct stat st;
    if (stat(a, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) { if (depth < 6) rc = mkdir(b, 0755) == 0 ? copy_tree(a, b, depth + 1) : -1; }
    else if (S_ISREG(st.st_mode)) rc = copy_file(a, b);
  }
  closedir(d);
  return rc;
}

static void remove_tree(const char *dir, int depth) {
  DIR *d = opendir(dir);
  if (d) {
    struct dirent *e;
    while ((e = readdir(d))) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      char p[1024];
      snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
      struct stat st;
      if (lstat(p, &st) != 0) continue;
      if (S_ISDIR(st.st_mode)) { if (depth < 7) remove_tree(p, depth + 1); }
      else unlink(p);
    }
    closedir(d);
  }
  rmdir(dir);
}

static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// Removes the oldest userdata-* backups beyond BACKUP_KEEP (the names sort by time).
static void prune_backups(const char *root) {
  DIR *d = opendir(root);
  if (!d) return;
  char *names[256];
  int n = 0;
  struct dirent *e;
  while ((e = readdir(d)) && n < 256)
    if (!strncmp(e->d_name, "userdata-", 9)) names[n++] = strdup(e->d_name);
  closedir(d);
  qsort(names, (size_t)n, sizeof(names[0]), cmp_names);
  for (int i = 0; i < n; i++) {
    if (names[i] && i < n - BACKUP_KEEP) {
      char p[1024];
      snprintf(p, sizeof(p), "%s/%s", root, names[i]);
      remove_tree(p, 0);
    }
    free(names[i]);
  }
}

static void backup_userdata(void) {
  const char *src = DATA_DIR "/userdata", *root = DATA_DIR "/backups";
  char users[600];
  snprintf(users, sizeof(users), "%s/users", src);
  DIR *u = opendir(users);
  if (!u) return;  // no profiles yet
  bool any = false;
  for (struct dirent *e; (e = readdir(u));) if (strstr(e->d_name, ".json")) { any = true; break; }
  closedir(u);
  if (!any) return;
  long bytes = tree_bytes(src, 0);
  if (bytes > BACKUP_MAX_BYTES) {
    LOGW("userdata is %ld bytes, larger than expected; no backup made this start", bytes);
    return;
  }
  mkdir(root, 0755);
  char stamp[32], dst[600];
  time_t t = time(NULL);
  struct tm tmv;
  gmtime_r(&t, &tmv);
  strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv);
  // A name of our own: a second start within the same second gets a suffix, never an existing copy.
  snprintf(dst, sizeof(dst), "%s/userdata-%s", root, stamp);
  for (int i = 1; mkdir(dst, 0755) != 0; i++) {
    if (i > 20) {
      LOGW("cannot create a backup folder under %s; no backup made this start", root);
      return;
    }
    snprintf(dst, sizeof(dst), "%s/userdata-%s-%d", root, stamp, i);
  }
  if (copy_tree(src, dst, 0) != 0) {
    LOGW("backing up userdata to %s failed; removing the partial copy", dst);
    remove_tree(dst, 0);
    return;
  }
  LOGI("userdata backed up to %s (%ld bytes)", dst, bytes);
  prune_backups(root);
}

static volatile sig_atomic_t g_sig;
static int g_lan_full;  // /data/hitman-qjs/config.ini lan_access = full: the LAN may use Peacock too

static void load_config(void) {
  FILE *f = fopen(DATA_DIR "/config.ini", "r");
  if (!f) return;
  char line[256];
  while (fgets(line, sizeof(line), f)) {
    char k[64], v[64];
    if (sscanf(line, " %63[a-z_] = %63s", k, v) == 2 && !strcmp(k, "lan_access")) g_lan_full = !strcmp(v, "full");
  }
  fclose(f);
}

static void handle_conn(int fd, const char *peer) {
  char line[8192];
  int n = read_line(fd, line, sizeof(line));
  if (n <= 0) { close(fd); return; }
  char method[16] = "", url[4096] = "";
  sscanf(line, "%15s %4095s", method, url);
  // The console app's report: the log and data files, answered without JS (qjs_diag.c).
  if (!strcmp(method, "GET") && (!strncmp(url, "/__log", 6) || !strncmp(url, "/__file", 7))) {
    char drain[8192];
    for (;;) { int k = read_line(fd, drain, sizeof(drain)); if (k <= 0 || !strcmp(drain, "\r\n") || !strcmp(drain, "\n")) break; }
    qjs_diag_route(fd, method, url, peer);
    close(fd);
    return;
  }
  // Liveness for hitman-server's watchdog, answered without JS (pid lets it kill a wedged one).
  if (!strcmp(method, "GET") && !strcmp(url, "/__qjs/ping")) {
    char b[160], r[320];
    int bl = snprintf(b, sizeof(b), "{\"ok\":true,\"name\":\"hitman-qjs\",\"version\":\"%s\",\"pid\":%d}", HQ_VERSION, (int)getpid());
    int rl = snprintf(r, sizeof(r), "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s", bl, b);
    send(fd, r, (size_t)rl, 0);
    close(fd);
    return;
  }
  // Game traffic comes from hitman-server on this console. Unless lan_access = full, other
  // machines only get /__qjs/ping (answered above).
  if (!g_lan_full && strcmp(peer, "127.0.0.1")) {
    static const char MSG[] = "Peacock on this console is local only (lan_access = health).\n";
    char drain[8192], r[256];
    for (;;) { int k = read_line(fd, drain, sizeof(drain)); if (k <= 0 || !strcmp(drain, "\r\n") || !strcmp(drain, "\n")) break; }
    int rl = snprintf(r, sizeof(r), "HTTP/1.1 403 Forbidden\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", sizeof(MSG) - 1, MSG);
    send(fd, r, (size_t)rl, 0);
    close(fd);
    return;
  }
  // A newer build asks this one to save and exit before it takes the port (loopback only).
  if (!strcmp(method, "POST") && !strcmp(url, "/__qjs/shutdown") && !strcmp(peer, "127.0.0.1")) {
    static const char R[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
    send(fd, R, sizeof(R) - 1, 0);
    close(fd);
    LOGI("shutdown requested by a newer instance");
    g_sig = SIGTERM;
    return;
  }
  char hdrs[16384] = "{";
  size_t ho = 1; int first = 1; long content_length = 0; int keep_alive = 0;
  for (;;) {
    n = read_line(fd, line, sizeof(line));
    if (n <= 0) break;
    if (!strcmp(line, "\r\n") || !strcmp(line, "\n")) break;
    char *colon = strchr(line, ':'); if (!colon) continue;
    *colon = 0; char *key = line, *val = colon + 1;
    while (*val == ' ') val++;
    char *end = val + strlen(val);
    while (end > val && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
    for (char *q = key; *q; q++) *q = (char)tolower((unsigned char)*q);
    if (!strcmp(key, "content-length")) content_length = atol(val);
    if (!strcmp(key, "connection") && strstr(val, "eep-alive")) keep_alive = 1;
    char kesc[512], vesc[8192];
    json_escape(key, kesc, sizeof(kesc)); json_escape(val, vesc, sizeof(vesc));
    ho += (size_t)snprintf(hdrs + ho, sizeof(hdrs) - ho, "%s\"%s\":\"%s\"", first ? "" : ",", kesc, vesc);
    first = 0;
  }
  snprintf(hdrs + ho, sizeof(hdrs) - ho, "}");
  unsigned char *body = NULL;
  if (content_length > 0 && content_length < 64 * 1024 * 1024) {
    body = malloc((size_t)content_length);
    long got = 0;
    while (got < content_length) { ssize_t r = recv(fd, body + got, (size_t)(content_length - got), 0); if (r <= 0) break; got += r; }
    content_length = got;
  }
  int status = 500; char *rhdrs = NULL; unsigned char *rbody = NULL; size_t rlen = 0;
  struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  qjs_dispatch(method, url, hdrs, body, content_length > 0 ? (size_t)content_length : 0, peer,
               &status, &rhdrs, &rbody, &rlen);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
  char shown[160]; snprintf(shown, sizeof(shown), "%s", url); char *q = strchr(shown, '?'); if (q) *q = 0;
  if (status >= 500 || ms > 3000) LOGW("%s %s %s -> %d (%ld ms, %zu bytes)", peer, method, shown, status, ms, rlen);
  else LOGI("%s %s %s -> %d (%ld ms, %zu bytes)", peer, method, shown, status, ms, rlen);
  free(body);
  int is_head = strcasecmp(method, "HEAD") == 0;
  char head[256];
  int hl = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\n", status,
                    status == 200 ? "OK" : status == 404 ? "Not Found" : status == 204 ? "No Content" : status == 500 ? "Internal Server Error" : "OK");
  send(fd, head, (size_t)hl, 0);
  if (rhdrs && *rhdrs) send(fd, rhdrs, strlen(rhdrs), 0);
  int has_cl = rhdrs && (strstr(rhdrs, "\nContent-Length:") || strstr(rhdrs, "\ncontent-length:") ||
                         !strncasecmp(rhdrs, "Content-Length:", 15) || !strncasecmp(rhdrs, "content-length:", 15));
  char tail[128];
  int tl = has_cl ? snprintf(tail, sizeof(tail), "Connection: %s\r\n\r\n", keep_alive ? "keep-alive" : "close")
                  : snprintf(tail, sizeof(tail), "Content-Length: %zu\r\nConnection: %s\r\n\r\n", rlen, keep_alive ? "keep-alive" : "close");
  send(fd, tail, (size_t)tl, 0);
  if (rbody && rlen && !is_head) send(fd, rbody, rlen, 0);
  free(rhdrs); free(rbody);
  close(fd);
}

static void on_signal(int s) { g_sig = s; }

static void ask_previous_to_stop(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return;
  struct timeval tv = {3, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  struct sockaddr_in sa = {0};
  sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
    static const char Q[] = "POST /__qjs/shutdown HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    char buf[128];
    if (send(fd, Q, sizeof(Q) - 1, 0) > 0) (void)recv(fd, buf, sizeof(buf), 0);
  }
  close(fd);
}

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, on_signal);
  int port = argc > 1 ? atoi(argv[1]) : (getenv("PORT") ? atoi(getenv("PORT")) : DEFAULT_PORT);
  mkdir("/data", 0755);
  mkdir(DATA_DIR, 0755);
  load_config();
  if (chdir(DATA_DIR) != 0) { notify("HITMAN QuickJS: cannot use %s", DATA_DIR); return 1; }
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in sa = {0};
  sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = htonl(INADDR_ANY);
  int bound = 0;
  for (int attempt = 0; attempt < 150 && !bound; attempt++) {  // up to ~15 s for the old one to save
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) { bound = 1; break; }
    if (attempt == 0) { LOGI("port %d in use, asking the running backend to stop", port); ask_previous_to_stop(port); }
    usleep(100 * 1000);
  }
  if (!bound) { LOGW("port %d unavailable", port); notify("HITMAN QuickJS: port %d unavailable", port); return 1; }
  // Listen before booting: requests that arrive meanwhile (the game, hitman-server's watchdog ping)
  // wait in the backlog instead of being refused.
  listen(fd, 64);
  if (install_files() != 0) notify("HITMAN QuickJS: could not write Peacock's data files, see server.log");
  backup_userdata();
  set_aside_empty_json(DATA_DIR "/userdata", 0);
  qjs_set_embedded(EMBEDDED_JS);
  LOGI("hitman-qjs %s booting Peacock (QuickJS) in %s", HQ_VERSION, DATA_DIR);
  if (qjs_boot(".", "chunk0.js", DATA_DIR) != 0) { notify("HITMAN QuickJS: backend failed to boot, see klog"); return 1; }
  LOGI("listening on 0.0.0.0:%d", port);
  notify("HITMAN 3 QuickJS backend on port %d (no PC needed)", port);
  int code = 0; long stop = 0;
  for (;;) {
    if (g_sig && !stop) { g_sig = 0; qjs_signal("SIGTERM"); stop = 1; }
    if (qjs_exit_requested(&code)) break;
    int t = qjs_next_timer_ms();
    if (t < 0 || t > 200) t = 200;
    struct pollfd p = { fd, POLLIN, 0 };
    int r = poll(&p, 1, t);
    if (r > 0 && (p.revents & POLLIN)) {
      struct sockaddr_in ca; socklen_t cl = sizeof(ca);
      int c = accept(fd, (struct sockaddr *)&ca, &cl);
      if (c >= 0) { int o2 = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &o2, sizeof(o2));
        char peer[64]; inet_ntop(AF_INET, &ca.sin_addr, peer, sizeof(peer)); handle_conn(c, peer); }
    }
    qjs_pump();
    if (stop && ++stop > 60) break;
  }
  close(fd);
  return code;
}
