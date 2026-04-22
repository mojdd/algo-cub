#ifndef TERMINAL_H
#define TERMINAL_H

#include <stddef.h>

typedef struct TermPane TermPane;

void term_init(TermPane **t);
void term_free(TermPane *t);

/* Start interactive shell (cmd / sh) with pipes */
void term_start(TermPane *t);
/* Start specific command with pipes */
void term_start_cmd(TermPane *t, const char *cmd);

void term_stop(TermPane *t);
int term_is_alive(const TermPane *t);

/* Read child process output (call each frame) */
void term_poll(TermPane *t);

/* Write bytes to shell stdin */
int term_send_bytes(TermPane *t, const void *data, size_t n);

/* Visible text buffer (append-only from poll) */
const char *term_get_output(const TermPane *t);
size_t term_get_output_len(const TermPane *t);

/* Clear output buffer (optional) */
void term_clear_output(TermPane *t);

/* Append display text (e.g. echoed command line) */
void term_append_log(TermPane *t, const char *s, size_t n);

#endif
