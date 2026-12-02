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
 *   alloc_new --uri FILE [--nodes N | --cpus N] [--time T] [--req-id ID]
 *
 * FILE holds the URI of the server to ask - PRRTE's, which passes the
 * request on to dsched, or dsched's own. The allocation is held until it
 * is released (see alloc_release), even after this program exits.
 *
 * It uses PMIx's public API only, as any application or tool would.
 */

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pmix_tool.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --uri FILE [--nodes N | --cpus N] [--time T] [--req-id ID]\n", prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"nodes", required_argument, NULL, 'n'},
        {"cpus", required_argument, NULL, 'c'},
        {"time", required_argument, NULL, 't'},
        {"req-id", required_argument, NULL, 'r'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *limit = NULL, *reqid = NULL;
    char uri[1024], nspace[PMIX_MAX_NSLEN + 1];
    uint64_t nodes = 0, cpus = 0;
    pmix_rank_t rank = 0;
    pmix_proc_t me;
    void *tinfo, *dirs;
    pmix_data_array_t tarray, darray;
    pmix_info_t *results = NULL;
    size_t nresults = 0, n;
    pmix_status_t rc;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:n:c:t:r:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'n': nodes = strtoull(optarg, NULL, 10); break;
        case 'c': cpus = strtoull(optarg, NULL, 10); break;
        case 't': limit = optarg; break;
        case 'r': reqid = optarg; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile) {
        usage(argv[0]);
        return 1;
    }

    /* Connect to the server as a tool. dsched accepts a tool only if it
     * names itself, so give a namespace and rank of our own. */
    snprintf(uri, sizeof(uri), "file:%s", urifile);
    snprintf(nspace, sizeof(nspace), "alloc_new-%d", (int) getpid());
    tinfo = PMIx_Info_list_start();
    PMIx_Info_list_add(tinfo, PMIX_SERVER_URI, uri, PMIX_STRING);
    PMIx_Info_list_add(tinfo, PMIX_TOOL_NSPACE, nspace, PMIX_STRING);
    PMIx_Info_list_add(tinfo, PMIX_TOOL_RANK, &rank, PMIX_PROC_RANK);
    PMIx_Info_list_convert(tinfo, &tarray);
    PMIx_Info_list_release(tinfo);
    rc = PMIx_tool_init(&me, (pmix_info_t *) tarray.array, tarray.size);
    PMIx_Data_array_destruct(&tarray);
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "could not connect to %s: %s\n", uri, PMIx_Error_string(rc));
        return 1;
    }

    /* What we want. With neither nodes nor cpus, dsched grants one block
     * of its minimum allocatable unit - by default, one whole node. */
    dirs = PMIx_Info_list_start();
    if (0 < nodes) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_NODES, &nodes, PMIX_UINT64);
    }
    if (0 < cpus) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_CPUS, &cpus, PMIX_UINT64);
    }
    if (NULL != limit) {
        // [[[[months:]days:]hours:]minutes:]seconds
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, limit, PMIX_STRING);
    }
    if (NULL != reqid) {
        // our own name for the request: a retry under it is not granted twice
        PMIx_Info_list_add(dirs, PMIX_ALLOC_REQ_ID, reqid, PMIX_STRING);
    }
    PMIx_Info_list_convert(dirs, &darray);
    PMIx_Info_list_release(dirs);

    /* Ask, and wait for the decision: this returns once the allocation is
     * granted - which may mean waiting for resources to come free - or
     * refused. */
    rc = PMIx_Allocation_request(PMIX_ALLOC_NEW, (pmix_info_t *) darray.array, darray.size,
                                 &results, &nresults);
    PMIx_Data_array_destruct(&darray);
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "allocation refused: %s\n", PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }

    /* The answer: the allocation's id, which later requests name it by,
     * and what was granted */
    for (n = 0; n < nresults; n++) {
        if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_ID)) {
            printf("allocation id: %s\n", results[n].value.data.string);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_SESSION_ID)) {
            printf("session id:    %u\n", results[n].value.data.uint32);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_NODE_LIST)) {
            printf("nodes:         %s\n", results[n].value.data.string);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_NUM_CPUS)) {
            printf("cpus:          %llu\n",
                   (unsigned long long) results[n].value.data.uint64);
        }
    }
    PMIX_INFO_FREE(results, nresults);

    PMIx_tool_finalize();
    return 0;
}
