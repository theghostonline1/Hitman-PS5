// Logging for the standalone QuickJS payload: /data/hitman-qjs/server.log (kept under 4 MB, the
// previous one as server.log.1), plus stderr.
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "hs.h"

hs_config_t g_cfg;
#define LOG_PATH "/data/hitman-qjs/server.log"
static pthread_mutex_t g_lk = PTHREAD_MUTEX_INITIALIZER;

void log_msg(int level, const char *fmt, ...) {
  static const char *N[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
  char buf[4096];
  va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
  struct tm tm; gmtime_r(&ts.tv_sec, &tm);
  char when[40]; strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", &tm);
  pthread_mutex_lock(&g_lk);
  struct stat st;
  if (stat(LOG_PATH, &st) == 0 && st.st_size > 4 * 1024 * 1024) rename(LOG_PATH, LOG_PATH ".1");
  FILE *f = fopen(LOG_PATH, "a");
  if (f) { fprintf(f, "%s.%03ldZ %s %s\n", when, ts.tv_nsec / 1000000, N[level & 3], buf); fclose(f); }
  pthread_mutex_unlock(&g_lk);
  fprintf(stderr, "[hitman-qjs] %s\n", buf);
}
