// backend_find_qjs: Payload Manager keeps the uploaded file name, so the watchdog has to find
// hitman-qjs-0.4.0.elf as well as hitman-qjs.elf, and prefer the newest one.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "../src/backend.c"

hs_config_t g_cfg;
void log_msg(int level, const char *fmt, ...) { (void)level; (void)fmt; }

static void touch(const char *p, time_t t) {
  FILE *f = fopen(p, "w");
  assert(f);
  fclose(f);
  struct timeval tv[2] = {{t, 0}, {t, 0}};
  assert(utimes(p, tv) == 0);
}

int main(void) {
  char out[512];
  system("rm -rf " HS_PM_PAYLOADS);
  assert(!backend_find_qjs(out, sizeof(out)));

  mkdir(HS_PM_PAYLOADS, 0755);
  mkdir(HS_PM_PAYLOADS "/local", 0755);
  mkdir(HS_PM_PAYLOADS "/local/hitman-qjs", 0755);
  touch(HS_PM_PAYLOADS "/local/hitman-qjs/hitman-qjs-0.4.0.elf.json", 3000);
  assert(!backend_find_qjs(out, sizeof(out)));  // the metadata sidecar is not the payload

  touch(HS_PM_PAYLOADS "/local/hitman-qjs/hitman-qjs-0.4.0.elf", 1000);
  assert(backend_find_qjs(out, sizeof(out)));
  assert(!strcmp(out, HS_PM_PAYLOADS "/local/hitman-qjs/hitman-qjs-0.4.0.elf"));

  touch(HS_PM_PAYLOADS "/local/hitman-qjs/hitman-qjs.elf", 2000);
  assert(backend_find_qjs(out, sizeof(out)));
  assert(!strcmp(out, HS_PM_PAYLOADS "/local/hitman-qjs/hitman-qjs.elf"));

  system("rm -rf " HS_PM_PAYLOADS "/local");
  mkdir(HS_PM_PAYLOADS "/hitman-qjs", 0755);
  touch(HS_PM_PAYLOADS "/hitman-qjs/HITMAN-QJS-0.4.1.ELF", 1000);
  assert(backend_find_qjs(out, sizeof(out)));  // Payload Manager before 0.6
  assert(!strcmp(out, HS_PM_PAYLOADS "/hitman-qjs/HITMAN-QJS-0.4.1.ELF"));

  system("rm -rf " HS_PM_PAYLOADS);
  puts("find_qjs_test: ok");
  return 0;
}
