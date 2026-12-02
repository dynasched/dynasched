/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * What every example does the same way: connect to a server as a tool,
 * make an allocation request, and print the answer. Each example program
 * shows only what is particular to it.
 *
 * PMIx's public API only, as any application or tool would use.
 */

#ifndef DSCHED_EXAMPLES_H
#define DSCHED_EXAMPLES_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pmix_tool.h>

/* PMIX_ALLOC_TIME_LIMIT is in PMIx only from the version that defines
 * it. Built against an older one, the examples refuse to set a limit,
 * and define the key only so that they compile. */
#if defined(PMIX_ALLOC_TIME_LIMIT)
#    define EXAMPLE_HAVE_TIME_LIMIT 1
#else
#    define EXAMPLE_HAVE_TIME_LIMIT 0
#    define PMIX_ALLOC_TIME_LIMIT "pmix.alloc.tlim"
#endif

/* Connect to the server whose URI is in urifile - PRRTE's, which passes
 * requests on to dsched, or dsched's own - as a tool. dsched accepts a
 * tool only if it names itself, so give a namespace and rank of our own.
 * Returns 0 on success. */
static inline int example_connect(const char *urifile, const char *name)
{
    char uri[1024], nspace[PMIX_MAX_NSLEN + 1];
    pmix_rank_t rank = 0;
    pmix_proc_t me;
    pmix_data_array_t darray;
    pmix_status_t rc;
    void *list;

    // [connect]
    snprintf(uri, sizeof(uri), "file:%s", urifile);
    snprintf(nspace, sizeof(nspace), "%s-%d", name, (int) getpid());
    list = PMIx_Info_list_start();
    PMIx_Info_list_add(list, PMIX_SERVER_URI, uri, PMIX_STRING);
    PMIx_Info_list_add(list, PMIX_TOOL_NSPACE, nspace, PMIX_STRING);
    PMIx_Info_list_add(list, PMIX_TOOL_RANK, &rank, PMIX_PROC_RANK);
    PMIx_Info_list_convert(list, &darray);
    PMIx_Info_list_release(list);
    rc = PMIx_tool_init(&me, (pmix_info_t *) darray.array, darray.size);
    PMIx_Data_array_destruct(&darray);
    // [/connect]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "could not connect to %s: %s\n", uri, PMIx_Error_string(rc));
        return 1;
    }
    return 0;
}

/* Make an allocation request with the directives in the info list dirs,
 * which is released, and wait for its answer. results receives what the
 * answer carries, to be freed with PMIX_INFO_FREE. */
static inline pmix_status_t example_request(pmix_alloc_directive_t directive, void *dirs,
                                            pmix_info_t **results, size_t *nresults)
{
    pmix_data_array_t darray;
    pmix_status_t rc;

    PMIx_Info_list_convert(dirs, &darray);
    PMIx_Info_list_release(dirs);
    *results = NULL;
    *nresults = 0;
    rc = PMIx_Allocation_request(directive, (pmix_info_t *) darray.array, darray.size,
                                 results, nresults);
    PMIx_Data_array_destruct(&darray);
    return rc;
}

/* Print what an answer says about an allocation */
static inline void example_print(const pmix_info_t *results, size_t nresults)
{
    size_t n;

    for (n = 0; n < nresults; n++) {
        if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_ID)) {
            printf("allocation id: %s\n", results[n].value.data.string);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_REQ_ID)) {
            printf("request id:    %s\n", results[n].value.data.string);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_SESSION_ID)) {
            printf("session id:    %u\n", results[n].value.data.uint32);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_NODE_LIST)) {
            printf("nodes:         %s\n", results[n].value.data.string);
        } else if (PMIX_CHECK_KEY(&results[n], PMIX_ALLOC_NUM_CPUS)) {
            printf("cpus:          %llu\n",
                   (unsigned long long) results[n].value.data.uint64);
        }
    }
}

#endif /* DSCHED_EXAMPLES_H */
