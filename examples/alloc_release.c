/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_release: release an allocation, some of its nodes, or some of
 * its time.
 *
 *   alloc_release --uri FILE --id ALLOC_ID [--nodes HOST[,HOST...]]
 *                 [--time T | --time-limit T]
 *
 * With neither nodes nor time, the whole allocation is released. With
 * --nodes, only those of its nodes. With --time, that much is taken off
 * what its time limit has left; with --time-limit, the limit is set to
 * that, from now. A release of time never releases the whole allocation,
 * though time taken down to nothing ends it.
 *
 * Only the user the allocation was granted to, or root, may release it.
 * Resources are free for others once the runtime has given them back,
 * which may be a little after this returns.
 */

#include <getopt.h>

#include "examples.h"

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --uri FILE --id ALLOC_ID [--nodes HOST[,HOST...]]\n"
            "          [--time T | --time-limit T]\n",
            prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"id", required_argument, NULL, 'i'},
        {"nodes", required_argument, NULL, 'n'},
        {"time", required_argument, NULL, 't'},
        {"time-limit", required_argument, NULL, 'l'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *id = NULL, *hosts = NULL, *give = NULL, *limit = NULL;
    pmix_info_t *results;
    size_t nresults;
    pmix_status_t rc;
    void *dirs;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:i:n:t:l:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'i': id = optarg; break;
        case 'n': hosts = optarg; break;
        case 't': give = optarg; break;
        case 'l': limit = optarg; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile || NULL == id || (NULL != give && NULL != limit)) {
        usage(argv[0]);
        return 1;
    }
    if (!EXAMPLE_HAVE_TIME_LIMIT && NULL != limit) {
        fprintf(stderr, "this PMIx does not define PMIX_ALLOC_TIME_LIMIT\n");
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_release")) {
        return 1;
    }

    // [request]
    /* Which allocation - and, to give back only part of it, which of its
     * nodes, or how much of its time */
    dirs = PMIx_Info_list_start();
    PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, id, PMIX_STRING);
    if (NULL != hosts) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NODE_LIST, hosts, PMIX_STRING);
    }
    if (NULL != give) {
        // taken off what the limit has left
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, give, PMIX_STRING);
    }
    if (NULL != limit) {
        // the limit from now on, counted from now
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME_LIMIT, limit, PMIX_STRING);
    }
    rc = example_request(PMIX_ALLOC_RELEASE, dirs, &results, &nresults);
    // [/request]
    if (NULL != results) {
        PMIX_INFO_FREE(results, nresults);
    }
    printf("release of %s: %s\n", id, PMIx_Error_string(rc));

    PMIx_tool_finalize();
    return (PMIX_SUCCESS == rc) ? 0 : 1;
}
