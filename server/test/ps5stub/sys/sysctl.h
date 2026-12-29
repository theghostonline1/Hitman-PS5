// The console's process list, as far as find_game() reads it (the Mac's struct has other fields).
#pragma once
#include <stddef.h>
#include <sys/types.h>
#define CTL_KERN 1
#define KERN_PROC 14
#define KERN_PROC_PROC 8
#ifndef SSTOP
#define SSTOP 4
#endif
struct kinfo_proc {
  int   ki_structsize;
  pid_t ki_pid;
  char  ki_stat;
  char  ki_comm[20];
};
int sysctl(int *name, unsigned n, void *old, size_t *oldlen, const void *new_, size_t newlen);
