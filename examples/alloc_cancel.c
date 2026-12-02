/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_cancel: cancel a request that is still waiting.
 *
 *   alloc_cancel --uri FILE (--req-id ID | --id ALLOC_ID)
 *
 * --req-id names the request its user made under that id; --id names
 * every request waiting under that allocation id - a new allocation
 * that was told the id it will be granted under, or an extension of the
 * allocation with that id. A request already granted is not cancelled
 * but must be released: the cancel then fails with PMIX_ERR_EXISTS, and
 * says the allocation's id.
 */

#include <getopt.h>

#include "examples.h"

static void usage(const char *prog)
{
    fprintf(stderr, "usage: %s --uri FILE (--req-id ID | --id ALLOC_ID)\n", prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"req-id", required_argument, NULL, 'r'},
        {"id", required_argument, NULL, 'i'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *reqid = NULL, *id = NULL;
    pmix_info_t *results;
    size_t nresults;
    pmix_status_t rc;
    void *dirs;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:r:i:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'r': reqid = optarg; break;
        case 'i': id = optarg; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile || (NULL == reqid) == (NULL == id)) {
        usage(argv[0]);
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_cancel")) {
        return 1;
    }

    // [request]
    dirs = PMIx_Info_list_start();
    if (NULL != reqid) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_REQ_ID, reqid, PMIX_STRING);
    } else {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, id, PMIX_STRING);
    }
    rc = example_request(PMIX_ALLOC_REQ_CANCEL, dirs, &results, &nresults);
    // [/request]
    printf("cancel: %s\n", PMIx_Error_string(rc));
    if (PMIX_ERR_EXISTS == rc) {
        // granted already: this is the allocation to release instead
        example_print(results, nresults);
    }
    if (NULL != results) {
        PMIX_INFO_FREE(results, nresults);
    }

    PMIx_tool_finalize();
    return (PMIX_SUCCESS == rc) ? 0 : 1;
}
