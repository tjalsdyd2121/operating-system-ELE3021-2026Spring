#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "rbtree.h"
#include "proc.h"
#include "defs.h"

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

// as tree.
struct rb_tree proctree;
// CPU가 여러개라면, tree 역시 CS인듯
struct spinlock proctree_lock;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void freeproc(struct proc *p);

extern char trampoline[]; // trampoline.S

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if(pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int) (p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;

  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  initlock(&proctree_lock, "proctree_lock");
  for(p = proc; p < &proc[NPROC]; p++) {
      initlock(&p->lock, "proc");
      p->state = UNUSED;
      p->kstack = KSTACK((int) (p - proc));
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;

  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;
  // 일단 0으로 초기화.
  // proc[NPROC]에 자리 찾을 때 쓰는 코드 -> 공간 할당만 하는 것,
  // 나중에 알맞는 값 넣을 수 있음 [kfork 에서. 모든 프로세스는 fork로 태어나니까 여길 거침.]
  p->virrun = 0;
  p->nice = 0;

  // Allocate a trapframe page.
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if(p->trapframe)
    kfree((void*)p->trapframe);
  p->trapframe = 0;
  if(p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;
  p->sz = 0;
  p->pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  // todo : node 값은 어쩌지 -> 일단 0으로 바꿔주기
  // 나중에 alloc 다시 할때 알아서 넣어줄듯.
  p->node.data = 0;
  p->node.key = 0;
  p->nice = 0;
  p->virrun = 0;

  p->state = UNUSED;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;

  p->cwd = namei("/");

  p->state = RUNNABLE;
  // as lab06; 최초의 프로세스니까 0으로 할당.
  p->node.data = p;
  p->node.key = 0;
  release(&p->lock);
  // alloc에서 잠궈왔을 것임.
  acquire(&proctree_lock);
  acquire(&p->lock);
  rb_insert(&proctree, &p->node);
  release(&proctree_lock);
  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  if(n > 0){
    if(sz + n > TRAPFRAME) {
      return -1;
    }
    if((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if(n < 0){
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
kfork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  // 여기서 공간 할당... 아래서 알맞는 값 넣어주기.
  if((np = allocproc()) == 0){
    return -1;
  }

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&np->lock);
  np->state = RUNNABLE;
  // inherit nice and virrun.
  np->nice = p->nice;
  np->virrun = p-> virrun;
  np->node.data = np;
  // priority는 virrun이니, key.
  np->node.key = np->virrun;
  release(&np->lock);
  acquire(&proctree_lock);
  acquire(&np->lock);
  rb_insert(&proctree, &np->node);
  release(&proctree_lock);
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    if(pp->parent == p){
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
kexit(int status)
{
  struct proc *p = myproc();

  if(p == initproc)
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);

  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
kwait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(pp = proc; pp < &proc[NPROC]; pp++){
      if(pp->parent == p){
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if(pp->state == ZOMBIE){
          // Found one.
          pid = pp->pid;
          if(addr != 0 && copyout(p->pagetable, addr, (char *)&pp->xstate,
                                  sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if(!havekids || killed(p)){
      release(&wait_lock);
      return -1;
    }

    // Wait for a child to exit.
    sleep(p, &wait_lock);  //DOC: wait-sleep
  }
}

// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  struct rb_node *node;
  // 시간 재야함. ticks 가 얼마나 흘렀는가
  uint64 tick_prev;
  uint64 tick;

  c->proc = 0;
  for(;;){
    // The most recent process to run may have had interrupts
    // turned off; enable them to avoid a deadlock if all
    // processes are waiting. Then turn them back off
    // to avoid a possible race between an interrupt
    // and wfi.
    intr_on();
    intr_off();
    
    acquire(&proctree_lock);
    int found = 0;
    while((node = rb_first(proctree.root)) != 0) {
      // RUNNALBE 인지 아닌지 일단 모르지만, 최소값을 가지는 node 불러오기.
      p = node->data;
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        rb_delete(&proctree, node);
        // 일단 제거하기.. 오버헤드가 있겠지만 일단 이렇게 구현
        // 매 tick마다 (매 timer interrput마다) 일단 끌어내리고 다시 올리고...
        // 최적화 여지 있긴함
        //release(&p->lock);
        release(&proctree_lock);
        //acquire(&p->lock);
        // 일단 tree 작업 더 할거 없음 -> 근데 lab06 코드보니까 풀면 안될것 같음
        p->state = RUNNING;
        tick_prev = ticks;
        // 시간 재기 시작해야함. 현재는 schduler가 할당하기 직전
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        // 이제 한 tick 지나고 다시 돌아왔음. 
        // -> 현재 시각 확인 -> 시간 측정
        tick = ticks - tick_prev;
        // as lab05, 1 tick -> 100ms 라고 가정,
        // virrun 의 단위는 0.1 ms라 가정.
        switch (p->nice) {
          case (-3):
            p->virrun += 125 * tick;
            break;
          case (-2):
            p->virrun += 250 * tick;
            break;
          case (-1):
            p->virrun += 500 * tick;  
            break;
          case (0):
            p->virrun += 1000 * tick;
            break;  
          case (1):
            p->virrun += 2000 * tick;  
            break;
          case (2):
            p->virrun += 4000 * tick;  
            break;
          default:
            panic("nice");
        }
        if(p->state == RUNNABLE){
          // 일단 끌어내리긴 했는데, 애가 다시 올라갈 가능성이 있음
          // RUNNABLE 이라면 다시 tree에 넣어주기.
          // 애초에 tree엔 모든 RUNNABLE 프로세스가 올라가서 스케줄링 되길 기다리는중...
          release(&p->lock);
          acquire(&proctree_lock);
          acquire(&p->lock);
          p->node.key = p->virrun;
          // release(&p->lock);
          
          // acquire(&proctree_lock);
          // acquire(&p->lock);
          rb_insert(&proctree, &p->node);
          //release(&p->lock);
          release(&proctree_lock);
        }
        c->proc = 0;
        found = 1;
        release(&p->lock);
        break;
      }
      else{
        // tree에 올라가있고, 이게 가장 최적값인데 RUNNABLE이 아니다?
        // 이미 사라졌거나 사라지고 있거나 뭐 자고있는 등, 아무튼 원하는 값이 아님.
        // 또한 RUNNABLE이면서 가장 최적의 값인 걸 찾아야하니, 이걸 없애서 다음 first엔 안나오게 해야함.
        // 만약에 자고있던 프로세스의 node이고, 그 프로세스가 다시 일어나면 어쩌나?
        // -> lab06에서처럼 그냥 다시 넣어주면 된다.
        rb_delete(&proctree, node);
        release(&p->lock);
        // release(&proctree_lock);
      }
      //release(&p->lock);
    }
    if(found == 0) {
      // nothing to run; stop running on this core until an interrupt.
      release(&proctree_lock);
      asm volatile("wfi");
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&p->lock))
    panic("sched p->lock");
  if(mycpu()->noff != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched RUNNING");
  if(intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  extern char userret[];
  static int first = 1;
  struct proc *p = myproc();

  // Still holding p->lock from scheduler.
  release(&p->lock);

  if (first) {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    fsinit(ROOTDEV);

    first = 0;
    // ensure other cores see first=0.
    __sync_synchronize();

    // We can invoke kexec() now that file system is initialized.
    // Put the return value (argc) of kexec into a0.
    p->trapframe->a0 = kexec("/init", (char *[]){ "/init", 0 });
    if (p->trapframe->a0 == -1) {
      panic("exec");
    }
  }

  // return to user space, mimicing usertrap()'s return.
  prepare_return();
  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
}

// Sleep on channel chan, releasing condition lock lk.
// Re-acquires lk when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();

  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.

  acquire(&p->lock);  //DOC: sleeplock1
  release(lk);

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  release(&p->lock);
  acquire(lk);
}

// Wake up all processes sleeping on channel chan.
// Caller should hold the condition lock.
void
wakeup(void *chan)
{
  struct proc *p;
  acquire(&proctree_lock);
  for(p = proc; p < &proc[NPROC]; p++) {
    if(p != myproc()){
      // lab06에서 강조되었던 것처럼,~ 다른 함수랑 순서 똑같이 해주기. 
      acquire(&p->lock);
      if(p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
        struct rb_node *finder;
        // 여기서도 당연히 최적값인데 RUNNABLE 할 때만 막 일어난 친구에게 주어야한다.
        while ((finder = rb_first(proctree.root)) != 0) {
          // 일단 나올때까지 계속 찾는다.
          if(((struct proc*)(finder->data))->state == RUNNABLE){
            // 찾았으면 깨울 프로세스의 virrun 갱신
            p->virrun = finder->key;
            break;
          }
          // 역시 마찬가지로 RUNNALBE이 아니라면 지워주어야한다.
          rb_delete(&proctree, finder);
        }
        p->node.key = p->virrun;
        // 다시 tree 로 복귀
        rb_insert(&proctree, &p->node);        
      }
      release(&p->lock);
    }
  }
  release(&proctree_lock);
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kkill(int pid)
{
  struct proc *p;
  acquire(&proctree_lock);
  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      p->killed = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        // 왜 이렇게 코드가 되는가?
        // 지연죽임... 강제로 죽이면 프로그램 폭발할수도 있으니까라고 한다
        // 일단 어찌되었건 자다가 일어났으니 wakeup처럼 똑같이 해줌
        p->state = RUNNABLE;
        struct rb_node *finder;
        while ((finder = rb_first(proctree.root)) != 0) {
          // 일단 나올때까지 계속 찾는다.
          if(((struct proc*)(finder->data))->state == RUNNABLE){
            // 찾았으면 깨울 프로세스의 virrun 갱신
            p->virrun = finder->key;
            break;
          }
          // 역시 마찬가지로 RUNNALBE이 아니라면 지워주어야한다.
          rb_delete(&proctree, finder);
        }
        p->node.key = p->virrun;
        // 다시 tree 로 복귀
        rb_insert(&proctree, &p->node);
      }
      release(&p->lock);
      release(&proctree_lock);
      return 0;
    }
    release(&p->lock);
  }
  release(&proctree_lock);
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;

  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [USED]      "used",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}

int
set_nice(int nice)
{
  if(nice >= -3 && nice <= 2){
    struct proc* p =myproc();
    acquire(&p->lock);
    p->nice = nice;
    release(&p->lock);
    return 1;
  }
  else {
    return 0;
  }
  return 0;
}

int
getvirrun(void)
{
  struct proc* p = myproc();
  return p->virrun;
}