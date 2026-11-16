// Standalone HITMAN backend for Mac testing: boots the QuickJS+Peacock stack (qjs_host.c) and
// serves HTTP on $PORT so tests/ps5_peacock_e2e.py (and later a local-vs-mac diff) can hit it
// exactly like the console payload will. Build with QJS_HOST_STANDALONE.
//
//   qjs-hitman <js_dir> <chunk0.js> <runtime_dir>     PORT / HOST from env (default 8411 / 0.0.0.0)
#include <arpa/inet.h>
#include <ctype.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int qjs_boot(const char *js_dir, const char *bundle, const char *root);
void qjs_pump(void);
void qjs_signal(const char *name);
int qjs_next_timer_ms(void);
int qjs_exit_requested(int *code);
int qjs_dispatch(const char *method, const char *url, const char *headers_json,
                 const unsigned char *body, size_t body_len, const char *remote,
                 int *status, char **out_headers_json, unsigned char **out_body, size_t *out_body_len);

// minimal JSON string escaping for header values
static void json_escape(const char *s, char *out, size_t cap) {
  size_t o = 0;
  for (; *s && o + 7 < cap; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = c; }
    else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
    else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
    else if (c == '\t') { out[o++] = '\\'; out[o++] = 't'; }
    else if (c < 0x20) { o += snprintf(out + o, cap - o, "\\u%04x", c); }
    else out[o++] = (char)c;
  }
  out[o] = 0;
}

static int read_line(int fd, char *buf, int cap) {
  int n = 0;
  while (n < cap - 1) {
    char c;
    ssize_t r = recv(fd, &c, 1, 0);
    if (r <= 0) return n ? n : -1;
    buf[n++] = c;
    if (c == '\n') break;
  }
  buf[n] = 0;
  return n;
}

int qjs_diag_route(int fd, const char *method, const char *url, const char *peer);

static void handle_conn(int fd) {
  char line[8192];
  int n = read_line(fd, line, sizeof(line));
  if (n <= 0) { close(fd); return; }
  char method[16] = "", url[4096] = "";
  sscanf(line, "%15s %4095s", method, url);
  // The console app's report: the log and data files, answered without JS (qjs_diag.c).
  if (!strcmp(method, "GET") && (!strncmp(url, "/__log", 6) || !strncmp(url, "/__file", 7))) {
    char drain[8192];
    for (;;) { int k = read_line(fd, drain, sizeof(drain)); if (k <= 0 || !strcmp(drain, "\r\n") || !strcmp(drain, "\n")) break; }
    qjs_diag_route(fd, method, url, "127.0.0.1");
    close(fd);
    return;
  }
  // headers -> JSON
  char hdrs[16384] = "{";
  size_t ho = 1;
  int first = 1;
  long content_length = 0;
  int keep_alive = 0;
  for (;;) {
    n = read_line(fd, line, sizeof(line));
    if (n <= 0) break;
    if (!strcmp(line, "\r\n") || !strcmp(line, "\n")) break;
    char *colon = strchr(line, ':');
    if (!colon) continue;
    *colon = 0;
    char *key = line, *val = colon + 1;
    while (*val == ' ') val++;
    char *end = val + strlen(val);
    while (end > val && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = 0;
    for (char *p = key; *p; p++) *p = (char)tolower((unsigned char)*p);
    if (!strcmp(key, "content-length")) content_length = atol(val);
    if (!strcmp(key, "connection") && (strstr(val, "keep-alive") || strstr(val, "Keep-Alive"))) keep_alive = 1;
    char kesc[512], vesc[8192];
    json_escape(key, kesc, sizeof(kesc));
    json_escape(val, vesc, sizeof(vesc));
    ho += snprintf(hdrs + ho, sizeof(hdrs) - ho, "%s\"%s\":\"%s\"", first ? "" : ",", kesc, vesc);
    first = 0;
  }
  snprintf(hdrs + ho, sizeof(hdrs) - ho, "}");
  // body
  unsigned char *body = NULL;
  if (content_length > 0 && content_length < 64 * 1024 * 1024) {
    body = malloc(content_length);
    long got = 0;
    while (got < content_length) { ssize_t r = recv(fd, body + got, content_length - got, 0); if (r <= 0) break; got += r; }
    content_length = got;
  }
  int status = 500;
  char *rhdrs = NULL;
  unsigned char *rbody = NULL;
  size_t rlen = 0;
  qjs_dispatch(method, url, hdrs, body, content_length > 0 ? (size_t)content_length : 0, "127.0.0.1",
               &status, &rhdrs, &rbody, &rlen);
  free(body);
  // rhdrs is a ready-made CRLF header block from the JS side (Name: value\r\n ...). Emit it as-is,
  // then add Content-Length and Connection (the handler does not set those).
  int is_head = strcasecmp(method, "HEAD") == 0;
  char head[2048];
  int hl = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\n", status,
                    status == 200 ? "OK" : status == 404 ? "Not Found" : status == 204 ? "No Content" : status == 500 ? "Internal Server Error" : "OK");
  send(fd, head, hl, 0);
  if (rhdrs && *rhdrs) send(fd, rhdrs, strlen(rhdrs), 0);
  // Only add Content-Length if the handler did not already set one (Express sets it for HEAD).
  int has_cl = rhdrs && (strstr(rhdrs, "\nContent-Length:") || strstr(rhdrs, "\ncontent-length:") ||
                         !strncasecmp(rhdrs, "Content-Length:", 15) || !strncasecmp(rhdrs, "content-length:", 15));
  char tail[128];
  int tl;
  if (has_cl) tl = snprintf(tail, sizeof(tail), "Connection: %s\r\n\r\n", keep_alive ? "keep-alive" : "close");
  else tl = snprintf(tail, sizeof(tail), "Content-Length: %zu\r\nConnection: %s\r\n\r\n", rlen, keep_alive ? "keep-alive" : "close");
  send(fd, tail, tl, 0);
  if (rbody && rlen && !is_head) send(fd, rbody, rlen, 0);
  free(rhdrs);
  free(rbody);
  close(fd);
}

static volatile sig_atomic_t g_sig;
static void on_signal(int sig) { g_sig = sig; }

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, on_signal);
  signal(SIGINT, on_signal);
  if (argc < 4) { fprintf(stderr, "usage: %s <js_dir> <chunk0.js> <runtime_dir>\n", argv[0]); return 2; }
  if (chdir(argv[3]) != 0) { perror("chdir runtime"); return 1; }
  if (qjs_boot(argv[1], argv[2], argv[3]) != 0) { fprintf(stderr, "boot failed\n"); return 1; }
  int port = getenv("PORT") ? atoi(getenv("PORT")) : 8411;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in sa = {0};
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) { perror("bind"); return 1; }
  listen(fd, 64);
  fprintf(stderr, "qjs-hitman listening on :%d\n", port);
  int code = 0;
  long long stop_deadline = 0;
  for (;;) {
    if (g_sig && !stop_deadline) {
      const char *name = g_sig == SIGINT ? "SIGINT" : "SIGTERM";
      g_sig = 0;
      qjs_signal(name);
      stop_deadline = 1;  // give the handler time to flush profiles, then exit regardless
    }
    if (qjs_exit_requested(&code)) break;
    int t = qjs_next_timer_ms();
    if (t < 0 || t > 200) t = 200;
    struct pollfd p = { fd, POLLIN, 0 };
    int r = poll(&p, 1, t);
    if (r > 0 && (p.revents & POLLIN)) {
      int c = accept(fd, NULL, NULL);
      if (c >= 0) {
        int one2 = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one2, sizeof(one2));
        handle_conn(c);
      }
    }
    qjs_pump();
    if (stop_deadline && ++stop_deadline > 60) break;  // ~12 s max after a signal
  }
  close(fd);
  return code;
}
