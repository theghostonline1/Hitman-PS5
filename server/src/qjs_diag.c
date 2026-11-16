// hitman-qjs's part of the console app's report: its log and data files, read from its data folder
// (the working directory of both qjs_main.c and qjs_test_main.c). Loopback only, answered in C so a
// wedged Peacock still hands over its log.
//   GET /__log?which=previous&tail=bytes   server.log (or server.log.1)
//   GET /__file?name=<relative>&tail=bytes  a file under the data folder, e.g. ps5/ps5pkg-status.json
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define QD_TAIL_DEFAULT (256 * 1024)
#define QD_TAIL_MAX (1024 * 1024)

static void qd_param(const char *url, const char *key, char *out, size_t n) {
  out[0] = 0;
  const char *q = strchr(url, '?');
  size_t klen = strlen(key);
  for (const char *p = q ? q + 1 : NULL; p && *p;) {
    const char *amp = strchr(p, '&');
    size_t len = amp ? (size_t)(amp - p) : strlen(p);
    if (len > klen && !strncmp(p, key, klen) && p[klen] == '=') {
      size_t o = 0;
      for (size_t i = klen + 1; i < len && o + 1 < n; i++) {
        if (p[i] == '%' && i + 2 < len) {
          char hex[3] = {p[i + 1], p[i + 2], 0};
          out[o++] = (char)strtol(hex, NULL, 16);
          i += 2;
        } else {
          out[o++] = p[i] == '+' ? ' ' : p[i];
        }
      }
      out[o] = 0;
      return;
    }
    p = amp ? amp + 1 : NULL;
  }
}

static void qd_send(int fd, int status, const char *type, const char *body, size_t len, long long size) {
  char head[320];
  int hl = snprintf(head, sizeof(head),
                    "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nX-File-Size: %lld\r\nConnection: close\r\n\r\n",
                    status, status == 200 ? "OK" : status == 403 ? "Forbidden" : status == 400 ? "Bad Request" : "Not Found",
                    type, len, size);
  send(fd, head, (size_t)hl, 0);
  for (size_t off = 0; off < len;) {
    ssize_t w = send(fd, body + off, len - off, 0);
    if (w <= 0) break;
    off += (size_t)w;
  }
}

static void qd_tail(int fd, const char *path, size_t tail) {
  FILE *f = fopen(path, "rb");
  if (!f) { static const char NF[] = "not found\n"; qd_send(fd, 404, "text/plain", NF, sizeof(NF) - 1, -1); return; }
  fseek(f, 0, SEEK_END);
  long long size = ftell(f);
  long long from = size > (long long)tail ? size - (long long)tail : 0;
  fseek(f, (long)from, SEEK_SET);
  size_t want = (size_t)(size - from);
  char *buf = malloc(want + 1);
  size_t got = buf ? fread(buf, 1, want, f) : 0;
  fclose(f);
  qd_send(fd, 200, "text/plain; charset=utf-8", buf ? buf : "", got, size);
  free(buf);
}

// 1 when url was one of these routes (the connection is answered, not closed).
int qjs_diag_route(int fd, const char *method, const char *url, const char *peer) {
  if (strncmp(url, "/__log", 6) && strncmp(url, "/__file", 7)) return 0;
  if (strcmp(method, "GET")) return 0;
  if (strcmp(peer, "127.0.0.1")) {
    static const char NO[] = "console only\n";
    qd_send(fd, 403, "text/plain", NO, sizeof(NO) - 1, -1);
    return 1;
  }
  char v[512], path[600];
  qd_param(url, "tail", v, sizeof(v));
  size_t tail = v[0] ? (size_t)strtoul(v, NULL, 10) : QD_TAIL_DEFAULT;
  if (!tail || tail > QD_TAIL_MAX) tail = QD_TAIL_MAX;
  if (!strncmp(url, "/__log", 6)) {
    qd_param(url, "which", v, sizeof(v));
    snprintf(path, sizeof(path), "server.log%s", !strcmp(v, "previous") ? ".1" : !strcmp(v, "older") ? ".2" : "");
  } else {
    qd_param(url, "name", v, sizeof(v));
    if (!v[0] || v[0] == '/' || strstr(v, "..")) {
      static const char BAD[] = "name: a path under the data folder\n";
      qd_send(fd, 400, "text/plain", BAD, sizeof(BAD) - 1, -1);
      return 1;
    }
    snprintf(path, sizeof(path), "%s", v);
  }
  qd_tail(fd, path, tail);
  return 1;
}
