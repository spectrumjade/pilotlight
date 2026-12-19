/* Internal: each board file defines exactly one of these when selected. */
#pragma once
#include "pl_board.h"

extern const pl_board_t pl_board_def;

/* Variants of it, recognised at start by their Ethernet chip (each has eth
 * set); tried in order. */
extern const pl_board_t *const pl_board_variants[];
extern const int pl_board_variant_count;
