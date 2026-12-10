/*
 * Shield OS - windows of programs (the graphical interface draws them; see userland/appwin.h).
 * C functions so that programs delivered in packages reach them through the ABI table (abi.h).
 */
#ifndef SHIELD_WINDOW_H
#define SHIELD_WINDOW_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int shield_win_attach(int64_t id);                                  /* 1: the window is this program's; only the first gets it */
void shield_win_post(int64_t id, const char *frame, size_t n);      /* what to draw */
int shield_win_next(int64_t id, int ms, char **event, size_t *n);   /* 1 event (free() it), 0 timeout, -1 window closed */
void shield_win_finish(int64_t id);
/* the open windows of the same program as this one: "id\tvariant\ttitle\n" each, oldest first; free() */
int shield_win_list(int64_t id, char **out, size_t *n);

#ifdef __cplusplus
}
#endif
#endif
