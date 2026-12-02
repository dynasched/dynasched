/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_extend: give an allocation more resources, more time, or both.
 *
 *   alloc_extend --uri FILE --id ALLOC_ID [--nodes N] [--cpus N]
 *                [--time T | --time-limit T]
 *
 * More resources are scheduled as a new allocation's are, but ahead of
 * every new allocation: a running job's growth comes first. With --time,
 * that much is added to what the time limit has left; with --time-limit,
 * the limit is set to that, from now - longer or shorter. The answer
 * describes only what the extension added.
 *
 * Only the user the allocation was granted to, or root, may extend it.
 */

#include <getopt.h>

#include "examples.h"

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --uri FILE --id ALLOC_ID [--nodes N] [--cpus N]\n"
            "          [--time T | --time-limit T]\n",
            prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"id", required_argument, NULL, 'i'},
        {"nodes", required_argument, NULL, 'n'},
        {"cpus", required_argument, NULL, 'c'},
        {"time", required_argument, NULL, 't'},
        {"time-limit", required_argument, NULL, 'l'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *id = NULL, *more = NULL, *limit = NULL;
    uint64_t nodes = 0, cpus = 0;
    pmix_info_t *results;
    size_t nresults;
    pmix_status_t rc;
    void *dirs;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:i:n:c:t:l:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'i': id = optarg; break;
        case 'n': nodes = strtoull(optarg, NULL, 10); break;
        case 'c': cpus = strtoull(optarg, NULL, 10); break;
        case 't': more = optarg; break;
        case 'l': limit = optarg; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile || NULL == id || (NULL != more && NULL != limit)) {
        usage(argv[0]);
        return 1;
    }
    if (!EXAMPLE_HAVE_TIME_LIMIT && NULL != limit) {
        fprintf(stderr, "this PMIx does not define PMIX_ALLOC_TIME_LIMIT\n");
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_extend")) {
        return 1;
    }

    // [request]
    /* Which allocation, and what to add to it */
    dirs = PMIx_Info_list_start();
    PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, id, PMIX_STRING);
    if (0 < nodes) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_NODES, &nodes, PMIX_UINT64);
    }
    if (0 < cpus) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_CPUS, &cpus, PMIX_UINT64);
    }
    if (NULL != more) {
        // added to what the limit has left
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, more, PMIX_STRING);
    }
    if (NULL != limit) {
        // the limit from now on, counted from now
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME_LIMIT, limit, PMIX_STRING);
    }
    rc = example_request(PMIX_ALLOC_EXTEND, dirs, &results, &nresults);
    // [/request]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "extension refused: %s\n", PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }
    printf("extended; added:\n");
    example_print(results, nresults);
    PMIX_INFO_FREE(results, nresults);

    PMIx_tool_finalize();
    return 0;
}
