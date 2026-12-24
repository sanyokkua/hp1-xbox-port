/* SPDX-License-Identifier: MIT */
/* kernel_file_activity.h - which guest files are open for writing, and when the guest last touched a file.
 * The host reads it at quit so a save the game is writing is not cut off. The handle is only an identity. */
#ifndef KERNEL_FILE_ACTIVITY_H
#define KERNEL_FILE_ACTIVITY_H

/* A guest file was opened or created; writer = it can write, append, create or truncate. Stamps the clock when it
 * is a writer. */
void xbox_file_note_open(void *handle, int writer);
/* The guest closed the handle: uncounts it if it was counted (a handle never noted does nothing). */
void xbox_file_note_close(void *handle);
/* A write, a truncate or any set-information call: stamps the clock. */
void xbox_file_note_activity(void);
/* Around one host call that writes, truncates or flushes, also a failed one: while it runs nothing is quiet, however long the disk holds it up. Both
 * stamp the clock. */
void xbox_file_note_write_begin(void);
void xbox_file_note_write_end(void);

int xbox_file_writers_open(void);
/* CLOCK_MONOTONIC microseconds of the last activity, 0 when there was none. */
long long xbox_file_last_activity_us(void);
/* Waits (polling every 5 ms) until no write runs and quiet_ms passed since the last activity (create, truncate, write,
 * set-information, close of a writer), at most cap_ms. A writer handle left open without writing counts as quiet.
 * 1 = quiet, 0 = timed out. */
int xbox_file_wait_quiet(int quiet_ms, int cap_ms);

/* Like xbox_file_wait_quiet, but once a guest file was seen open for writing or a write running during the wait, the limit
 * is hard_cap_ms instead of cap_ms (a long save is not cut, nor one that goes on in a second file). */
int xbox_file_wait_quiet_writers(int quiet_ms, int cap_ms, int hard_cap_ms);

#endif
