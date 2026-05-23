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


// thread를 만들고 죽이는 user API....... 말고 영크크
// 이거를 어따가 쓰나... 싶었는데 project1으로 따지면 set_nice 같은거
// system call : clone이랑 join이 user.h 에 있었구나
// umalloc 에 free, malloc, morecore 등등 여럿 있다.
int
thread_create(void (*fn)(void *), void *arg, int n_pages)
{
  //(void)fn; (void)arg; (void)n_pages;
  // TODO : malloc(n_pages * PGSIZE)
  // NOTE THAT here is >>> user space <<< !!!!!
  // 그러니까 그냥 malloc system call을 호출하면 된다.
  void* stack = malloc(n_pages * PGSIZE);
  if (stack == 0 ) return -1;
  return clone(fn, arg,  stack, n_pages, CLONE_VM);
}

int
thread_join(void)
{
  void* stack_addr;
  int joined;
  if ((joined = join((void **) &stack_addr)) > 0) free(stack_addr);
  // stack 할당 해제 시켜주기
  // by calling join() sys call.
  return joined;
}
