/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_release: release an allocation, or some of its nodes.
 *
 *   alloc_release --uri FILE --id ALLOC_ID [--nodes HOST[,HOST...]]
 *
 * FILE holds the URI of the server to ask, as for alloc_new. Only the
 * user the allocation was granted to, or root, may release it. The
 * resources are free for others once the runtime has given them back,
 * which may be a little after this returns.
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
    fprintf(stderr, "usage: %s --uri FILE --id ALLOC_ID [--nodes HOST[,HOST...]]\n", prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"id", required_argument, NULL, 'i'},
        {"nodes", required_argument, NULL, 'n'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *id = NULL, *hosts = NULL;
    char uri[1024], nspace[PMIX_MAX_NSLEN + 1];
    pmix_rank_t rank = 0;
    pmix_proc_t me;
    void *tinfo, *dirs;
    pmix_data_array_t tarray, darray;
    pmix_info_t *results = NULL;
    size_t nresults = 0;
    pmix_status_t rc;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:i:n:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'i': id = optarg; break;
        case 'n': hosts = optarg; break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile || NULL == id) {
        usage(argv[0]);
        return 1;
    }

    snprintf(uri, sizeof(uri), "file:%s", urifile);
    snprintf(nspace, sizeof(nspace), "alloc_release-%d", (int) getpid());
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

    /* Which allocation - and, to give back only part of it, which of its
     * nodes */
    dirs = PMIx_Info_list_start();
    PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, id, PMIX_STRING);
    if (NULL != hosts) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_NODE_LIST, hosts, PMIX_STRING);
    }
    PMIx_Info_list_convert(dirs, &darray);
    PMIx_Info_list_release(dirs);

    rc = PMIx_Allocation_request(PMIX_ALLOC_RELEASE, (pmix_info_t *) darray.array, darray.size,
                                 &results, &nresults);
    PMIx_Data_array_destruct(&darray);
    if (NULL != results) {
        PMIX_INFO_FREE(results, nresults);
    }
    printf("release of %s%s%s: %s\n", id, (NULL == hosts) ? "" : " nodes ",
           (NULL == hosts) ? "" : hosts, PMIx_Error_string(rc));

    PMIx_tool_finalize();
    return (PMIX_SUCCESS == rc) ? 0 : 1;
}
