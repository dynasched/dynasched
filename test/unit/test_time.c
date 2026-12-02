/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * PMIX_ALLOC_TIME: how many seconds a time specification gives.
 *
 * dsched passes a request's time on to the runtime, which enforces it, and
 * keeps its own idea of when the session ends. The two must read a
 * specification the same way, so these are the cases PRRTE's reader is
 * tested with (test/unit/prted in PRRTE), less two it accepts and dsched
 * refuses: a leading '+' or blank, which strtol skips.
 */

#include "dsched_config.h"

#include <stdio.h>

#include "src/util/dsched_time.h"

static const struct {
    const char *spec;
    long secs;
} cases[] = {
    /* read from the right: seconds, minutes, hours, days, months */
    {"0", 0},
    {"2", 2},
    {"90", 90},
    {"1:30", 90},
    {"0:01", 1},
    {"2:00:00", 7200},
    {"1:00:00:00", 86400},
    {"1:00:00:00:00", 2592000},
    {"1:2:3:4:5", 2592000 + 2 * 86400 + 3 * 3600 + 4 * 60 + 5},
    /* not a time */
    {NULL, -1},
    {"", -1},
    {"abc", -1},
    {"1:", -1},
    {":1", -1},
    {"1::2", -1},
    {"-5", -1},
    {"+5", -1},
    {" 5", -1},
    {"5s", -1},
    {"1:2:3:4:5:6", -1},
    /* the largest number of months that fits, and one more */
    {"3558399705576:0:0:0:0", 3558399705576L * 2592000L},
    {"3558399705577:0:0:0:0", -1},
    /* the largest number of seconds that fits, and one more */
    {"9223372036854775807", 9223372036854775807L},
    {"9223372036854775808", -1},
};

int main(void)
{
    size_t n;
    long got;
    int failures = 0;

    for (n = 0; n < sizeof(cases) / sizeof(cases[0]); n++) {
        got = dsched_parse_time(cases[n].spec);
        if (got != cases[n].secs) {
            fprintf(stderr, "FAIL: \"%s\" gave %ld, expected %ld\n",
                    (NULL == cases[n].spec) ? "(null)" : cases[n].spec, got, cases[n].secs);
            ++failures;
        }
    }
    if (0 == failures) {
        fprintf(stdout, "PASS: test_time\n");
    }
    return (0 == failures) ? 0 : 1;
}
