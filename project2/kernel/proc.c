#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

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


// fork 될 때, 즉 thread group 의 leader가 태어날 때 호출될 듯.
// PT까지는 안만들었지만 mm 구조체 만들고, 나 혼자 : refcount = 1 임을 명시.
// 실제로 kclone 에서 mm_alloc 이후 proc_pagetable 해주는 모습.
struct mm_struct *
mm_alloc(void)
{
  struct mm_struct *mm = (struct mm_struct *)kalloc();
  if (mm == 0)
    return 0;
  mm->pagetable = 0;
  mm->sz = 0;
  mm->refcount = 1;
  initlock(&mm->lock, "mm");
  return mm;
}

// TODO
// thread 그룹 내에서, 새로운 thread 가 태어날 때 호출될듯
// 즉, kclone 의 thread branch에서! 아직 구현 안했지만, step by step으로..
void
mm_get(struct mm_struct *mm)
{
  //(void)mm;
  // 이미 구현된 코드를보니 lock을 잡아야한다... 
  //printf("mm called\n" );
  acquire(&mm->lock);
  mm->refcount++;
  release(&mm->lock);
}

// thread 그룹 내에서, 기존 thread 가 죽을 때 호출 될듯
// 근데 leader thread가 죽을 때도 호출되니까 step1 에서 forktest가 오류...
void
mm_put(struct mm_struct *mm)
{
  //(void)mm;
  acquire(&mm->lock);
  //printf("mm_put: pid=%d ref=%d\n", myproc()->pid, mm->refcount);
  mm->refcount--;
  if(mm->refcount == 0){
    // TODO : free PT, mm
    proc_freepagetable(mm->pagetable,mm->sz);
    // kfree 를 사용해야함.
    // mm이 할당된 page address는...?
    // 애초에 mm은 mm_struct의 주소 값이니까, kfree 내부에서 이 주소가 들어있는 page를 찾아낸다.
    release(&mm->lock);
    kfree(mm);
  }
  else {release(&mm->lock);}
}

// 비어있는 va slot 을 찾는 함수.
// 역시 kclone 의 thread branch에서 호출 될 듯.
uint64
find_free_tf_va(pagetable_t pagetable)
{
  // TRAPFRAME - PGSIZE 부터 USERTOP까지 돌면서 확인...
  // uvmunmap() 로직을 참고...
  // thread가 순서대로 죽는게 아니라서 하나하나 비었는가를 확인 해야함
  // 그리고 높은 곳에서 : TRAPFRAME - PGSIZE 부터 아래로 내려가야함.
  uint64 finder;
  pte_t *pte;
  //for(finder = TRAPFRAME - PGSIZE; finder >= USERTOP && finder < TRAPFRAME; finder -= PGSIZE){
  for(finder = TRAPFRAME - PGSIZE; finder > USERTOP; finder -= PGSIZE){
    pte = walk(pagetable, finder, 0);
    // 할당은 kclone에서 해주니까 alloc = 0; 찾기만 하는거임
    if(pte == 0 || ((*pte & PTE_V) == 0)) return finder;
    //return 0;
    //if(finder < USERTOP + PGSIZE) break;
  }
  return 0;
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

  // Default thread fields: a single-task process is its own group leader.
  // thread group leader 가 태어날 때 allocproc이 호출 되니까 
  // group_leader = p 로 해주는 모습. 
  p->mm = 0;
  p->group_leader = p;
  p->tgid = p->pid;
  p->tf_va = 0;
  p->ustack = 0;

  // Allocate a trapframe page (per-task; never shared).
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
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

// free a proc structure and its per-task resources.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if(p->state == UNUSED) {
    return;
  } 
  if (p->trapframe) {
    // kfree((void *)p->trapframe);
    // p->trapframe = 0;
    if(p->mm) {
      acquire(&p->mm->lock);
      if(p->mm->pagetable && p->tf_va && p->tf_va != TRAPFRAME){
        uvmunmap(p->mm->pagetable, p->tf_va, 1, 0); 
      }
      release(&p->mm->lock);
    }
    kfree((void*)p->trapframe);
    p->trapframe = 0;
    // 아니 이럴수가....
  }
  p->tf_va = 0;
  //acquire(&p->mm->lock);
  if (p->mm) {
    mm_put(p->mm);
    p->mm = 0;
  }
  //release(&p->mm->lock);

  p->pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
  p->group_leader = 0;
  p->tgid = 0;
  p->ustack = 0;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.  Sets p->tf_va = TRAPFRAME
// (slot 0 — used by group leaders / single-threaded processes).
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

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
  // here !! 
  p->tf_va = TRAPFRAME;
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

  if ((p->mm = mm_alloc()) == 0)
    panic("userinit: mm_alloc");
  if ((p->mm->pagetable = proc_pagetable(p)) == 0)
    panic("userinit: proc_pagetable");
  p->mm->sz = 0;

  p->cwd = namei("/");

  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Returns 0 on success, -1 on failure.
int
growproc(int n)
{
  struct proc *p = myproc();
  struct mm_struct *mm = p->mm;
  uint64 sz;

  acquire(&mm->lock);
  sz = mm->sz;
  if (n > 0) {
    if (sz + n > USERTOP) {
      release(&mm->lock);
      return -1;
    }
    if ((sz = uvmalloc(mm->pagetable, sz, sz + n, PTE_W)) == 0) {
      release(&mm->lock);
      return -1;
    }
  } else if (n < 0) {
    sz = uvmdealloc(mm->pagetable, sz, sz + n);
  }
  mm->sz = sz;
  release(&mm->lock);
  return 0;
}

// lab11 의 sigalarm과 비슷하다! 어떠한 함수를 넘겨받아서 kernel에서 실행한다는 관점에서...
int
kclone(uint64 fn, uint64 arg, uint64 stack, int n_pages, int flags)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  if ((np = allocproc()) == 0)
    return -1;

  if (flags & CLONE_VM) {
    // === thread path ===
    // TODO !!
    if (p->group_leader != p) {
      goto fail;
    }
    
    // 공유되는 것들?
    // mm의 내용 자체는 공유된다.
    // 즉 leader thread의 mm을 가르키게 하면 되겠다.
    np->mm = p->group_leader->mm;
    mm_get(np->mm);
    // 공통/일반적인 것들
    // tgid -> thread group id
    // * group_leader
    // 지금은 thread path임.
    np->tgid = p->group_leader->pid;
    np->group_leader = p->group_leader;
    
    // 공유 되지 않는 것들 ?
    // 이론적으로는 stack 과 register를 각각 가진다...
    // 명세엔 kstack, trapframe, context, mm pointer라고 나옴.

    // 1. tf_va
    // 그중 register는 당연히 trapframe 내에 보유 중이겠다.
    // 고로 trapframe은 당연히 분리되어야한다. 
    // by find_free_tf_va() !! 
    acquire(&p->mm->lock);
    if ((np->tf_va = find_free_tf_va(np->mm->pagetable)) == 0){
      release(&p->mm->lock);
      goto fail;
    }
    // trapframe slot 찾아주기
    if (mappages(p->mm->pagetable, np->tf_va, PGSIZE, (uint64)(np->trapframe), PTE_R | PTE_W) < 0){
      np->tf_va = 0; 
      release(&p->mm->lock);
      goto fail;
    }
    release(&p->mm->lock);
    // va pa 로 매핑 해주기.

    // 2. *ustack
    // 당연히 달라야 하는데, ustack 에 대한 정보가 아직 별로 없다...
    // 변수 타입에 잠깐 혼동이 왔었는데, 이거 그냥 곧이 곧대로 넣어줘도 된다.
    // user API 에서 stack 공간을 알아서 만들어 오고 clone()으로 이 함수를 호출하는 것.
    np->ustack = (void *)stack;

    // 3. 그 외 
    // kernel에서 thread가 만들어지고 나서, user mode 로 복귀할것이다..
    // np의 trapframe 할당까지는 했음, 여기에 user로 복귀했을 때 어디로 가야할 지를 적어주면 되겠다
    *(np->trapframe) = *(p->trapframe);
    // 값을 복사하는 것이다.... *
    // 또한 kernel 에선 pa 와 값이 똑같으니 가능한 개념인듯
    np->trapframe->epc = fn;
    np->trapframe->a0 = arg;
    // n_pages 짜리 stack 공간을 thread_create 에서 할당을 해줄테니, 
    // 그냥 그 위치를 가르키도록 sp를 옮겨주어야한다.
    // 물론 이게 address space 내에서 heap 영역에 존재하긴 하는데...
    np->trapframe->sp = stack + (n_pages * PGSIZE);
    // 애네 그냥 goto fail 로 퉁쳐도 될 거 같은데;
    // freeproc(np);
    // release(&np->lock);
    // return -1;
  } else {
    // === fork path ===
    if ((np->mm = mm_alloc()) == 0)
      goto fail;
    if ((np->mm->pagetable = proc_pagetable(np)) == 0)
      goto fail;
    acquire(&p->mm->lock);
    if (uvmcopy(p->mm->pagetable, np->mm->pagetable, p->mm->sz) < 0){
      release(&p->mm->lock);
      goto fail;
    }
    np->mm->sz = p->mm->sz;
    release(&p->mm->lock);
    np->group_leader = np;
    np->tgid         = np->pid;

    // copy parent's user registers; child resumes after the syscall.
    *(np->trapframe) = *(p->trapframe);
    np->trapframe->a0 = 0;     // child's clone() returns 0
  }

  // === common: files, cwd, name ===
  for (i = 0; i < NOFILE; i++)
    if (p->ofile[i])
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
  release(&np->lock);

  return pid;

fail:
  freeproc(np);
  release(&np->lock);
  return -1;
}

// TODO
// 111
// thread group 내에서 다른 thread가 죽을 때 거두어주는 함수
// 결국 user API인 thread_join까지 가야하는거고 thread join에서는 stack 위치를 알 방법이 없으니,
// kjoin의 return 값을 sibling->ustack 으로 넣어주어야 join()을 콜하면 
int
kjoin(uint64 stack_addr)
{
  //(void)stack_addr;
  // 1. waitlock 처럼 joinlock을 만들어주어야하나...?
  // -> 음,,,, 아직 모르겠다
  // 일단 기본적으로 wait-wise 하게 짜주면 될 것 같다.
  // 우선 말이 thread지, 사실 leader thread vs others 느낌이긴 하다.
  // 즉 기본적으로 기존 구조에 완벽히 편승하여 thread를 구현한건데,
  // 가장 대표적으로 proc[NPROC]에서 어떤 group의 thread 던지 다 찾아볼 수 있다!

  struct proc *sibling;
  //int pid, tgid;
  int pid, tgid, havesibs;

  uint64 ustack;
  struct proc *t = myproc();
  tgid = t->tgid;
  acquire(&wait_lock);
  for(;;){
    havesibs = 0;
    // 순회하면서 같은 group 에 있는 애들 중 ZOMBIE 인 애들 청소
    for(sibling = proc; sibling < &proc[NPROC]; sibling++){
      // sibling 이아니거나 뭐야 나잖아;
      if ((sibling->tgid != tgid) || sibling == t)
        continue;
      
      acquire(&sibling->lock);
      havesibs = 1;
      if(sibling->state == ZOMBIE){
        pid = sibling->pid;
        ustack = (uint64)sibling->ustack;
        // TODO : 
        // 3. stack 영역 해제; arg : stack_addr을 통해서
        // 아니 근데 할당해제를 애초에 못한다
        // 애초에 thread_join 에서 할당 해제를 해주는거 아닌가
        // -> stack_addr 이라는게, user address space의 어떤 va인데,
        // 이 곳에다가 sibling이 heap에서 사용중이던 stack va를 넘겨주어야함.
        // 그런 고로 copyout 사용. (kwait 처럼...)
        if(stack_addr != 0 ){
          acquire(&t->mm->lock);
          if(copyout(t->mm->pagetable, stack_addr,(char *)&ustack, sizeof(ustack)) < 0) {
            release(&sibling->lock);
            release(&wait_lock);
            return -1;
          }
          release(&t->mm->lock);
        }
        // 1. trapframe pa 해제
        // 2. va 에서 tf slot 해제
        // 이 두 가지가 모두 uvmunmap 으로 가능! do_free <= 1
        // refcount 감소 -> mm_put 필요
        // 는 그냥 freeproc에서 싹다 알아서 하고 있어야했던거였고,,..
        // 또한 Kstack도 할당 해제 해야함.
        // 근데 이건 freeproc에서 proc 구조체 해제 & PT 해제하면서 알아서 잘 해줌.
        freeproc(sibling);
        release(&sibling->lock);
        release(&wait_lock);
        return pid;
      }
      release(&sibling->lock); 
    }
    // thread group 에 나 혼자거나 내가 죽은 상태면 루프 탈출
    if(!havesibs || killed(t)){
    //if(killed(t)){
      release(&wait_lock);
      return -1;
    }

    // Wait for a sibling to exit.
    // step 3에서 kwait 수정 시 wakeup 구현해주어야함
    sleep(t->group_leader, &wait_lock);  //DOC: wait-sleep
    //sleep(t, &wait_lock);  //DOC: wait-sleep
  }
  return -1;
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

// 결국엔 exec.c 에서도 thread를 죽일수있어야하니까, 외부에서 접근 가능한 함수를 하나 만들자.
// 기존의 kjoin, leader가 호출한 kexit, kkill과 매우 유사하긴 하다.
// 근데 이제 kkill 은 본인까지 다 죽여버려서 함수 재사용이 안되고...
void
kill_others(void)
{
  struct proc *p = myproc();

  if(p->group_leader != p) return; // leader인 경우에만 kexec 한다.
  acquire(&wait_lock);

  struct proc *finder;
  int havesibs; 
  for (;;) {
    havesibs = 0;
    for(finder = proc; finder < &proc[NPROC]; finder++){
      if(finder == p || finder->tgid != p->pid) continue;

      acquire(&finder->lock);
      if(finder->state == ZOMBIE){
        freeproc(finder);
      }
      else {
        // 지금은 zombie가 알아서 되길 기다리는게 아니라 손수 killed 해주어야한다..
        // 맘 같아선 kkill 에 인자 추가해서 재사용 마렵다....
        finder->killed = 1;
        if(finder->state == SLEEPING) finder->state = RUNNABLE;
        havesibs = 1;
      }
      release(&finder->lock);
    }
    // 더이상 없으면 탈출
    if(!havesibs) break;
    
    sleep(p, &wait_lock);
  }
  release(&wait_lock);
}


// Exit the current task.  Does not return.
// An exited task remains in the zombie state until its parent calls
// wait() (for processes) or join() (for threads).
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
  // thread group 내에 있는 모든 thread들은 같은 parent를 가질텐데
  // 구현이 이미 proc[NPROC] 을 모두 순회하도록 되어있어서 상관 없음.
  reparent(p);

  // Parent might be sleeping in wait().  
  // And the group leader might be sleeping in join().
  // 만약 leader 에 의한 호출이라면, sibling 들도 다 죽이기.
  // TODO : 333
  // 다 죽이기
  //int isleader = ();

  if(p->group_leader == p){
    kkill(p->pid);
    //kill_others();
    
    struct proc *finder;
    int havesibs;
    // TODO : Kill them all....
    // kjoin 과 비슷하게 짜면 될 듯
    // kjoin은 해당되는 thread killed 해두고 나중에 leader가 알아서 죽여주기
    // kexit를 leader가 호출 했을 때는 thread들 먼저 다 죽여주고 그 다음 나 죽기 
    for (;;) {
      havesibs = 0;
      for(finder = proc; finder < &proc[NPROC]; finder++){
        if(finder == p || finder->tgid != p->pid) continue;

        acquire(&finder->lock);
        //havesibs = 1;
        if(finder->state == ZOMBIE){
          // 어짜피 나중에 leader도 사망할 예정이라서 tf_va slot 해제를 굳이 안해줘도 된다.
          // 아 일단 해보자;;
          freeproc(finder);
          //release(&finder->lock);
        }
        // 발견은 했는데, 이게 아직 ZOMBIE가 안되버림... 계속 기다리기.
        else havesibs = 1;
        release(&finder->lock);
      }
      // 더이상 없으면 탈출
      if(!havesibs) break;
      
      sleep(p, &wait_lock);
    }
  }
  else{
    wakeup(p->group_leader);
  }
  wakeup(p->parent);


  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);
  // Jump into the scheduler, never to return.
  // 아 근데 만일 kexit 이 leader에 의한 호출일 때, sched로 가버리면 leader가 먼저 죽어버림
  // 이제 누가 killed sibling 수거해주냐...
  // 도 아니고 애초에 리더가 죽으면 address space mm PT 다 날라간다
  sched();
  panic("zombie exit");
}

// Wait for a child process (group leader) to exit and return its pid.
// Returns -1 if this proc has no such children.
//
// A sibling thread is NOT a child here — for that, see kjoin().
// 222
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
      // leader 라면 tgid == pid.
      // 자식이 아니거나, leader가 아니라면 pass
      if (pp->parent != p || (pp->pid != pp->tgid))
        continue;

      // make sure the child isn't still in exit() or swtch().
      acquire(&pp->lock);

      havekids = 1;
      if(pp->state == ZOMBIE){
        // Found one.
        pid = pp->pid;
        if(addr != 0){
          acquire(&p->mm->lock);
          if(copyout(p->mm->pagetable, addr,(char *)&pp->xstate,sizeof(pp->xstate)) < 0){
            release(&p->mm->lock);
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          release(&p->mm->lock);
        }
        // kjoin 과의 차이점 : trapframe 에 관련해서 뭘 해줄 필요가 굳이 없음!
        // 지금은 thread leader에 대한 것이기 때문에 기존 kwait 처럼 kernel 자원 정리 해주면 됨.
        // 추가로 애초에 freeproc을 수정해두었기 때문에 알아서 proc_freepagetable까지 호출, mm 도 알아서 정리
        freeproc(pp);
        release(&pp->lock);
        release(&wait_lock);
        return pid;
      }
      release(&pp->lock);
    }

    // No point waiting if we don't have any children.
    // thread group 이 존재한다면, 무조건 leader thread 는 존재... 굳이 leader thread 는 따질 필요 없을듯.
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

  c->proc = 0;
  for(;;){
    // The most recent process to run may have had interrupts
    // turned off; enable them to avoid a deadlock if all
    // processes are waiting. Then turn them back off
    // to avoid a possible race between an interrupt
    // and wfi.
    intr_on();
    intr_off();

    int found = 0;
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
        found = 1;
      }
      release(&p->lock);
    }
    if(found == 0) {
      // nothing to run; stop running on this core until an interrupt.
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
  uint64 satp = MAKE_SATP(p->mm->pagetable);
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

  for(p = proc; p < &proc[NPROC]; p++) {
    if(p != myproc()){
      acquire(&p->lock);
      if(p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
      }
      release(&p->lock);
    }
  }
}

// Kill the process containing pid.
// In the original xv6 this is one task;
// with thread groups it should be the whole group.
int
kkill(int pid)
{
  struct proc *p;
  struct proc *finder;
  uint64 thread_group = 0;
  for(finder = proc; finder < &proc[NPROC]; finder++) if(finder->pid == (uint64) pid) thread_group = finder->tgid;
  int gotkill = 0;
  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    // 이제 모두 다 같이 죽는 syscall로 변경
    if(p->tgid == thread_group){
      p->killed = 1;
      gotkill = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        p->state = RUNNABLE;
      }
      // release(&p->lock);
      // return 0;
    }
    release(&p->lock);
  }
  return gotkill ? 0 : -1;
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
    return copyout(p->mm->pagetable, dst, src, len);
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
    return copyin(p->mm->pagetable, dst, src, len);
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
    printf("%d (tgid=%d tf_va=%lx) %s %s",
           p->pid, p->tgid, p->tf_va, state, p->name);
    printf("\n");
  }
}
