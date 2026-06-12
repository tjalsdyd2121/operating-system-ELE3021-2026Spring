//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"
#include "memlayout.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int
argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

  argint(n, &fd);
  if(fd < 0 || fd >= NOFILE || (f=myproc()->ofile[fd]) == 0)
    return -1;
  if(pfd)
    *pfd = fd;
  if(pf)
    *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int
fdalloc(struct file *f)
{
  int fd;
  struct proc *p = myproc();

  for(fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd] == 0){
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64
sys_dup(void)
{
  struct file *f;
  int fd;

  if(argfd(0, 0, &f) < 0)
    return -1;
  if((fd=fdalloc(f)) < 0)
    return -1;
  filedup(f);
  return fd;
}

uint64
sys_read(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if(argfd(0, 0, &f) < 0)
    return -1;
  return fileread(f, p, n);
}

uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if(argfd(0, 0, &f) < 0)
    return -1;

  return filewrite(f, p, n);
}

uint64
sys_close(void)
{
  int fd;
  struct file *f;

  if(argfd(0, &fd, &f) < 0)
    return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64
sys_fstat(void)
{
  struct file *f;
  uint64 st; // user pointer to struct stat

  argaddr(1, &st);
  if(argfd(0, 0, &f) < 0)
    return -1;
  return filestat(f, st);
}

// Create the path new as a link to the same inode as old.
uint64
sys_link(void)
{
  char name[DIRSIZ], new[MAXPATH], old[MAXPATH];
  struct inode *dp, *ip;

  if(argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  begin_op();
  if((ip = namei(old)) == 0){
    end_op();
    return -1;
  }

  ilock(ip);
  if(ip->type == T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if((dp = nameiparent(new, name)) == 0)
    goto bad;
  ilock(dp);
  if(dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0){
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// Is the directory dp empty except for "." and ".." ?
static int
isdirempty(struct inode *dp)
{
  int off;
  struct dirent de;

  for(off=2*sizeof(de); off<dp->size; off+=sizeof(de)){
    if(readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if(de.inum != 0)
      return 0;
  }
  return 1;
}

uint64
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;

  if(argstr(0, path, MAXPATH) < 0)
    return -1;

  begin_op();
  if((dp = nameiparent(path, name)) == 0){
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if(namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;

  if((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if(ip->nlink < 1)
    panic("unlink: nlink < 1");
  if(ip->type == T_DIR && !isdirempty(ip)){
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if(writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if(ip->type == T_DIR){
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}

static struct inode*
create(char *path, short type, short major, short minor)
{
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if((dp = nameiparent(path, name)) == 0)
    return 0;

  ilock(dp);

  if((ip = dirlookup(dp, name, 0)) != 0){
    iunlockput(dp);
    ilock(ip);
    if(type == T_FILE && (ip->type == T_FILE || ip->type == T_DEVICE))
      return ip;
    iunlockput(ip);
    return 0;
  }

  if((ip = ialloc(dp->dev, type)) == 0){
    iunlockput(dp);
    return 0;
  }

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if(type == T_DIR){  // Create . and .. entries.
    // No ip->nlink++ for ".": avoid cyclic ref count.
    if(dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      goto fail;
  }

  if(dirlink(dp, name, ip->inum) < 0)
    goto fail;

  if(type == T_DIR){
    // now that success is guaranteed:
    dp->nlink++;  // for ".."
    iupdate(dp);
  }

  iunlockput(dp);

  return ip;

 fail:
  // something went wrong. de-allocate ip.
  ip->nlink = 0;
  iupdate(ip);
  iunlockput(ip);
  iunlockput(dp);
  return 0;
}

uint64
sys_open(void)
{
  char path[MAXPATH];
  int fd, omode;
  struct file *f;
  struct inode *ip;
  int n;

  argint(1, &omode);
  if((n = argstr(0, path, MAXPATH)) < 0)
    return -1;

  begin_op();

  if(omode & O_CREATE){
    ip = create(path, T_FILE, 0, 0);
    if(ip == 0){
      end_op();
      return -1;
    }
  } else {
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);
    if(ip->type == T_DIR && omode != O_RDONLY){
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if(ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)){
    iunlockput(ip);
    end_op();
    return -1;
  }

  if((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0){
    if(f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if(ip->type == T_DEVICE){
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  if((omode & O_TRUNC) && ip->type == T_FILE){
    itrunc(ip);
  }

  iunlock(ip);
  end_op();

  return fd;
}

uint64
sys_mkdir(void)
{
  char path[MAXPATH];
  struct inode *ip;

  begin_op();
  if(argstr(0, path, MAXPATH) < 0 || (ip = create(path, T_DIR, 0, 0)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_mknod(void)
{
  struct inode *ip;
  char path[MAXPATH];
  int major, minor;

  begin_op();
  argint(1, &major);
  argint(2, &minor);
  if((argstr(0, path, MAXPATH)) < 0 ||
     (ip = create(path, T_DEVICE, major, minor)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_chdir(void)
{
  char path[MAXPATH];
  struct inode *ip;
  struct proc *p = myproc();

  begin_op();
  if(argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
  if(ip->type != T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  iput(p->cwd);
  end_op();
  p->cwd = ip;
  return 0;
}

uint64
sys_exec(void)
{
  char path[MAXPATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  argaddr(1, &uargv);
  if(argstr(0, path, MAXPATH) < 0) {
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for(i=0;; i++){
    if(i >= NELEM(argv)){
      goto bad;
    }
    if(fetchaddr(uargv+sizeof(uint64)*i, (uint64*)&uarg) < 0){
      goto bad;
    }
    if(uarg == 0){
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if(argv[i] == 0)
      goto bad;
    if(fetchstr(uarg, argv[i], PGSIZE) < 0)
      goto bad;
  }

  int ret = kexec(path, argv);

  for(i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);

  return ret;

 bad:
  for(i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);
  return -1;
}

uint64
sys_pipe(void)
{
  uint64 fdarray; // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc *p = myproc();

  argaddr(0, &fdarray);
  if(pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0){
    if(fd0 >= 0)
      p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  if(copyout(p->pagetable, fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
     copyout(p->pagetable, fdarray+sizeof(fd0), (char *)&fd1, sizeof(fd1)) < 0){
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}


void unmapvma(struct proc *p, struct vma *v, uint64 addr, int len){
  uint64 a;
  pte_t *pte;
  for(a = addr ; a < addr + len ; a += PGSIZE){
    if((pte = walk(p->pagetable, a, 0)) == 0) // leaf page table entry allocated?
      continue;
    if((*pte & PTE_V) == 0)  // has physical page been allocated?
      continue;
    
    uint64 pa = PTE2PA(*pte);
    // filewrite 참고...
    if(v->flags & MAP_SHARED){
      uint off = v->offset + (a - v->addr);
      begin_op();
      ilock(v->f->ip);
      // mmapfualt와 마찬가지... 현재 여긴 kernel 이다.
      writei(v->f->ip, 0, pa, off, PGSIZE);
      iunlock(v->f->ip);
      end_op();
    }

    kfree((void *)pa);
    *pte = 0;
  }

  // 2. adjust 
  // 0~10 인데 0~7같은 경우는 7~10. 즉  앞 쪽도 조정해야함
  if(addr == v->addr){
    v->addr += len;
    v->offset += len;
  } 
  v->length -= len;
  // 줄였는데 0이 되어버리면 파일 닫기
  if(v->length == 0){
    fileclose(v->f);
    v->used = 0;
    v->f = 0;
  }
}

uint64
sys_mmap(void)
{
  // char *mmap(int len, int prot, int flags, int fd, int offset);
  int len, prot, flags, offset;
  struct file *f;
  struct proc *p = myproc();
  struct vma *v;
  // arg 받아오기...
  argint(0, &len);
  argint(1, &prot);
  argint(2, &flags);
  argint(4, &offset);
  
  if(argfd(3, 0, &f) < 0) return -1;

  // len이 양수 && PGSIZE의 배수냐, flags 가 알맞는 단일 micro냐, offset 도 마찬가지
  if(len <= 0 || ((len % PGSIZE) != 0)) return -1;
  if(flags != MAP_SHARED && flags != MAP_PRIVATE) return -1;
  if(offset < 0 || ((offset % PGSIZE) != 0)) return -1;

  // VA slot 찾기... 플젝 2때처럼..
  for(v = p->vmas; v < &p->vmas[NVMA]; v++){
    if(v->used) continue;
    // 찾았음
    break;
  }
  // 근데 끝까지 갔다면 남는 slot 없다는 말
  if(v == &p->vmas[NVMA]) return -1;
  
  // addr space 내에서 남는 공간 찾기..
  struct vma *finder;
  uint64 base = TRAPFRAME;
  // base update... 높은 곳에서 아래로 내려가자
  for(finder = p->vmas; finder < &p->vmas[NVMA]; finder++){
    if(finder->used && (finder->addr < base)) base = finder->addr;
  }

  // 빈 위치 찾음; -> len 길이만큼 할당... 근데 이제 PGSIZE를 기준으로
  // vmfault 참고...
  uint64 addr = PGROUNDDOWN(base - len);
  if(addr < PGROUNDUP(p->sz)) return -1;

  v->used = 1;
  v->addr = addr;
  v->length = len;
  v->prot = prot;
  v->flags = flags;
  v->offset = offset;
  v->f = filedup(f);
  // filedup에 refcount 구현이 다 되어있다...
  // 과제 명세 참고
  return addr;
}

uint64
sys_munmap(void)
{
  // int munmap(void *addr, int len);
  uint64 addr;
  int len;
  struct proc *p = myproc();
  struct vma *v;
  argaddr(0, &addr);
  argint(1, &len);
  
  if(len <= 0 || ((len % PGSIZE) != 0)) return -1;

  // 순회해서 v 찾아주기...
  for(v = p->vmas; v < &p->vmas[NVMA]; v++){
    if(v->used && (addr >= v->addr) && (addr + len <= v->addr + v->length)) break;
  }
  // 끝에 도달한거면 해당하는게 없는거임...
  if(v == &p->vmas[NVMA]) return -1;
  // 0~10 인데, 4~6을 free 하는 경우는 없다고 함
  if((addr != v->addr) && (addr + len != v->addr + v->length)) return -1;

  // 1. WB, free, bit clear...

  // uvmunmap 로직 참고
  // 헬퍼펑션 호출! 
  unmapvma(p,v,addr,len);
  
  return 0;
}


// vmfault 로직을 참고...
// lazy... usertrap에서 이를 감지하고 mmapfault 호출
int
mmapfault(uint64 va)
{
  // va == stval
  struct file *f;
  struct proc *p = myproc();
  struct vma *v;
  // 1. slot 들중 누가 va 포함중인지 찾기..
  for(v = p->vmas; v < &p->vmas[NVMA]; v++){
    if(v->used && (va >= v->addr && va < v->addr + v->length)) break;
  }
  // 끝에 도달한거면 해당하는게 없는거임...
  if(v == &p->vmas[NVMA]) return -1;

  // 2. vmfault 따라하기,,,
  va = PGROUNDDOWN(va);
  if(ismapped(p->pagetable, va)) {
    return -1;
  }
  uint64 mem = (uint64) kalloc();
  if(mem == 0) return -1;
  memset((void *) mem, 0, PGSIZE);
  
  // 3. 명세에 있는대로, fileread 따라하기..
  // 수업에서 inode만 읽는 경우만 생각하라고 했음
  // 현재 va는 PGSIZE 단위로 끊겨있음... 또한 v->addr sys_mmap 에서 잘 해주었다면 역시 PGSIZE 단위.
  // 파일을 읽을 때의 offset + (va - v->addr) 만큼을 새로 할당해주어야한다.
  f = v->f;
  uint off = v->offset + (va - v->addr);
  ilock(f->ip);
  readi(f->ip, 0, mem, off, PGSIZE);
  // fileread의 경우, 유저프로그램 -> 즉 user addr space에서 읽고있는거라서 1
  // 현재 mem이 있는 곳이 kernel 이니까... user_dst = 0;
  iunlock(f->ip);

  // 4. PTE 로 변환...
  // 일단 default...
  int perm = PTE_U;
  // R 이면 R 켜주고, W면 W 켜주기.
  // X 는 고려 X... zzzz
  // 주석에도 나와있고, 애초에 memory mapped file인데 실행할 상황이 없는듯
  if(v->prot & PROT_READ) perm |= PTE_R;
  if(v->prot & PROT_WRITE) perm |= PTE_W;

  // 역시 vmfault 따라하기...
  if(mappages(p->pagetable, va, PGSIZE, mem, perm) != 0){
    kfree((void *)mem);                  // 매핑 실패 시 페이지 반납
    return -1;
  }
  // 과제명세 변경... 0으로 return
  return 0;
}
