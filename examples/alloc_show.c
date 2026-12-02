/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_show: list dsched's nodes, and the allocation each one is in.
 *
 *   alloc_show --uri FILE
 *
 * FILE holds dsched's URI. This is how a requester that did not wait for
 * its answer (alloc_new --no-wait) finds what it was granted: each node
 * allocated whole shows the allocation's id, and the request id it was
 * asked for under, if it was given one.
 */

#include <getopt.h>

#include "examples.h"

/* One node, as a PMIX_NODE_INFO array */
static void show_node(const pmix_data_array_t *node)
{
    const pmix_info_t *info = (const pmix_info_t *) node->array;
    const char *name = "?", *allocid = "-", *reqid = "";
    uint32_t slots = 0;
    size_t n;

    for (n = 0; n < node->size; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_HOSTNAME)) {
            name = info[n].value.data.string;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_NUM_SLOTS)) {
            slots = info[n].value.data.uint32;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_ALLOC_ID)) {
            allocid = info[n].value.data.string;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_ALLOC_REQ_ID)) {
            reqid = info[n].value.data.string;
        }
    }
    printf("%-20s %5u slots  %s %s\n", name, slots, allocid, reqid);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL;
    pmix_query_t query;
    pmix_info_t *results = NULL, *nodes;
    pmix_data_array_t *darray;
    size_t nresults = 0, n, k;
    pmix_status_t rc;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        default: fprintf(stderr, "usage: %s --uri FILE\n", argv[0]); return 1;
        }
    }
    if (NULL == urifile) {
        fprintf(stderr, "usage: %s --uri FILE\n", argv[0]);
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_show")) {
        return 1;
    }

    // [query]
    /* Ask for the allocation: every node dsched holds, as a
     * PMIX_NODE_INFO array each, and the topologies they refer to */
    PMIX_QUERY_CONSTRUCT(&query);
    PMIx_Argv_append_nosize(&query.keys, PMIX_QUERY_ALLOCATION);
    rc = PMIx_Query_info(&query, 1, &results, &nresults);
    PMIX_QUERY_DESTRUCT(&query);
    // [/query]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "query: %s\n", PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }
    for (n = 0; n < nresults; n++) {
        if (!PMIX_CHECK_KEY(&results[n], PMIX_QUERY_ALLOCATION) ||
            PMIX_DATA_ARRAY != results[n].value.type) {
            continue;
        }
        darray = results[n].value.data.darray;
        nodes = (pmix_info_t *) darray->array;
        for (k = 0; k < darray->size; k++) {
            if (PMIX_CHECK_KEY(&nodes[k], PMIX_NODE_INFO)) {
                show_node(nodes[k].value.data.darray);
            }
        }
    }
    PMIX_INFO_FREE(results, nresults);

    PMIx_tool_finalize();
    return 0;
}
