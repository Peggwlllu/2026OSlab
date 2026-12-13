// prio_test.c -- Policy ID 9 (2-level Priority + 8-tick Aging) observation test
#include "common.h"

#define WINDOWS    4
#define WIN_TICKS  24
#define MARGIN     60

int
main(void)
{
  setickets(100); // Keep sampler parent at high priority (level 1).

  // Case 1: Pre-aging high-priority exclusivity vs post-aging promotion (>= 8 ticks).
  unsigned long dl1 = deadline_after(40 + MARGIN);
  int pl = fork();
  if (pl == 0) {
    setickets(1);
    burn_until(dl1);
    exit(0);
  }
  int ph = fork();
  if (ph == 0) {
    setickets(20);
    burn_until(dl1);
    exit(0);
  }
  ASSERT(ph > 0 && pl > 0, "fork failed in Case 1");

  // Allow pl (1 slice) and ph (1 slice) to run setickets() and settle priorities.
  sleep(4);
  ASSERT(delta_cpu(ph) == 0 && delta_cpu(pl) == 0, "delta_cpu baseline failed in Case 1");

  sleep(3);
  int h_pre = delta_cpu(ph);
  int l_pre = delta_cpu(pl);
  printf("RESULT prio_aging_pre = %d:%d\n", h_pre, l_pre);
  ASSERT(h_pre > 0, "high-priority child received no CPU before aging");
  ASSERT(l_pre == 0, "low-priority child ran before 8-tick aging window");

  sleep(10);
  int h_post = delta_cpu(ph);
  int l_post = delta_cpu(pl);
  kill(ph);
  kill(pl);
  wait(0);
  wait(0);

  printf("RESULT prio_aging_post = %d:%d\n", h_post, l_post);
  ASSERT(h_post > 0 && l_post > 0, "low-priority child did not age into CPU");

  // Case 2: Multi-window dominance + zero starvation.
  unsigned long dl2 = deadline_after(WINDOWS * WIN_TICKS + MARGIN);
  ph = fork();
  if (ph == 0) {
    setickets(20);
    burn_until(dl2);
    exit(0);
  }
  pl = fork();
  if (pl == 0) {
    setickets(1);
    burn_until(dl2);
    exit(0);
  }
  ASSERT(ph > 0 && pl > 0, "fork failed in Case 2");

  ASSERT(delta_cpu(ph) == 0 && delta_cpu(pl) == 0, "delta_cpu baseline failed in Case 2");
  int win_h[WINDOWS], win_l[WINDOWS];
  for (int w = 0; w < WINDOWS; w++) {
    sleep(WIN_TICKS);
    win_h[w] = delta_cpu(ph);
    win_l[w] = delta_cpu(pl);
  }
  kill(ph);
  kill(pl);
  wait(0);
  wait(0);

  int total_h = 0, total_l = 0;
  for (int w = 0; w < WINDOWS; w++) {
    ASSERT(win_h[w] > 0 && win_l[w] > 0, "starvation detected in priority window");
    total_h += win_h[w];
    total_l += win_l[w];
  }
  printf("RESULT prio_ratio = %d:%d\n", total_h, total_l);
  ASSERT(total_h > total_l * 2, "high-priority dominance ratio below 2:1");

  PASS("prio_test");
  return 0;
}
