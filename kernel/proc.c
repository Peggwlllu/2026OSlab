#include "lab2.h"
#include "defs.h"
#include "memlayout.h"
#include "riscv.h"

struct program_entry {
  uint64 start;
  uint64 end;
  char name[];
};

enum child_state { CHILD_EMPTY, CHILD_READY, CHILD_SCHEDULED, CHILD_RUNNING, CHILD_DONE };

struct task {
  int pid;
  struct trapframe frame;
  uchar memory[LAB2_USER_SIZE];
};

extern char kernel_end[];
extern const struct program_entry _uprog_table;
extern void usertrapret(void);
extern void userret(uint64 satp) __attribute__((noreturn));

static struct task shell, child;
static struct task *current;
static enum child_state child_state;
static uint next_pid = 2;
static uint64 wait_status;
static int exit_status;

static void
copy_bytes(void *to, const void *from, uint64 n)
{
  uchar *dst = to;
  const uchar *src = from;
  for (uint64 i = 0; i < n; i++)
    dst[i] = src[i];
}

static void
clear_bytes(void *address, uint64 n)
{
  uchar *dst = address;
  for (uint64 i = 0; i < n; i++)
    dst[i] = 0;
}

static int
same_name(const char *a, const char *b)
{
  while (*a && *a == *b) {
    a++;
    b++;
  }
  return *a == *b;
}

int
proc_user_range(uint64 address, uint64 size)
{
  return address >= LAB2_USER_BASE && address < LAB2_USER_TOP &&
         size <= LAB2_USER_TOP - address;
}

int
proc_getpid(void)
{
  return current->pid;
}

int
proc_exec(const char *name)
{
  const struct program_entry *entry = &_uprog_table;
  while (entry->start != 0) {
    if (same_name(name, entry->name)) {
      if (entry->end <= entry->start ||
          entry->end - entry->start > LAB2_STACK_BASE - LAB2_USER_BASE)
        return -1;

      void *base = (void *)LAB2_USER_BASE;
      clear_bytes(base, LAB2_USER_SIZE);
      copy_bytes(base, (const void *)entry->start, entry->end - entry->start);
      clear_bytes(LIVE_FRAME, sizeof(*LIVE_FRAME));
      LIVE_FRAME->epc = LAB2_USER_BASE;
      LIVE_FRAME->sp = LAB2_USER_TOP;
      return 0;
    }
    // The generator places the binary before the next aligned record.
    entry = (const struct program_entry *)((entry->end + 7) & ~7UL);
  }
  return -1;
}

int
proc_fork(void)
{
  if (current != &shell || child_state != CHILD_EMPTY)
    return -1;

  child.pid = next_pid++;
  if (next_pid > 0x7fffffffU)
    next_pid = 2;
  copy_bytes(&child.frame, LIVE_FRAME, sizeof(child.frame));
  child.frame.a0 = 0;
  copy_bytes(child.memory, (const void *)LAB2_USER_BASE, sizeof(child.memory));
  child_state = CHILD_READY;
  return child.pid;
}

int
proc_wait(uint64 status)
{
  if (current != &shell || child_state != CHILD_READY)
    return -1;
  if (status != 0 && !proc_user_range(status, sizeof(exit_status)))
    return -1;

  wait_status = status;
  child_state = CHILD_SCHEDULED;
  return child.pid;
}

static void
halt(const char *reason)
{
  printf("lab2: %s\n", reason);
  uartflush();
  for (;;)
    asm volatile("wfi");
}

void
proc_exit(int status)
{
  if (current == &shell)
    halt("shell exited");
  exit_status = status;
  child_state = CHILD_DONE;
}

static void
restore_task(struct task *task)
{
  copy_bytes((void *)LAB2_USER_BASE, task->memory, sizeof(task->memory));
  copy_bytes(LIVE_FRAME, &task->frame, sizeof(task->frame));
  current = task;
}

void
proc_resume(void)
{
  if (child_state == CHILD_SCHEDULED) {
    // The saved parent a0 already contains the result of wait.
    copy_bytes(&shell.frame, LIVE_FRAME, sizeof(shell.frame));
    copy_bytes(shell.memory, (const void *)LAB2_USER_BASE, sizeof(shell.memory));
    restore_task(&child);
    child_state = CHILD_RUNNING;
  } else if (child_state == CHILD_DONE) {
    restore_task(&shell);
    if (wait_status != 0)
      copy_bytes((void *)wait_status, &exit_status, sizeof(exit_status));
    child_state = CHILD_EMPTY;
  }
}

void
lab2boot(void)
{
  _Static_assert(LAB2_TRAPFRAME + PGSIZE <= LAB2_USER_BASE, "reserved trapframe page");
  _Static_assert(LAB2_USER_TOP <= PHYSTOP, "user area must be in RAM");
  _Static_assert(LAB2_USER_TOP - LAB2_STACK_BASE == PGSIZE, "one-page user stack");
  _Static_assert(LAB2_USER_TOP % 16 == 0, "user ABI stack alignment");

  if ((uint64)kernel_end > LAB2_TRAPFRAME)
    halt("kernel overlaps reserved Lab 2 memory");
  current = &shell;
  shell.pid = 1;
  if (proc_exec("sh") < 0)
    halt("cannot load sh");
  trapinit();
  usertrapret();
  userret(0);
}
