#include "mp_platform.h"

#include <stdio.h>

/* Until a board says otherwise: nothing special, the agent "mp". */
static const mp_board_t s_default = { .board = "mp" };
static const mp_board_t *s_board = &s_default;
static char s_ns[24];

void
mp_board_set(const mp_board_t *b)
{
    if (!b || !b->board) { return; }
    snprintf(s_ns, sizeof(s_ns), "%s_tls", b->board);
    s_board = b;
}

const mp_board_t *
mp_board(void)
{ return s_board; }

const char *
mp_board_ns(void)
{ return s_ns[0] ? s_ns : "mp_tls"; }
