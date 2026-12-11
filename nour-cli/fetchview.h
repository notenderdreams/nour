#pragma once

#include "events.h"

/* Draws fetches. On a terminal, a line or a tree redraws while git runs and the
 * finished lines replace it; in a pipe, each fetch gets a line as it starts and
 * one as it ends. */
void fetchview_queued(const char *name, const char *rev);
void fetchview_begin(const char *name, const char *rev);
void fetchview_fetching(const FetchStatus *status);
void fetchview_end(const FetchEnd *end);
// Takes the live view down and leaves what finished. Does nothing without fetches.
void fetchview_finish(void);
