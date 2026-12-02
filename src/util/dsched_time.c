/* -*- Mode: C; c-basic-offset:4 ; indent-tabs-mode:nil -*- */
/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#include "dsched_config.h"

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>

#include "src/util/dsched_time.h"

long dsched_parse_time(const char *spec)
{
    // the seconds in one unit of each field, rightmost first
    static const long mult[] = {1, 60, 3600, 86400, 2592000};
    const int nmult = (int) (sizeof(mult) / sizeof(mult[0]));
    const char *end, *p;
    long total = 0, val;
    int field = 0;

    if (NULL == spec || '\0' == *spec) {
        return -1;
    }
    /* walk the fields from the right, so the last is always seconds */
    end = spec + strlen(spec);
    while (true) {
        if (field >= nmult) {
            return -1;
        }
        /* this field is the digits before end, back to a ':' or the start */
        p = end;
        while (p > spec && ':' != p[-1]) {
            --p;
        }
        if (p == end) {
            // an empty field: ":30", "1:", "1::2"
            return -1;
        }
        val = 0;
        for (const char *d = p; d < end; d++) {
            if (!isdigit((unsigned char) *d)) {
                return -1;
            }
            if (val > (LONG_MAX - (*d - '0')) / 10) {
                return -1;
            }
            val = val * 10 + (*d - '0');
        }
        if (val > (LONG_MAX - total) / mult[field]) {
            return -1;
        }
        total += val * mult[field];
        ++field;
        if (p == spec) {
            break;
        }
        end = p - 1;  // past the ':'
    }
    return total;
}
