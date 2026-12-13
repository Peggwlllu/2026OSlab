#include <assert.h>
#include <stdio.h>

#include "kernel/console_input.h"

static void
character_stream(void)
{
  struct console_input input = {0};
  char output[LAB2_BUF_SIZE];
  assert(console_input_read(&input, output, sizeof(output), 1) == 0);

  for (int i = 0; i < LAB2_BUF_SIZE; i++)
    assert(console_input_put(&input, 'a' + i % 26, 1));
  assert(!console_input_put(&input, '!', 1));
  assert(console_input_read(&input, output, 13, 1) == 13);
  for (int i = 0; i < 13; i++)
    assert(output[i] == 'a' + i % 26);
  for (int i = 0; i < 13; i++)
    assert(console_input_put(&input, '0' + i % 10, 1));

  assert(console_input_read(&input, output, sizeof(output), 1) == sizeof(output));
  for (int i = 13; i < LAB2_BUF_SIZE; i++)
    assert(output[i - 13] == 'a' + i % 26);
  for (int i = 0; i < 13; i++)
    assert(output[LAB2_BUF_SIZE - 13 + i] == '0' + i % 10);
  assert(console_input_read(&input, output, sizeof(output), 1) == 0);
}

static void
line_buffer(void)
{
  struct console_input input = {0};
  char output[LAB2_BUF_SIZE];
  for (int i = 0; i < LAB2_BUF_SIZE - 1; i++)
    assert(console_input_put(&input, 'a' + i % 26, 0));
  assert(console_input_read(&input, output, sizeof(output), 0) == 0);
  assert(!console_input_put(&input, '!', 0));
  assert(console_input_put(&input, '\n', 0));
  assert(!console_input_put(&input, '\n', 0));
  assert(console_input_read(&input, output, sizeof(output), 0) == sizeof(output));
  for (int i = 0; i < LAB2_BUF_SIZE - 1; i++)
    assert(output[i] == 'a' + i % 26);
  assert(output[LAB2_BUF_SIZE - 1] == '\n');

  assert(console_input_put(&input, 'a', 0));
  assert(console_input_put(&input, '\n', 0));
  assert(console_input_put(&input, 'b', 0));
  assert(console_input_read(&input, output, 1, 0) == 1 && output[0] == 'a');
  assert(console_input_read(&input, output, sizeof(output), 0) == 1 && output[0] == '\n');
  assert(console_input_read(&input, output, sizeof(output), 0) == 0);
  assert(console_input_put(&input, '\n', 0));
  assert(console_input_read(&input, output, sizeof(output), 0) == 2);
  assert(output[0] == 'b' && output[1] == '\n');
}

int
main(void)
{
  character_stream();
  line_buffer();
  puts("PASS console input: empty, full, overflow, wrap, line and character modes");
}
