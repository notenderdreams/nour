#pragma once

#include "types.h"

/* How the message of a failed check is laid out, shared by the live lines and the failures
 * section. `expected X, got Y` becomes two aligned lines, `expected  X` and `got       Y`, so the
 * two values can be compared by eye; any other message keeps its own lines. Every line starts
 * with `indent`. Writes whole lines into `buf` and returns the bytes written, so a message
 * that does not fit loses its last lines, never half of one. */
usize testfmt_message(char *buf, usize cap, const char *indent, const char *message);
