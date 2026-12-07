#ifndef LAB2_CONSOLE_INPUT_H
#define LAB2_CONSOLE_INPUT_H

#include "course_sid.h"

struct console_input {
  char data[LAB2_BUF_SIZE];
  unsigned int head;
  unsigned int count;
  unsigned int ready;
};

static inline int
console_input_put(struct console_input *input, char c, int stream)
{
  // In line mode, ordinary bytes leave one slot for the line delimiter.
  unsigned int capacity = LAB2_BUF_SIZE - (!stream && c != '\n');
  if (input->count >= capacity)
    return 0;

  unsigned int tail = (input->head + input->count) % LAB2_BUF_SIZE;
  input->data[tail] = c;
  input->count++;
  if (stream || c == '\n')
    input->ready = input->count;
  return 1;
}

static inline int
console_input_read(struct console_input *input, char *buf, int n, int stream)
{
  int copied = 0;
  while (copied < n && input->ready != 0) {
    char c = input->data[input->head];
    input->head = (input->head + 1) % LAB2_BUF_SIZE;
    input->count--;
    input->ready--;
    buf[copied++] = c;
    if (!stream && c == '\n')
      break;
  }
  return copied;
}

#endif
