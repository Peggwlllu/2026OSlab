#include "types.h"
#include "course_sid.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "vm.h"
#include "defs.h"

#define DEFAULT_TICKETS (7 + (int)(COURSE_SID % 13))
#define AGING_TICKS     8

struct program_entry {
  uint64 start;
  uint64 end;
  uint64 text_limit;
  uint64 memsz;
  uint64 entry_va;
  char name[];
};

extern const struct program_entry _uprog_table;
extern char trampoline[];

static struct cpu cpus[NCPU];
static struct proc proc[NPROC];
static struct proc *initproc;
static struct spinlock pid_lock;
static struct spinlock wait_lock;
static int next_pid = 1;

static int
same_name(const char *a, const char *b)
{
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

static void
copy_name(char *dst, const char *src, int cap)
{
  int i = 0;
  for (; i < cap - 1 && src[i]; i++)
    dst[i] = src[i];
  dst[i] = '\0';
}

int
cpuid(void)
{
  return (int)r_tp();
}

struct cpu *
mycpu(void)
{
  return &cpus[cpuid()];
}

struct proc *
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

static int
allocpid(void)
{
  acquire(&pid_lock);
  int pid = next_pid++;
  if (next_pid > 0x7fffffff)
    next_pid = 2;
  release(&pid_lock);
  return pid;
}

static void
forkret(void)
{
  // First execution of a newly allocated process still holds p->lock from scheduler().
  release(&myproc()->lock);
  usertrapret();
}

void
procinit(void)
{
  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  for (int i = 0; i < NCPU; i++) {
    cpus[i].proc = 0;
    cpus[i].noff = 0;
    cpus[i].intena = 0;
    cpus[i].rr_idx = NPROC - 1;
  }
  for (int i = 0; i < NPROC; i++) {
    initlock(&proc[i].lock, "proc");
    proc[i].state = UNUSED;
    proc[i].kstack = KSTACK(i);
    proc[i].pagetable = 0;
    proc[i].trapframe = 0;
    proc[i].parent = 0;
    proc[i].pid = 0;
    proc[i].sz = 0;
    proc[i].heap_base = 0;
  }
}

void
proc_mapstacks(pagetable_t kpgtbl)
{
  for (int i = 0; i < NPROC; i++) {
    char *pa = (char *)kalloc();
    if (pa == 0)
      panic("proc_mapstacks: kalloc");
    uint64 va = KSTACK(i);
    if (mappages(kpgtbl, va, PGSIZE, (uint64)pa, PTE_R | PTE_W) != 0)
      panic("proc_mapstacks: mappages");
  }
}

pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable = uvmcreate();
  if (pagetable == 0)
    return 0;

  if (mappages(pagetable, TRAMPOLINE, PGSIZE,
               (uint64)trampoline, PTE_R | PTE_X) != 0) {
    uvmfree(pagetable, 0);
    return 0;
  }

  if (mappages(pagetable, TRAPFRAME, PGSIZE,
               (uint64)(p->trapframe), PTE_R | PTE_W) != 0) {
    uvmunmap(pagetable, TRAMPOLINE, 1, 0, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0, 0);
  uvmfree(pagetable, sz);
}

static void
freeproc(struct proc *p)
{
  if (p->trapframe) {
    kfree(p->trapframe);
    p->trapframe = 0;
  }
  if (p->pagetable) {
    proc_freepagetable(p->pagetable, p->sz);
    p->pagetable = 0;
  }
  p->sz = 0;
  p->heap_base = 0;
  p->pid = 0;
  p->parent = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->cpu_ticks = 0;
  p->last_slice_ticks = 0;
  p->tickets = 0;
  p->base_prio = 0;
  p->eff_prio = 0;
  p->wait_ticks = 0;
  p->name[0] = '\0';
  p->state = UNUSED;
}

// Look in proc[] for an UNUSED slot.
// If found, initialize state and return with p->lock held.
static struct proc *
allocproc(void)
{
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED) {
      release(&p->lock);
      continue;
    }

    p->pid = allocpid();
    p->state = USED;
    p->trapframe = (struct trapframe *)kalloc();
    if (p->trapframe == 0) {
      freeproc(p);
      release(&p->lock);
      return 0;
    }

    p->pagetable = proc_pagetable(p);
    if (p->pagetable == 0) {
      freeproc(p);
      release(&p->lock);
      return 0;
    }

    p->xstate = 0;
    p->killed = 0;
    p->chan = 0;
    p->parent = 0;
    p->sz = 0;
    p->heap_base = 0;
    p->cpu_ticks = 0;
    p->last_slice_ticks = 0;
    p->tickets = DEFAULT_TICKETS;
    p->base_prio = 1;
    p->eff_prio = 1;
    p->wait_ticks = 0;
    p->name[0] = '\0';
    memset_bytes(&p->context, 0, sizeof(p->context));
    p->context.ra = (uint64)forkret;
    p->context.sp = p->kstack + PGSIZE;
    return p;
  }
  return 0;
}

static int
load_segment(pagetable_t pt, uint64 va_start, uint64 va_end,
             const uchar *bin, uint64 bin_size, int perm)
{
  for (uint64 va = va_start; va < va_end; va += PGSIZE) {
    char *mem = (char *)kalloc();
    if (mem == 0)
      return -1;
    if (va < bin_size) {
      uint64 n = bin_size - va;
      if (n > PGSIZE)
        n = PGSIZE;
      memmove_bytes(mem, bin + va, n);
    }
    if (mappages(pt, va, PGSIZE, (uint64)mem, perm) != 0) {
      kfree(mem);
      return -1;
    }
  }
  return 0;
}

static const struct program_entry *
find_program(const char *name)
{
  const struct program_entry *entry = &_uprog_table;
  while (entry->start != 0) {
    if (same_name(name, entry->name))
      return entry;
    entry = (const struct program_entry *)((entry->end + 7) & ~7UL);
  }
  return 0;
}

static int
exec_into(struct proc *p, const char *name)
{
  if (p == 0)
    return -1;

  const struct program_entry *entry = find_program(name);
  if (entry == 0 || entry->end <= entry->start)
    return -1;

  uint64 bin_size = entry->end - entry->start;
  uint64 text_limit = entry->text_limit;
  uint64 memsz = entry->memsz;
  if (text_limit == 0 || (text_limit % PGSIZE) != 0)
    return -1;
  if (memsz < bin_size || entry->entry_va >= text_limit)
    return -1;

  uint64 data_end = PGROUNDUP(memsz);
  if (data_end < text_limit)
    return -1;

  uint64 guard_sz = (uint64)LAB3_GUARD_PAGES * PGSIZE;
  uint64 stack_base = data_end + guard_sz;
  uint64 stack_top = stack_base + (uint64)USERSTACK * PGSIZE;
  if (stack_base < data_end || stack_top < stack_base || stack_top >= TRAPFRAME)
    return -1;

  pagetable_t new_pt = proc_pagetable(p);
  if (new_pt == 0)
    return -1;

  const uchar *bin = (const uchar *)entry->start;
  if (load_segment(new_pt, 0, text_limit, bin, bin_size,
                   PTE_R | PTE_X | PTE_U) != 0) {
    proc_freepagetable(new_pt, text_limit);
    return -1;
  }

  if (data_end > text_limit &&
      load_segment(new_pt, text_limit, data_end, bin, bin_size,
                   PTE_R | PTE_W | PTE_U) != 0) {
    proc_freepagetable(new_pt, data_end);
    return -1;
  }

  // Leave [data_end, stack_base) unmapped as guard pages.
  for (uint64 va = stack_base; va < stack_top; va += PGSIZE) {
    char *mem = (char *)kalloc();
    if (mem == 0 ||
        mappages(new_pt, va, PGSIZE, (uint64)mem, PTE_R | PTE_W | PTE_U) != 0) {
      if (mem)
        kfree(mem);
      proc_freepagetable(new_pt, stack_top);
      return -1;
    }
  }

  pagetable_t old_pt = p->pagetable;
  uint64 old_sz = p->sz;
  p->pagetable = new_pt;
  p->sz = stack_top;
  p->heap_base = stack_top;
  memset_bytes(p->trapframe, 0, sizeof(*p->trapframe));
  p->trapframe->epc = entry->entry_va;
  p->trapframe->sp = stack_top;
  copy_name(p->name, name, sizeof(p->name));

  if (old_pt != 0)
    proc_freepagetable(old_pt, old_sz);

  return 0;
}

int
proc_exec(const char *name)
{
  return exec_into(myproc(), name);
}

void
userinit(void)
{
  struct proc *p = allocproc();
  if (p == 0)
    panic("userinit: allocproc");

  initproc = p;
  release(&p->lock);

  if (exec_into(p, "sh") < 0)
    panic("userinit: cannot load sh");

  // Separate Lab 1 banner output (no trailing newline) from the dump block.
  printf("\n");
  dump_pagetable(p->pagetable);

  acquire(&p->lock);
  p->state = RUNNABLE;
  release(&p->lock);
}

// Per-CPU scheduler implementing Policy ID 9:
// 2-level priority (1 = high, 0 = low) with round-robin cursor rr_idx
// within each level and 8-tick aging from level 0 to level 1.
void
scheduler(void)
{
  struct cpu *c = mycpu();
  c->proc = 0;

  for (;;) {
    intr_on();
    int found = 0;
    int start = (c->rr_idx + 1) % NPROC;

    for (int prio = 1; prio >= 0 && !found; prio--) {
      for (int off = 0; off < NPROC; off++) {
        int idx = (start + off) % NPROC;
        struct proc *p = &proc[idx];
        acquire(&p->lock);
        if (p->state == RUNNABLE && p->eff_prio == prio) {
          c->rr_idx = idx;
          p->state = RUNNING;
          p->wait_ticks = 0;
          p->last_slice_ticks = 0;
          c->proc = p;

          swtch(&c->context, &p->context);

          c->proc = 0;
          found = 1;
          release(&p->lock);
          break;
        }
        release(&p->lock);
      }
    }

    if (!found) {
      intr_on();
      asm volatile("wfi");
    }
  }
}

void
sched(void)
{
  struct proc *p = myproc();
  if (!holding(&p->lock))
    panic("sched p->lock");
  if (mycpu()->noff != 1)
    panic("sched locks");
  if (p->state == RUNNING)
    panic("sched running");
  if (intr_get())
    panic("sched interruptible");

  int intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();

#ifdef LAB4_REPRO_LOST_WAKEUP
  // Deliberately unsafe order for Stage 3 lost-wakeup reproduction only.
  release(lk);
  for (volatile int d = 0; d < 1000000; d++)
    ;
  acquire(&p->lock);
#else
  // Acquire p->lock before releasing lk so wakeup() cannot miss the transition.
  acquire(&p->lock);
  release(lk);
#endif

  p->chan = chan;
  p->state = SLEEPING;

  sched();

  p->chan = 0;
  release(&p->lock);
  acquire(lk);
}

void
wakeup(void *chan)
{
  struct proc *cur = myproc();
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if (p != cur) {
      acquire(&p->lock);
      if (p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
      }
      release(&p->lock);
    }
  }
}

// Advance aging counters for RUNNABLE low-priority processes once per global tick.
void
proc_on_tick(void)
{
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == RUNNABLE) {
      p->wait_ticks++;
      if (p->wait_ticks >= AGING_TICKS && p->eff_prio < 1) {
        p->eff_prio = 1;
        p->wait_ticks = 0;
      }
    }
    release(&p->lock);
  }
}

int
proc_getpid(void)
{
  return myproc()->pid;
}

int
proc_killed(struct proc *p)
{
  if (p == 0)
    return 0;
  acquire(&p->lock);
  int k = p->killed;
  release(&p->lock);
  return k;
}

int
proc_kill(int pid)
{
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->pid == pid && p->state != UNUSED) {
      p->killed = 1;
      if (p->state == SLEEPING) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

int
proc_fork(void)
{
  struct proc *p = myproc();
  struct proc *np = allocproc();
  if (np == 0)
    return -1;

  if (uvmcopy(p->pagetable, np->pagetable, p->sz) < 0) {
    freeproc(np);
    release(&np->lock);
    return -1;
  }

  np->sz = p->sz;
  np->heap_base = p->heap_base;
  *(np->trapframe) = *(p->trapframe);
  np->trapframe->a0 = 0;
  copy_name(np->name, p->name, sizeof(np->name));

  int pid = np->pid;
  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  acquire(&np->lock);
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

int
proc_wait(uint64 status_va)
{
  struct proc *p = myproc();
  if (status_va != 0 &&
      uvm_check_access(p->pagetable, status_va, sizeof(int),
                       PTE_V | PTE_U | PTE_W) != 0)
    return -1;

  acquire(&wait_lock);
  for (;;) {
    int have_kids = 0;
    for (struct proc *np = proc; np < &proc[NPROC]; np++) {
      if (np->parent != p)
        continue;
      acquire(&np->lock);
      have_kids = 1;
      if (np->state == ZOMBIE) {
        int pid = np->pid;
        int xstate = np->xstate;
        if (status_va != 0 &&
            copyout(p->pagetable, status_va, (const char *)&xstate,
                    sizeof(xstate)) < 0) {
          release(&np->lock);
          release(&wait_lock);
          return -1;
        }
        freeproc(np);
        release(&np->lock);
        release(&wait_lock);
        return pid;
      }
      release(&np->lock);
    }

    if (!have_kids || proc_killed(p)) {
      release(&wait_lock);
      return -1;
    }

    sleep(p, &wait_lock);
  }
}

static void
reparent(struct proc *p)
{
  for (struct proc *np = proc; np < &proc[NPROC]; np++) {
    if (np->parent == p) {
      np->parent = initproc;
      wakeup(initproc);
    }
  }
}

void
proc_exit(int status)
{
  struct proc *p = myproc();
  if (p == initproc)
    panic("init/sh exited");

  acquire(&wait_lock);
  reparent(p);
  wakeup(p->parent);

  acquire(&p->lock);
  p->xstate = status;
  p->state = ZOMBIE;
  release(&wait_lock);

  sched();
  panic("zombie exit");
}

uint64
proc_sbrk(int n, int policy)
{
  (void)policy;
  struct proc *p = myproc();
  uint64 oldsz = p->sz;
  if (n == 0)
    return oldsz;

  long target = (long)oldsz + (long)n;
  if (target < (long)p->heap_base || (uint64)target >= TRAPFRAME)
    return (uint64)-1;

  if (n > 0) {
    if (uvmalloc(p->pagetable, oldsz, (uint64)target, PTE_W) == 0)
      return (uint64)-1;
  } else {
    uvmdealloc(p->pagetable, oldsz, (uint64)target);
  }

  p->sz = (uint64)target;
  sfence_vma();
  return oldsz;
}

int
proc_pause(int n)
{
  if (n < 0)
    return -1;
  if (n == 0)
    return 0;

  struct proc *p = myproc();
  acquire(&tickslock);
  uint ticks0 = ticks;
  while (ticks - ticks0 < (uint)n) {
    if (proc_killed(p)) {
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

int
proc_schedstat(int pid, uint64 cpu_va, uint64 slice_va)
{
  if (cpu_va == 0 || slice_va == 0)
    return -1;
  if (pid != -1 && pid <= 0)
    return -1;

  struct proc *cur = myproc();
  int cpu_ticks = 0;
  int last_slice = 0;
  int found = 0;

  if (pid == -1) {
    acquire(&cur->lock);
    cpu_ticks = cur->cpu_ticks;
    last_slice = cur->last_slice_ticks;
    found = 1;
    release(&cur->lock);
  } else {
    for (struct proc *p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if (p->pid == pid &&
          (p->state == RUNNING || p->state == RUNNABLE || p->state == SLEEPING)) {
        cpu_ticks = p->cpu_ticks;
        last_slice = p->last_slice_ticks;
        found = 1;
        release(&p->lock);
        break;
      }
      release(&p->lock);
    }
  }

  if (!found)
    return -1;

  if (copyout(cur->pagetable, cpu_va, (const char *)&cpu_ticks, sizeof(cpu_ticks)) < 0)
    return -1;
  if (copyout(cur->pagetable, slice_va, (const char *)&last_slice, sizeof(last_slice)) < 0)
    return -1;
  return 0;
}

int
proc_setickets(int tickets)
{
  if (tickets < 1)
    return -1;

  struct proc *p = myproc();
  int prio = (tickets < DEFAULT_TICKETS) ? 0 : 1;

  acquire(&p->lock);
  p->tickets = tickets;
  p->base_prio = prio;
  p->eff_prio = prio;
  p->wait_ticks = 0;
  release(&p->lock);
  return 0;
}

int
proc_dump_pagetable(int pid)
{
  struct proc *target = 0;
  if (pid <= 0) {
    target = myproc();
    if (target == 0 || target->pagetable == 0)
      return -1;
    dump_pagetable(target->pagetable);
    return 0;
  }

  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->pid == pid &&
        (p->state == RUNNING || p->state == RUNNABLE || p->state == SLEEPING) &&
        p->pagetable != 0) {
      dump_pagetable(p->pagetable);
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}
