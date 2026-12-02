/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#ifndef DSCHED_UTIL_TIME_H
#define DSCHED_UTIL_TIME_H

#include "dsched_config.h"

BEGIN_C_DECLS

/* The number of seconds a PMIX_ALLOC_TIME specification gives: fields of
 * months:days:hours:minutes:seconds, read from the right, so "2" is two
 * seconds and "1:30" a minute and a half. A month is 30 days. Returns -1
 * for anything that is not such a time - an empty field, a sign, more than
 * five fields, or a total that does not fit a long.
 *
 * The runtime enforces the limit a scheduler passes on, and PRRTE reads it
 * this way, so the two must agree on what a specification means. */
DSCHED_EXPORT long dsched_parse_time(const char *spec);

END_C_DECLS

#endif
