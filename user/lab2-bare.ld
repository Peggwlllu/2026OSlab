/* Flat images start at main. BSS is covered by the kernel's initial zeroing. */
ASSERT(main == __lab2_user_base, "Lab 2 user main must be the first flat image byte")
ASSERT(end <= __lab2_stack_base, "Lab 2 user image overlaps its stack")
