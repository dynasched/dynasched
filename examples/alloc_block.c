/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * alloc_block: define a resource block of our own, and ask for some.
 *
 *   alloc_block --uri FILE --name NAME --cores N [--gpus N] [--nblocks N]
 *
 * A block a requester defines is its own: one defined in a session is
 * seen by every job in that session, and one defined by a tool, as here,
 * by that tool alone - which is why this program defines the block and
 * asks for it in one go. dsched grants it as the blocks of its minimum
 * allocatable unit that hold it, since only whole units are allocated.
 */

#include <getopt.h>

#include "examples.h"

static void usage(const char *prog)
{
    fprintf(stderr, "usage: %s --uri FILE --name NAME --cores N [--gpus N] [--nblocks N]\n",
            prog);
}

int main(int argc, char **argv)
{
    static const struct option opts[] = {
        {"uri", required_argument, NULL, 'u'},
        {"name", required_argument, NULL, 'b'},
        {"cores", required_argument, NULL, 'c'},
        {"gpus", required_argument, NULL, 'g'},
        {"nblocks", required_argument, NULL, 'k'},
        {NULL, 0, NULL, 0}
    };
    char *urifile = NULL, *name = NULL;
    uint64_t nblocks = 1;
    pmix_resource_unit_t units[2];
    size_t nunits = 0;
    unsigned long cores = 0, gpus = 0;
    pmix_info_t *results;
    size_t nresults;
    pmix_status_t rc;
    void *dirs;
    int c;

    while (-1 != (c = getopt_long(argc, argv, "u:b:c:g:k:", opts, NULL))) {
        switch (c) {
        case 'u': urifile = optarg; break;
        case 'b': name = optarg; break;
        case 'c': cores = strtoul(optarg, NULL, 10); break;
        case 'g': gpus = strtoul(optarg, NULL, 10); break;
        case 'k': nblocks = strtoull(optarg, NULL, 10); break;
        default: usage(argv[0]); return 1;
        }
    }
    if (NULL == urifile || NULL == name || 0 == cores) {
        usage(argv[0]);
        return 1;
    }
    if (0 != example_connect(urifile, "alloc_block")) {
        return 1;
    }

    // [define]
    /* The block: so many cores, and so many GPUs */
    memset(units, 0, sizeof(units));
    units[nunits].type = PMIX_DEVTYPE_CORE;
    units[nunits++].count = cores;
    if (0 < gpus) {
        units[nunits].type = PMIX_DEVTYPE_GPU;
        units[nunits++].count = gpus;
    }
    rc = PMIx_Resource_block(PMIX_RESOURCE_BLOCK_DEFINE, name, units, nunits, NULL, 0);
    // [/define]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "could not define %s: %s\n", name, PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }
    printf("defined %s\n", name);

    // [request]
    /* Ask for so many of them, by name */
    dirs = PMIx_Info_list_start();
    PMIx_Info_list_add(dirs, PMIX_ALLOC_RES_BLOCK, name, PMIX_STRING);
    PMIx_Info_list_add(dirs, PMIX_ALLOC_NUM_BLOCKS, &nblocks, PMIX_UINT64);
    rc = example_request(PMIX_ALLOC_NEW, dirs, &results, &nresults);
    // [/request]
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "allocation refused: %s\n", PMIx_Error_string(rc));
        PMIx_tool_finalize();
        return 1;
    }
    example_print(results, nresults);
    PMIX_INFO_FREE(results, nresults);

    PMIx_tool_finalize();
    return 0;
}
