#include "types.h"
#include "course_sid.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

extern char trampoline[];

static pagetable_t kernel_pagetable;

void
memset_bytes(void *dst, int c, uint64 n)
{
  uchar *p = (uchar *)dst;
  for (uint64 i = 0; i < n; i++)
    p[i] = (uchar)c;
}

void
memmove_bytes(void *dst, const void *src, uint64 n)
{
  uchar *d = (uchar *)dst;
  const uchar *s = (const uchar *)src;
  if (d == s || n == 0)
    return;
  if (d < s) {
    for (uint64 i = 0; i < n; i++)
      d[i] = s[i];
  } else {
    for (uint64 i = n; i > 0; i--)
      d[i - 1] = s[i - 1];
  }
}

static int
table_is_empty(pagetable_t pt)
{
  for (int i = 0; i < 512; i++) {
    if (pt[i] & PTE_V)
      return 0;
  }
  return 1;
}

// Traverse SV39 page table to the leaf PTE for `va`.
// If `alloc != 0` and an intermediate page table is missing, allocate it.
// If allocating L0 fails after newly allocating L1, roll back L1 immediately.
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  if (va >= MAXVA)
    return 0;

  pte_t *p2 = &pagetable[PX(2, va)];
  pagetable_t l1;
  int alloc_l1 = 0;

  if (*p2 & PTE_V) {
    if (*p2 & (PTE_R | PTE_W | PTE_X))
      panic("walk: unexpected L2 leaf");
    l1 = (pagetable_t)PTE2PA(*p2);
  } else {
    if (!alloc)
      return 0;
    l1 = (pagetable_t)kalloc();
    if (l1 == 0)
      return 0;
    *p2 = PA2PTE(l1) | PTE_V;
    alloc_l1 = 1;
  }

  pte_t *p1 = &l1[PX(1, va)];
  pagetable_t l0;

  if (*p1 & PTE_V) {
    if (*p1 & (PTE_R | PTE_W | PTE_X))
      panic("walk: unexpected L1 leaf");
    l0 = (pagetable_t)PTE2PA(*p1);
  } else {
    if (!alloc)
      return 0;
    l0 = (pagetable_t)kalloc();
    if (l0 == 0) {
      if (alloc_l1) {
        *p2 = 0;
        kfree(l1);
      }
      return 0;
    }
    *p1 = PA2PTE(l0) | PTE_V;
  }

  return &l0[PX(0, va)];
}

// Reclaim any intermediate L0/L1 page tables covering [va_first, va_last]
// that have zero valid entries remaining.
static void
prune_empty_tables(pagetable_t pagetable, uint64 va_first, uint64 va_last)
{
  const uint64 L0_SPAN = 1ULL << PXSHIFT(1); // 2 MiB per L0 table
  const uint64 L1_SPAN = 1ULL << PXSHIFT(2); // 1 GiB per L1 table

  uint64 start0 = va_first & ~(L0_SPAN - 1);
  uint64 end0 = va_last & ~(L0_SPAN - 1);
  for (uint64 a = start0;; a += L0_SPAN) {
    pte_t *p2 = &pagetable[PX(2, a)];
    if (*p2 & PTE_V) {
      pagetable_t l1 = (pagetable_t)PTE2PA(*p2);
      pte_t *p1 = &l1[PX(1, a)];
      if ((*p1 & PTE_V) && ((*p1 & (PTE_R | PTE_W | PTE_X)) == 0)) {
        pagetable_t l0 = (pagetable_t)PTE2PA(*p1);
        if (table_is_empty(l0)) {
          *p1 = 0;
          kfree(l0);
        }
      }
    }
    if (a == end0)
      break;
  }

  uint64 start1 = va_first & ~(L1_SPAN - 1);
  uint64 end1 = va_last & ~(L1_SPAN - 1);
  for (uint64 a = start1;; a += L1_SPAN) {
    pte_t *p2 = &pagetable[PX(2, a)];
    if ((*p2 & PTE_V) && ((*p2 & (PTE_R | PTE_W | PTE_X)) == 0)) {
      pagetable_t l1 = (pagetable_t)PTE2PA(*p2);
      if (table_is_empty(l1)) {
        *p2 = 0;
        kfree(l1);
      }
    }
    if (a == end1)
      break;
  }
}

// Create PTEs for virtual addresses starting at `va` covering `size` bytes
// mapping to physical addresses starting at `pa`.
// On allocation failure midway, rolls back all leaf PTEs installed by this call
// and frees any intermediate page tables that became empty. Caller retains
// ownership of the target `pa` physical pages.
int
mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm)
{
  if (size == 0)
    return -1;
  if ((perm & (PTE_R | PTE_W | PTE_X)) == 0)
    panic("mappages: leaf must have R/W/X");

  uint64 first = PGROUNDDOWN(va);
  if (va + size < va)
    return -1;
  uint64 last = PGROUNDDOWN(va + size - 1);
  if (last >= MAXVA)
    return -1;

  uint64 a = first;
  uint64 cur_pa = pa;

  for (;;) {
    pte_t *pte = walk(pagetable, a, 1);
    if (pte == 0) {
      if (a > first) {
        for (uint64 r = first; r < a; r += PGSIZE) {
          pte_t *rp = walk(pagetable, r, 0);
          if (rp)
            *rp = 0;
        }
        sfence_vma();
        prune_empty_tables(pagetable, first, a - PGSIZE);
      }
      return -1;
    }
    if (*pte & PTE_V)
      panic("mappages: remap");
    *pte = PA2PTE(cur_pa) | perm | PTE_V;
    if (a == last)
      break;
    a += PGSIZE;
    cur_pa += PGSIZE;
  }

  return 0;
}

pagetable_t
uvmcreate(void)
{
  return (pagetable_t)kalloc();
}

void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free, int allow_holes)
{
  if ((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");
  if (npages == 0)
    return;

  uint64 end_va = va + (npages - 1) * PGSIZE;
  if (end_va < va || end_va >= MAXVA)
    panic("uvmunmap: range out of bounds");

  int active = (MAKE_SATP(pagetable) == r_satp());
  for (uint64 a = va; ; a += PGSIZE) {
    pte_t *pte = walk(pagetable, a, 0);
    if (pte == 0 || !(*pte & PTE_V)) {
      if (!allow_holes)
        panic("uvmunmap: not mapped");
    } else {
      if ((*pte & (PTE_R | PTE_W | PTE_X)) == 0)
        panic("uvmunmap: not a leaf");
      uint64 pa = PTE2PA(*pte);
      // Invalidate PTE before freeing underlying physical page.
      *pte = 0;
      if (do_free) {
        if (active)
          sfence_vma();
        kfree((void *)pa);
      }
    }
    if (a == end_va)
      break;
  }

  sfence_vma();
  prune_empty_tables(pagetable, va, end_va);
}

static void
freewalk_level(pagetable_t pagetable, int level)
{
  for (int i = 0; i < 512; i++) {
    pte_t pte = pagetable[i];
    if (pte & PTE_V) {
      if ((pte & (PTE_R | PTE_W | PTE_X)) != 0 || level == 0)
        panic("freewalk: leaf still mapped");
      pagetable_t child = (pagetable_t)PTE2PA(pte);
      freewalk_level(child, level - 1);
      pagetable[i] = 0;
    }
  }
  kfree((void *)pagetable);
}

void
freewalk(pagetable_t pagetable)
{
  freewalk_level(pagetable, 2);
}

void
uvmfree(pagetable_t pagetable, uint64 sz)
{
  if (sz > 0)
    uvmunmap(pagetable, 0, PGROUNDUP(sz) / PGSIZE, 1, 1);
  freewalk(pagetable);
}

uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  if (newsz < oldsz)
    return oldsz;

  uint64 start = PGROUNDUP(oldsz);
  for (uint64 a = start; a < newsz; a += PGSIZE) {
    char *mem = (char *)kalloc();
    if (mem == 0) {
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    if (mappages(pagetable, a, PGSIZE, (uint64)mem, PTE_R | PTE_U | xperm) != 0) {
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;
}

uint64
uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  if (newsz >= oldsz)
    return oldsz;

  uint64 old_top = PGROUNDUP(oldsz);
  uint64 new_top = PGROUNDUP(newsz);
  if (new_top < old_top) {
    uint64 npages = (old_top - new_top) / PGSIZE;
    uvmunmap(pagetable, new_top, npages, 1, 1);
  }
  return newsz;
}

int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  for (uint64 i = 0; i < sz; i += PGSIZE) {
    pte_t *pte = walk(old, i, 0);
    if (pte == 0 || !(*pte & PTE_V))
      continue; // Skip guard page holes cleanly.
    if ((*pte & (PTE_R | PTE_W | PTE_X)) == 0)
      panic("uvmcopy: non-leaf PTE");

    uint64 pa = PTE2PA(*pte);
    int flags = (int)(PTE_FLAGS(*pte) & (PTE_R | PTE_W | PTE_X | PTE_U));
    char *mem = (char *)kalloc();
    if (mem == 0) {
      if (i > 0)
        uvmunmap(new, 0, i / PGSIZE, 1, 1);
      return -1;
    }
    memmove_bytes(mem, (const void *)pa, PGSIZE);
    if (mappages(new, i, PGSIZE, (uint64)mem, flags) != 0) {
      kfree(mem);
      if (i > 0)
        uvmunmap(new, 0, i / PGSIZE, 1, 1);
      return -1;
    }
  }
  return 0;
}

static uint64
walkaddr_perm(pagetable_t pagetable, uint64 va, int req_flags)
{
  if (va >= MAXVA)
    return 0;
  pte_t *pte = walk(pagetable, PGROUNDDOWN(va), 0);
  if (pte == 0)
    return 0;
  if ((*pte & (PTE_R | PTE_W | PTE_X)) == 0)
    return 0;
  if (((int)(*pte) & req_flags) != req_flags)
    return 0;
  return PTE2PA(*pte);
}

int
uvm_check_access(pagetable_t pagetable, uint64 va, uint64 len, int req_flags)
{
  if (len == 0)
    return 0;
  if (va >= MAXVA || va + len < va || va + len > MAXVA)
    return -1;

  uint64 cur = PGROUNDDOWN(va);
  uint64 last = PGROUNDDOWN(va + len - 1);
  for (;;) {
    if (walkaddr_perm(pagetable, cur, req_flags) == 0)
      return -1;
    if (cur == last)
      break;
    cur += PGSIZE;
  }
  return 0;
}

int
copyout(pagetable_t pagetable, uint64 dstva, const char *src, uint64 len)
{
  while (len > 0) {
    uint64 va0 = PGROUNDDOWN(dstva);
    uint64 pa0 = walkaddr_perm(pagetable, va0, PTE_V | PTE_U | PTE_W);
    if (pa0 == 0)
      return -1;
    uint64 n = PGSIZE - (dstva - va0);
    if (n > len)
      n = len;
    memmove_bytes((void *)(pa0 + (dstva - va0)), src, n);
    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

int
copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len)
{
  while (len > 0) {
    uint64 va0 = PGROUNDDOWN(srcva);
    uint64 pa0 = walkaddr_perm(pagetable, va0, PTE_V | PTE_U | PTE_R);
    if (pa0 == 0)
      return -1;
    uint64 n = PGSIZE - (srcva - va0);
    if (n > len)
      n = len;
    memmove_bytes(dst, (const void *)(pa0 + (srcva - va0)), n);
    len -= n;
    dst += n;
    srcva = va0 + PGSIZE;
  }
  return 0;
}

int
copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max)
{
  uint64 copied = 0;
  while (copied < max) {
    uint64 va0 = PGROUNDDOWN(srcva);
    uint64 pa0 = walkaddr_perm(pagetable, va0, PTE_V | PTE_U | PTE_R);
    if (pa0 == 0)
      return -1;
    uint64 n = PGSIZE - (srcva - va0);
    if (n > max - copied)
      n = max - copied;
    const char *p = (const char *)(pa0 + (srcva - va0));
    for (uint64 i = 0; i < n; i++) {
      dst[copied] = p[i];
      if (p[i] == '\0')
        return (int)copied;
      copied++;
    }
    srcva = va0 + PGSIZE;
  }
  return -1;
}

static void
kvmmap(pagetable_t kpgtbl, uint64 va, uint64 pa, uint64 sz, int perm)
{
  if (mappages(kpgtbl, va, sz, pa, perm) != 0)
    panic("kvmmap");
}

void
kvminit(void)
{
  pagetable_t kpgtbl = uvmcreate();
  if (kpgtbl == 0)
    panic("kvminit: out of memory");

  // Required MMIO peripherals: UART0 and PLIC.
  // CLINT is omitted in S-mode because timer access uses rdtime/stimecmp CSRs
  // (M-mode timerinit/machine_timervec access CLINT physically before mret/trap).
  kvmmap(kpgtbl, UART0, UART0, PGSIZE, PTE_R | PTE_W);
  kvmmap(kpgtbl, PLIC, PLIC, 0x400000, PTE_R | PTE_W);

  // Identity map kernel image and all usable RAM up to PHYSTOP.
  // Transitional RWX on [KERNBASE, PHYSTOP) since prebuilt kernel.ld lacks etext.
  kvmmap(kpgtbl, KERNBASE, KERNBASE, PHYSTOP - KERNBASE, PTE_R | PTE_W | PTE_X);

  // Map trampoline at the highest virtual page shared with user space.
  kvmmap(kpgtbl, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);

  // Allocate and map per-process kernel stacks under TRAMPOLINE with guard gaps.
  proc_mapstacks(kpgtbl);

  kernel_pagetable = kpgtbl;
}

void
kvminithart(void)
{
  sfence_vma();
  w_satp(MAKE_SATP(kernel_pagetable));
  sfence_vma();
}

static void
format_perm(pte_t pte, char buf[5])
{
  buf[0] = (pte & PTE_R) ? 'r' : '-';
  buf[1] = (pte & PTE_W) ? 'w' : '-';
  buf[2] = (pte & PTE_X) ? 'x' : '-';
  buf[3] = (pte & PTE_U) ? 'u' : '-';
  buf[4] = '\0';
}

static void
dump_level(pagetable_t pagetable, int level, uint64 base_va)
{
  char perm[5];
  for (int i = 0; i < 512; i++) {
    pte_t pte = pagetable[i];
    if ((pte & PTE_V) == 0)
      continue;
    uint64 va = base_va | ((uint64)i << PXSHIFT(level));
    uint64 pa = PTE2PA(pte);
    if ((pte & (PTE_R | PTE_W | PTE_X)) == 0 && level > 0) {
      format_perm(pte, perm);
      printf("L%d va=0x%lx pa=0x%lx perm=%s\n", level, va, pa, perm);
      dump_level((pagetable_t)pa, level - 1, va);
    } else {
      format_perm(pte, perm);
      printf("LEAF va=0x%lx pa=0x%lx perm=%s\n", va, pa, perm);
    }
  }
}

void
dump_pagetable(pagetable_t pagetable)
{
  printf("DUMP-PAGETABLE begin\n");
  if (pagetable != 0)
    dump_level(pagetable, 2, 0);
  printf("DUMP-PAGETABLE end\n");
}

#ifdef LAB3_KERNEL_SELFTEST
static void *selftest_stash[32768];

static void
selftest_assert(int cond, const char *msg)
{
  if (!cond)
    panic(msg);
}

void
lab3_kernel_selftest(void)
{
  uint64 cap = kalloc_cap_pages();
  uint64 initial_free = kalloc_free_pages();
  uint64 pa_start = kalloc_pa_start();
  selftest_assert(initial_free == cap, "selftest: initial free != cap");

  // 1. Verify alignment, zero-fill, and LAB3_ALLOC_ORDER sequence.
  void *p0 = kalloc();
  void *p1 = kalloc();
  void *p2 = kalloc();
  void *p3 = kalloc();
  selftest_assert(p0 && p1 && p2 && p3, "selftest: early kalloc failed");
  selftest_assert((((uint64)p0 | (uint64)p1 | (uint64)p2 | (uint64)p3) % PGSIZE) == 0,
                  "selftest: unaligned page");
  const uchar *bytes = (const uchar *)p0;
  for (int i = 0; i < PGSIZE; i++)
    selftest_assert(bytes[i] == 0, "selftest: kalloc page not zeroed");

#if LAB3_ALLOC_ORDER == 2
  uint64 mid = cap / 2;
  selftest_assert((uint64)p0 == pa_start + mid * PGSIZE, "selftest: mid+0 order");
  selftest_assert((uint64)p1 == pa_start + (mid + 1) * PGSIZE, "selftest: mid+1 order");
  selftest_assert((uint64)p2 == pa_start + (mid - 1) * PGSIZE, "selftest: mid-1 order");
  selftest_assert((uint64)p3 == pa_start + (mid + 2) * PGSIZE, "selftest: mid+2 order");
#endif

  kfree(p0);
  kfree(p1);
  kfree(p2);
  kfree(p3);
  selftest_assert(kalloc_free_pages() == initial_free, "selftest: free count mismatch");

  // 2. Exhaust all physical pages down to quota limit, then reclaim all.
  uint64 drained = 0;
  while (drained < sizeof(selftest_stash) / sizeof(selftest_stash[0])) {
    void *p = kalloc();
    if (p == 0)
      break;
    selftest_stash[drained++] = p;
  }
  selftest_assert(drained == initial_free, "selftest: drained != initial_free");
  selftest_assert(kalloc_free_pages() == 0, "selftest: free_pages != 0 at OOM");
  selftest_assert(kalloc() == 0, "selftest: kalloc did not return NULL at OOM");

  for (uint64 i = 0; i < drained; i++)
    kfree(selftest_stash[i]);
  selftest_assert(kalloc_free_pages() == initial_free, "selftest: reclaim mismatch");

  // 3. Verify mappages rollback when intermediate page table allocation fails.
  pagetable_t pt = uvmcreate();
  selftest_assert(pt != 0, "selftest: uvmcreate");
  selftest_assert(mappages(pt, 0x0, PGSIZE, KERNBASE, PTE_R | PTE_W) == 0,
                  "selftest: map base 0x0");
  selftest_assert(mappages(pt, 0x40000000ULL, PGSIZE, KERNBASE, PTE_R | PTE_X) == 0,
                  "selftest: map base 1G");

  uint64 keep = 3;
  uint64 stash_n = 0;
  while (kalloc_free_pages() > keep) {
    void *p = kalloc();
    selftest_assert(p != 0, "selftest: drain before rollback");
    selftest_stash[stash_n++] = p;
  }

  // Needs 1 L1 + 3 L0 pages = 4 pages across 1025*PGSIZE; must fail on 3rd L0.
  int rc = mappages(pt, 0x80000000ULL, 1025ULL * PGSIZE, KERNBASE, PTE_R | PTE_W);
  selftest_assert(rc == -1, "selftest: mappages should fail on OOM");
  selftest_assert(kalloc_free_pages() == keep,
                  "selftest: mappages leaked intermediate page tables on rollback");
  selftest_assert(walk(pt, 0x80000000ULL, 0) == 0, "selftest: rolled-back VA still walked");
  selftest_assert((pt[PX(2, 0x80000000ULL)] & PTE_V) == 0,
                  "selftest: rolled-back L2 entry still valid");

  pte_t *p_base0 = walk(pt, 0x0, 0);
  pte_t *p_base1 = walk(pt, 0x40000000ULL, 0);
  selftest_assert(p_base0 && (*p_base0 & PTE_V) && (*p_base0 & PTE_W),
                  "selftest: base 0x0 damaged");
  selftest_assert(p_base1 && (*p_base1 & PTE_V) && (*p_base1 & PTE_X),
                  "selftest: base 1G damaged");

  for (uint64 i = 0; i < stash_n; i++)
    kfree(selftest_stash[i]);
  uvmunmap(pt, 0x0, 1, 0, 0);
  uvmunmap(pt, 0x40000000ULL, 1, 0, 0);
  freewalk(pt);
  selftest_assert(kalloc_free_pages() == initial_free,
                  "selftest: final page leak after rollback test");

  printf("\nLAB3_KERNEL_SELFTEST_PASS\n");
  uartflush();
}
#endif
