#ifndef KERNEL_SPINLOCK_H
#define KERNEL_SPINLOCK_H

#include "types.h"

struct cpu;

struct spinlock {
  uint locked;       // Is the lock held?
  char *name;        // Name of lock (for debugging).
  struct cpu *cpu;   // The CPU holding the lock.
};

#endif // KERNEL_SPINLOCK_H
