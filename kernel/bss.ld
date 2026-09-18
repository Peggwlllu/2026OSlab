/* Supplement the immutable course script with startup boundaries. */
SECTIONS
{
  __bss_start = ADDR(.bss);
  __bss_end = ADDR(.bss) + SIZEOF(.bss);
}
