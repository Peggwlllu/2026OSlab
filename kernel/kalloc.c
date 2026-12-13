#include "types.h"
#include "course_sid.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

extern char kernel_end[];

#define MAX_PAGES    ((PHYSTOP - KERNBASE) / PGSIZE)
#define BITMAP_WORDS (MAX_PAGES / 64)
#define JUNK_PATTERN 0x0101010101010101ULL

static struct {
  struct spinlock lock;
  uint64 pa_start;
  uint64 pa_end;
  uint64 cap_pages;
  uint64 free_pages;
  uint64 nwords;
  uint64 bitmap[BITMAP_WORDS];
#if LAB3_ALLOC_ORDER == 0
  uint64 low_hint;
#elif LAB3_ALLOC_ORDER == 1
  long high_hint;
#elif LAB3_ALLOC_ORDER == 2
  uint64 mid;
  uint64 right_hint;
  long left_hint;
#else
#error "Unsupported LAB3_ALLOC_ORDER"
#endif
} kmem;

static inline void
fill_page_u64(void *pa, uint64 pattern)
{
  uint64 *p = (uint64 *)pa;
  for (uint64 i = 0; i < PGSIZE / sizeof(uint64); i++)
    p[i] = pattern;
}

static inline void
bitmap_set(uint64 idx)
{
  kmem.bitmap[idx >> 6] |= (1ULL << (idx & 63));
}

static inline void
bitmap_clear(uint64 idx)
{
  kmem.bitmap[idx >> 6] &= ~(1ULL << (idx & 63));
}

static inline int
bitmap_test(uint64 idx)
{
  return (kmem.bitmap[idx >> 6] & (1ULL << (idx & 63))) != 0;
}

void
kinit(void)
{
  uint64 start = PGROUNDUP((uint64)kernel_end);
  if (start >= PHYSTOP)
    panic("kinit: kernel exceeds PHYSTOP");

  uint64 total_pages = (PHYSTOP - start) / PGSIZE;
  if (total_pages <= LAB3_MEMCAP_DELTA)
    panic("kinit: insufficient physical memory for quota");

  uint64 cap_pages = total_pages - LAB3_MEMCAP_DELTA;
  if (cap_pages > MAX_PAGES)
    panic("kinit: page count exceeds MAX_PAGES");

  initlock(&kmem.lock, "kmem");
  kmem.pa_start = start;
  kmem.cap_pages = cap_pages;
  kmem.pa_end = start + cap_pages * PGSIZE;
  kmem.free_pages = cap_pages;
  kmem.nwords = (cap_pages + 63) / 64;

  for (uint64 w = 0; w < BITMAP_WORDS; w++)
    kmem.bitmap[w] = 0;

  for (uint64 i = 0; i < cap_pages; i++) {
    fill_page_u64((void *)(start + i * PGSIZE), JUNK_PATTERN);
    bitmap_set(i);
  }

#if LAB3_ALLOC_ORDER == 0
  kmem.low_hint = 0;
#elif LAB3_ALLOC_ORDER == 1
  kmem.high_hint = (long)kmem.nwords - 1;
#elif LAB3_ALLOC_ORDER == 2
  kmem.mid = cap_pages / 2;
  kmem.right_hint = kmem.mid >> 6;
  kmem.left_hint = (kmem.mid > 0) ? (long)((kmem.mid - 1) >> 6) : -1;
#endif
}

void
kfree(void *pa)
{
  uint64 addr = (uint64)pa;
  if ((addr % PGSIZE) != 0 || addr < kmem.pa_start || addr >= kmem.pa_end)
    panic("kfree: invalid physical address");

  uint64 idx = (addr - kmem.pa_start) / PGSIZE;
  acquire(&kmem.lock);
  if (bitmap_test(idx))
    panic("kfree: double free");

  // Poison freed memory before marking it free to expose use-after-free bugs.
  fill_page_u64(pa, JUNK_PATTERN);
  bitmap_set(idx);
  kmem.free_pages++;

  uint64 w = idx >> 6;
#if LAB3_ALLOC_ORDER == 0
  if (w < kmem.low_hint)
    kmem.low_hint = w;
#elif LAB3_ALLOC_ORDER == 1
  if ((long)w > kmem.high_hint)
    kmem.high_hint = (long)w;
#elif LAB3_ALLOC_ORDER == 2
  if (idx >= kmem.mid) {
    if (w < kmem.right_hint)
      kmem.right_hint = w;
  } else {
    if ((long)w > kmem.left_hint)
      kmem.left_hint = (long)w;
  }
#endif
  release(&kmem.lock);
}

static inline int
ctz64(uint64 x)
{
  int n = 0;
  if ((x & 0xffffffffULL) == 0) { n += 32; x >>= 32; }
  if ((x & 0xffffULL) == 0) { n += 16; x >>= 16; }
  if ((x & 0xffULL) == 0) { n += 8; x >>= 8; }
  if ((x & 0xfULL) == 0) { n += 4; x >>= 4; }
  if ((x & 0x3ULL) == 0) { n += 2; x >>= 2; }
  if ((x & 0x1ULL) == 0) { n += 1; }
  return n;
}

static inline int
clz64(uint64 x)
{
  int n = 0;
  if ((x >> 32) == 0) { n += 32; x <<= 32; }
  if ((x >> 48) == 0) { n += 16; x <<= 16; }
  if ((x >> 56) == 0) { n += 8; x <<= 8; }
  if ((x >> 60) == 0) { n += 4; x <<= 4; }
  if ((x >> 62) == 0) { n += 2; x <<= 2; }
  if ((x >> 63) == 0) { n += 1; }
  return n;
}

static uint64
pick_free_index(void)
{
#if LAB3_ALLOC_ORDER == 0
  for (uint64 w = kmem.low_hint; w < kmem.nwords; w++) {
    uint64 word = kmem.bitmap[w];
    if (word != 0) {
      kmem.low_hint = w;
      return w * 64 + (uint64)ctz64(word);
    }
  }
#elif LAB3_ALLOC_ORDER == 1
  for (long w = kmem.high_hint; w >= 0; w--) {
    uint64 word = kmem.bitmap[w];
    if (word != 0) {
      kmem.high_hint = w;
      return (uint64)w * 64 + (uint64)(63 - clz64(word));
    }
  }
#elif LAB3_ALLOC_ORDER == 2
  uint64 mid = kmem.mid;
  uint64 mid_word = mid >> 6;
  uint64 mid_bit = mid & 63;
  uint64 right_mask_mid = ~0ULL << mid_bit;
  uint64 left_mask_mid = mid_bit ? ((1ULL << mid_bit) - 1ULL) : 0ULL;

  int found_right = 0;
  uint64 right_idx = 0;
  for (uint64 w = kmem.right_hint; w < kmem.nwords; w++) {
    uint64 word = kmem.bitmap[w];
    if (w == mid_word)
      word &= right_mask_mid;
    if (word != 0) {
      kmem.right_hint = w;
      right_idx = w * 64 + (uint64)ctz64(word);
      found_right = 1;
      break;
    }
  }
  if (!found_right)
    kmem.right_hint = kmem.nwords;

  int found_left = 0;
  uint64 left_idx = 0;
  if (mid > 0) {
    for (long w = kmem.left_hint; w >= 0; w--) {
      uint64 word = kmem.bitmap[w];
      if ((uint64)w == mid_word)
        word &= left_mask_mid;
      if (word != 0) {
        kmem.left_hint = w;
        left_idx = (uint64)w * 64 + (uint64)(63 - clz64(word));
        found_left = 1;
        break;
      }
    }
  }
  if (!found_left)
    kmem.left_hint = -1;

  if (found_right && (!found_left || (right_idx - mid) <= (mid - left_idx)))
    return right_idx;
  if (found_left)
    return left_idx;
#endif
  panic("kalloc: bitmap out of sync");
}

void *
kalloc(void)
{
  acquire(&kmem.lock);
  if (kmem.free_pages == 0) {
    release(&kmem.lock);
    return 0;
  }

  uint64 idx = pick_free_index();
  bitmap_clear(idx);
  kmem.free_pages--;
  release(&kmem.lock);

  void *pa = (void *)(kmem.pa_start + idx * PGSIZE);
  fill_page_u64(pa, 0);
  return pa;
}

uint64
kalloc_free_pages(void)
{
  acquire(&kmem.lock);
  uint64 n = kmem.free_pages;
  release(&kmem.lock);
  return n;
}

uint64
kalloc_cap_pages(void)
{
  return kmem.cap_pages;
}

uint64
kalloc_pa_start(void)
{
  return kmem.pa_start;
}

uint64
kalloc_pa_end(void)
{
  return kmem.pa_end;
}
