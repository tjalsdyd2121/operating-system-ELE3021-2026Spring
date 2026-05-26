//
// User-space helpers for kernel threads.
//
// thread_create() and thread_join() are thin wrappers over the clone()
// and join() system calls.  They mirror the spirit of pthread_create()
// and pthread_join():

#include "kernel/types.h"
#include "kernel/riscv.h"
#include "user/user.h"
#include "user/uthread.h"

int
thread_create(void (*fn)(void *), void *arg, int n_pages)
{
  void* stack = malloc(n_pages * PGSIZE);
  if (stack == 0) return -1;
  return clone(fn, arg,  stack, n_pages, CLONE_VM);
}

int
thread_join(void)
{
  void* stack_addr;
  int joined;
  if ((joined = join((void **) &stack_addr)) > 0) free(stack_addr);
  return joined;
}
