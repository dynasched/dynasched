/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_new: ask for a new allocation, and print what was granted.
 *
 *   alloc_new --uri FILE [--nodes N] [--cpus N] [--block NAME [--nblocks N]]
 *             [--hosts LIST] [--exclude LIST] [--time T] [--req-id ID]
 *             [--no-wait]
 *
 * FILE holds the URI of the server to ask: PRRTE's, which passes the
 * request on, or dsched's. Either way, the allocation is held until it is
 * released (see alloc_release) or its time runs out, even after this
 * program exits.
 */

#include <getopt.h>

#include "examples.h"

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --uri FILE [--nodes N] [--cpus N] [--block NAME [--nblocks N]]\n"
            "          [--hosts LIST] [--exclude LIST] [--time T] [--req-id ID] [--no-wait]\n",
            prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"nodes", required_argument, NULL, 'n'},
        {"cpus", required_argument, NULL, 'c'},
        {"block", required_argument, NULL, 'b'},
        {"nblocks", required_argument, NULL, 'k'},
        {"hosts", required_argument, NULL, 'H'},
        {"exclude", required_argument, NULL, 'x'},
        {"time", required_argument, NULL, 't'},
        {"req-id", required_argument, NULL, 'r'},
        {"no-wait", no_argument, NULL, 'w'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *block = NULL, *hosts = NULL, *exclude = NULL;
    char *limit = NULL, *reqid = NULL;
    uint64_t nodes = 0, cpus = 0, nblocks = 0;
    bool nowait = false;
    pmix_info_t *results;
    size_t nresults;
    pmix_status_t rc;
    void *dirs;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:n:c:b:k:H:x:t:r:w", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'n': nodes = strtoull(optarg, NULL, 10); break;
        case 'c': cpus = strtoull(optarg, NULL, 10); break;
        case 'b': block = optarg; break;
        case 'k': nblocks = strtoull(optarg, NULL, 10); break;
        case 'H': hosts = optarg; break;
        case 'x': exclude = optarg; break;
        case 't': limit = optarg; break;
        case 'r': reqid = optarg; break;
        case 'w': nowait = true; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile) {
        usage(argv[0]);
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_new")) {
        return 1;
    }

    // [request]
    /* What we want. With none of nodes, cpus, blocks or hosts, dsched
     * grants one block of its minimum allocatable unit - by default, one
     * whole node. */
    dirs = PMIx_Info_list_start();
    if (0 < nodes) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_NODES, &nodes, PMIX_UINT64);
    }
    if (0 < cpus) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_CPUS, &cpus, PMIX_UINT64);
    }
    if (NULL != block) {
        // blocks of a definition: the site's, or one of our own
        PMIx_Info_list_add(dirs, PMIX_ALLOC_RES_BLOCK, block, PMIX_STRING);
        if (0 < nblocks) {
            PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_BLOCKS, &nblocks, PMIX_UINT64);
        }
    }
    if (NULL != hosts) {
        // the hosts to choose from, comma-delimited or a PMIx regex
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NODE_LIST, hosts, PMIX_STRING);
    }
    if (NULL != exclude) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_EXCLUDE, exclude, PMIX_STRING);
    }
    if (NULL != limit) {
        // how long it may run: [[[[months:]days:]hours:]minutes:]seconds
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, limit, PMIX_STRING);
    }
    if (NULL != reqid) {
        // our own name for the request: a retry under it is not granted twice
        PMIx_Info_list_add(dirs, PMIX_ALLOC_REQ_ID, reqid, PMIX_STRING);
    }
    if (nowait) {
        // answer at once with the id it will be granted under
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NOT_WAITING, &nowait, PMIX_BOOL);
    }

    /* Ask. Unless we said not to wait, this returns once the allocation is
     * granted - which may mean waiting for resources to come free - or
     * refused. */
    rc = example_request(PMIX_ALLOC_NEW, dirs, &results, &nresults);
    // [/request]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "allocation refused: %s\n", PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }
    if (nowait) {
        printf("accepted; it will be granted as:\n");
    }
    example_print(results, nresults);
    PMIX_INFO_FREE(results, nresults);

    PMIx_tool_finalize();
    return 0;
}
