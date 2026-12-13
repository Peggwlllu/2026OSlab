#include "types.h"
#include "course_sid.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "vm.h"
#include "defs.h"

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

static struct proc proc[NPROC];
static struct proc *current_proc;
static struct proc *initproc;
static struct context scheduler_context;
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

static void
forkret(void)
{
  usertrapret();
}

struct proc *
myproc(void)
{
  return current_proc;
}

void
procinit(void)
{
  for (int i = 0; i < NPROC; i++) {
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

static struct proc *
allocproc(void)
{
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if (p->state != UNUSED)
      continue;

    p->trapframe = (struct trapframe *)kalloc();
    if (p->trapframe == 0)
      return 0;

    p->pagetable = proc_pagetable(p);
    if (p->pagetable == 0) {
      kfree(p->trapframe);
      p->trapframe = 0;
      return 0;
    }

    p->pid = next_pid++;
    if (next_pid > 0x7fffffff)
      next_pid = 2;
    p->state = USED;
    p->xstate = 0;
    p->parent = 0;
    p->sz = 0;
    p->heap_base = 0;
    p->name[0] = '\0';
    memset_bytes(&p->context, 0, sizeof(p->context));
    p->context.ra = (uint64)forkret;
    p->context.sp = p->kstack + PGSIZE;
    return p;
  }
  return 0;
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
  p->xstate = 0;
  p->name[0] = '\0';
  p->state = UNUSED;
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

int
proc_exec(const char *name)
{
  struct proc *p = myproc();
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

void
userinit(void)
{
  struct proc *p = allocproc();
  if (p == 0)
    panic("userinit: allocproc");

  initproc = p;
  current_proc = p;
  if (proc_exec("sh") < 0)
    panic("userinit: cannot load sh");
  current_proc = 0;

  // Separate Lab 1 banner output (no trailing newline) from the dump block.
  printf("\n");
  dump_pagetable(p->pagetable);
  p->state = RUNNABLE;
}

void
scheduler(void)
{
  for (;;) {
    intr_off();
    int found = 0;
    for (struct proc *p = proc; p < &proc[NPROC]; p++) {
      if (p->state == RUNNABLE) {
        p->state = RUNNING;
        current_proc = p;
        swtch(&scheduler_context, &p->context);
        current_proc = 0;
        found = 1;
      }
    }
    if (!found) {
      // Wait with SIE off to avoid a lost wakeup, then briefly service IRQs.
      asm volatile("wfi" ::: "memory");
      intr_on();
      intr_off();
    }
  }
}

void
sched(void)
{
  struct proc *p = myproc();
  if (p == 0 || p->state == RUNNING)
    panic("sched");
  if (intr_get())
    panic("sched: interrupts enabled");
  swtch(&p->context, &scheduler_context);
}

void
yield(void)
{
  struct proc *p = myproc();
  if (p == 0)
    return;
  p->state = RUNNABLE;
  sched();
}

void
wakeup_readers(void)
{
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if (p->state == SLEEPING)
      p->state = RUNNABLE;
  }
}

int
proc_getpid(void)
{
  return myproc()->pid;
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
    return -1;
  }

  np->sz = p->sz;
  np->heap_base = p->heap_base;
  *(np->trapframe) = *(p->trapframe);
  np->trapframe->a0 = 0;
  np->parent = p;
  copy_name(np->name, p->name, sizeof(np->name));
  np->state = RUNNABLE;
  return np->pid;
}

int
proc_wait(uint64 status_va)
{
  struct proc *p = myproc();
  if (status_va != 0 &&
      uvm_check_access(p->pagetable, status_va, sizeof(int),
                       PTE_V | PTE_U | PTE_W) != 0)
    return -1;

  for (;;) {
    int have_kids = 0;
    for (struct proc *np = proc; np < &proc[NPROC]; np++) {
      if (np->parent != p)
        continue;
      have_kids = 1;
      if (np->state == ZOMBIE) {
        int pid = np->pid;
        if (status_va != 0 &&
            copyout(p->pagetable, status_va, (const char *)&np->xstate,
                    sizeof(np->xstate)) < 0) {
          freeproc(np);
          return -1;
        }
        freeproc(np);
        return pid;
      }
    }
    if (!have_kids)
      return -1;

    p->state = SLEEPING;
    sched();
  }
}

void
proc_exit(int status)
{
  struct proc *p = myproc();
  if (p == initproc)
    panic("init/sh exited");

  for (struct proc *np = proc; np < &proc[NPROC]; np++) {
    if (np->parent == p) {
      np->parent = initproc;
      if (initproc && initproc->state == SLEEPING)
        initproc->state = RUNNABLE;
    }
  }

  if (p->parent && p->parent->state == SLEEPING)
    p->parent->state = RUNNABLE;

  p->xstate = status;
  p->state = ZOMBIE;
  sched();
  panic("zombie exit");
}

uint64
proc_sbrk(int n, int policy)
{
  (void)policy; // Lab 3 handles both SBRK_EAGER and SBRK_LAZY eagerly.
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
proc_dump_pagetable(int pid)
{
  struct proc *target = 0;
  if (pid <= 0) {
    target = myproc();
  } else {
    for (struct proc *p = proc; p < &proc[NPROC]; p++) {
      if (p->state != UNUSED && p->pid == pid && p->pagetable != 0) {
        target = p;
        break;
      }
    }
  }
  if (target == 0 || target->pagetable == 0)
    return -1;
  dump_pagetable(target->pagetable);
  return 0;
}
