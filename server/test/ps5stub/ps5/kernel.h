// Stand-in for the SDK's header: patcher_test.c implements these against its simulated game.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
int      kernel_proc_copyin(pid_t pid, const void *buf, intptr_t addr, size_t len);
int      kernel_proc_copyout(pid_t pid, intptr_t addr, void *buf, size_t len);
int      kernel_get_vmem_protection(pid_t pid, intptr_t addr, size_t len);
int      kernel_mprotect(pid_t pid, intptr_t addr, size_t size, int prot);
int      kernel_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle);
intptr_t kernel_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym);
intptr_t kernel_dynlib_mapbase_addr(pid_t pid, uint32_t handle);
