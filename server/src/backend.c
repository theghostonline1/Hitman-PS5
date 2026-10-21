// Keeps the console's Peacock backend (hitman-qjs payload) running when upstream points at it:
// pings it every few seconds and, when it stops answering, asks Payload Manager to start it again
// (killing a hung instance first). So the user only needs hitman-server in the autoload list.
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "hs.h"

#define PM_PORT 8084
#ifndef HS_PM_PAYLOADS
#define HS_PM_PAYLOADS "/data/pldmgr/payloads"
#endif

static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;
static char g_state[160] = "not started";
static int  g_pid = -1;        // the backend's pid from its last ping
static int  g_starts;

// One HTTP/1.1 exchange on 127.0.0.1:port; returns the status (or -1) and the body in out.
static int http_local(int port, const char *method, const char *path, const char *extra, char *out, size_t n, int timeout_s) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {timeout_s, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in sa = {0};
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) { close(fd); return -1; }
  char req[1024];
  int l = snprintf(req, sizeof(req), "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%sContent-Length: 0\r\nConnection: close\r\n\r\n",
                   method, path, port, extra ? extra : "");
  if (send(fd, req, (size_t)l, 0) != l) { close(fd); return -1; }
  char buf[4096];
  size_t got = 0;
  for (;;) {
    ssize_t r = recv(fd, buf + got, sizeof(buf) - 1 - got, 0);
    if (r <= 0) break;
    got += (size_t)r;
    if (got >= sizeof(buf) - 1) break;
  }
  close(fd);
  buf[got] = 0;
  int status = -1;
  if (sscanf(buf, "HTTP/1.%*d %d", &status) != 1) return -1;
  const char *body = strstr(buf, "\r\n\r\n");
  if (out && n) snprintf(out, n, "%s", body ? body + 4 : "");
  return status;
}

static void set_state(const char *s) {
  pthread_mutex_lock(&g_lk);
  snprintf(g_state, sizeof(g_state), "%s", s);
  pthread_mutex_unlock(&g_lk);
}

// Payload Manager keeps an uploaded file's own name (hitman-qjs-0.4.0.elf from the release page,
// hitman-qjs.elf from the hub updater) and only drops the version from the folder name, so take the
// newest hitman-qjs*.elf in that folder. Payload Manager before 0.6 had no local/ level.
bool backend_find_qjs(char *out, size_t n) {
  static const char *const dirs[] = {HS_PM_PAYLOADS "/local/hitman-qjs", HS_PM_PAYLOADS "/hitman-qjs"};
  time_t best = -1;
  for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
    DIR *d = opendir(dirs[i]);
    if (!d) continue;
    struct dirent *e;
    while ((e = readdir(d))) {
      size_t l = strlen(e->d_name);
      if (l < 14 || strncasecmp(e->d_name, "hitman-qjs", 10) || strcasecmp(e->d_name + l - 4, ".elf") ||
          strchr(e->d_name, ' '))
        continue;
      char p[512];
      struct stat sb;
      snprintf(p, sizeof(p), "%s/%s", dirs[i], e->d_name);
      if (stat(p, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_mtime > best) {
        best = sb.st_mtime;
        snprintf(out, n, "%s", p);
      }
    }
    closedir(d);
  }
  return best >= 0;
}

static int pm(const char *method, const char *path) {
  char hdr[160];
  snprintf(hdr, sizeof(hdr), "X-PLDMGR-Request: 1\r\nOrigin: http://127.0.0.1:%d\r\n", PM_PORT);
  char body[512];
  return http_local(PM_PORT, method, path, hdr, body, sizeof(body), 10);
}

static void *watch(void *arg) {
  (void)arg;
  sleep(5);  // it may be in the autoload list too

  int down = 0;
  time_t last_start = 0;
  for (;;) {
    char body[256];
    // A booting backend already listens and answers once it is up (about 10 s), so wait long enough.
    int st = http_local(g_cfg.upstream_port, "GET", "/__qjs/ping", NULL, body, sizeof(body), 30);
    if (st == 200) {
      const char *p = strstr(body, "\"pid\":");
      if (p) g_pid = atoi(p + 6);
      if (down) LOGI("backend: hitman-qjs answers again (pid %d)", g_pid);
      down = 0;
      char s[160];
      snprintf(s, sizeof(s), "hitman-qjs running (pid %d)%s", g_pid, g_starts ? ", restarted by hitman-server" : "");
      set_state(s);
    } else {
      down++;
      if (down >= 2 && time(NULL) - last_start >= 45) {
        char elf[512];
        if (!backend_find_qjs(elf, sizeof(elf))) {
          set_state("hitman-qjs not answering and not installed in Payload Manager (local/hitman-qjs)");
          if (down == 2) LOGW("backend: hitman-qjs does not answer and there is no hitman-qjs*.elf in %s/local/hitman-qjs", HS_PM_PAYLOADS);
        } else {
          if (g_pid > 0) {  // it answered before: it is hung, not gone
            char q[64];
            snprintf(q, sizeof(q), "/process_kill?pid=%d", g_pid);
            LOGW("backend: hitman-qjs (pid %d) stopped answering, replacing it", g_pid);
            pm("POST", q);
            g_pid = -1;
            sleep(2);
          } else {
            LOGI("backend: hitman-qjs is not running, starting %s through Payload Manager", elf);
          }
          char q[600];
          snprintf(q, sizeof(q), "/loadpayload:%s", elf);
          int rc = pm("POST", q);
          last_start = time(NULL);
          g_starts++;
          set_state(rc == 200 ? "starting hitman-qjs" : "could not start hitman-qjs (Payload Manager did not accept)");
          if (rc != 200) LOGW("backend: Payload Manager answered %d to loadpayload", rc);
        }
      } else if (down >= 1) {
        set_state("hitman-qjs not answering");
      }
    }
    sleep(5);
  }
  return NULL;
}

bool backend_is_console(void) {
  bool local = !strncmp(g_cfg.upstream_host, "127.", 4) || !strcmp(g_cfg.upstream_host, "localhost");
  return g_cfg.upstream[0] && local && g_cfg.upstream_port == HS_QJS_PORT;
}

void backend_watch_start(void) {
  if (!backend_is_console() || !g_cfg.backend_watch) return;
  pthread_t th;
  if (pthread_create(&th, NULL, watch, NULL) == 0) pthread_detach(th);
}

void backend_status(char *out, size_t n) {
  pthread_mutex_lock(&g_lk);
  snprintf(out, n, "%s", g_state);
  pthread_mutex_unlock(&g_lk);
}
