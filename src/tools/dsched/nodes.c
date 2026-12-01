/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * The node pool: the nodes dsched allocates from.
 *
 * The nodes come from the backbone, which owns the inventory: the pool
 * is the nodes of the system controller's DVM, with their slots, as the
 * controller reports them (PMIX_QUERY_ALLOCATION). dsched has no source
 * of nodes of its own. Without a controller the pool is empty, and
 * dsched says so.
 *
 * The pool is built during startup, from dsched_server_init, after we
 * attach to the controller and before our server module is registered.
 * The order matters: a tool that has a server module has its own
 * queries answered by that module, never by its server, so once ours is
 * registered a PMIX_QUERY_ALLOCATION would come back to us - posted to
 * an event loop that is not running yet - and not reach the
 * controller. Waiting for the answer here parks nothing: the event loop
 * has not started.
 */

#include "dsched_config.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_show_help.h"

#include "src/include/dsched_constants.h"
#include "src/include/dsched_globals.h"
#include "src/tools/dsched/dsched.h"

/* A host name, as dsched takes one: not empty, and nothing that would
 * make it a login (user@host) or a separator */
static bool good_name(const char *name)
{
    if ('\0' == name[0]) {
        return false;
    }
    return NULL == strpbrk(name, "@,:= \t");
}

/* Add one node to the pool */
static pmix_status_t pool_add(const char *name, char **aliases, int slots)
{
    dsched_node_t *node;

    if (INT_MAX - dsched_globals.avail.nslots < slots) {
        return PMIX_ERR_BAD_PARAM;
    }
    node = PMIX_NEW(dsched_node_t);
    if (NULL == node) {
        return PMIX_ERR_NOMEM;
    }
    node->name = strdup(name);
    if (NULL == node->name) {
        PMIX_RELEASE(node);
        return PMIX_ERR_NOMEM;
    }
    if (NULL != aliases) {
        node->aliases = PMIx_Argv_copy(aliases);
    }
    node->slots = slots;
    node->slots_available = slots;
    node->index = pmix_pointer_array_add(&dsched_globals.nodes, node);
    if (0 > node->index) {
        PMIX_RELEASE(node);
        return PMIX_ERR_NOMEM;
    }
    dsched_globals.avail.nnodes++;
    dsched_globals.avail.nslots += slots;
    pmix_output_verbose(2, dsched_globals.output,
                        "%s node pool: %s with %d slot%s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), name, slots,
                        (1 == slots) ? "" : "s");
    return PMIX_SUCCESS;
}

/* One PMIX_NODE_INFO entry of the controller's answer */
static pmix_status_t take_controller_node(const pmix_value_t *val)
{
    pmix_info_t *info;
    size_t n, ninfo;
    const char *name = NULL;
    char **aliases = NULL;
    uint32_t nslots = 0;
    bool have_slots = false;
    int slots;
    pmix_status_t rc;

    if (PMIX_DATA_ARRAY != val->type || NULL == val->data.darray ||
        PMIX_INFO != val->data.darray->type) {
        return PMIX_ERR_BAD_PARAM;
    }
    info = (pmix_info_t *) val->data.darray->array;
    ninfo = val->data.darray->size;
    for (n = 0; NULL != info && n < ninfo; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_HOSTNAME)) {
            if (PMIX_STRING != info[n].value.type || NULL == info[n].value.data.string) {
                PMIx_Argv_free(aliases);
                return PMIX_ERR_BAD_PARAM;
            }
            name = info[n].value.data.string;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_HOSTNAME_ALIASES)) {
            if (PMIX_STRING == info[n].value.type && NULL != info[n].value.data.string &&
                NULL == aliases) {
                aliases = PMIx_Argv_split(info[n].value.data.string, ',');
            }
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_NUM_SLOTS)) {
            if (PMIX_SUCCESS != PMIx_Value_get_number(&info[n].value, &nslots, PMIX_UINT32)) {
                PMIx_Argv_free(aliases);
                return PMIX_ERR_BAD_PARAM;
            }
            have_slots = true;
        }
    }
    if (NULL == name || !good_name(name)) {
        PMIx_Argv_free(aliases);
        return PMIX_ERR_BAD_PARAM;
    }
    /* a node the controller gives no slots has none to allocate */
    if (!have_slots || 0 == nslots) {
        pmix_output_verbose(2, dsched_globals.output,
                            "%s node pool: controller node %s has no slots - skipped",
                            PMIX_NAME_PRINT(&dsched_globals.myid), name);
        PMIx_Argv_free(aliases);
        return PMIX_SUCCESS;
    }
    slots = (INT_MAX < nslots) ? INT_MAX : (int) nslots;
    rc = pool_add(name, aliases, slots);
    PMIx_Argv_free(aliases);
    return rc;
}

static void pool_done(void)
{
    if (0 == dsched_globals.avail.nnodes) {
        pmix_show_help("help-dsched.txt", "no-nodes", true);
    } else {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s node pool: %d nodes, %d slots, from the system controller",
                            PMIX_NAME_PRINT(&dsched_globals.myid), dsched_globals.avail.nnodes,
                            dsched_globals.avail.nslots);
    }
}

/* Ask the controller for the nodes in its DVM */
static pmix_status_t pool_from_controller(void)
{
    pmix_query_t query;
    pmix_info_t *results = NULL, *entries;
    size_t nresults = 0, n, m, nentries;
    pmix_status_t rc;
    const char *reason = NULL;

    PMIX_QUERY_CONSTRUCT(&query);
    PMIx_Argv_append_nosize(&query.keys, PMIX_QUERY_ALLOCATION);
    rc = PMIx_Query_info(&query, 1, &results, &nresults);
    PMIX_QUERY_DESTRUCT(&query);
    if (PMIX_SUCCESS != rc && PMIX_ERR_PARTIAL_SUCCESS != rc) {
        reason = PMIx_Error_string(rc);
    }
    for (n = 0; NULL == reason && n < nresults; n++) {
        if (!PMIX_CHECK_KEY(&results[n], PMIX_QUERY_ALLOCATION)) {
            continue;
        }
        if (PMIX_DATA_ARRAY != results[n].value.type || NULL == results[n].value.data.darray ||
            PMIX_INFO != results[n].value.data.darray->type) {
            reason = "its answer could not be read";
            break;
        }
        entries = (pmix_info_t *) results[n].value.data.darray->array;
        nentries = results[n].value.data.darray->size;
        rc = PMIX_SUCCESS;
        for (m = 0; PMIX_SUCCESS == rc && NULL != entries && m < nentries; m++) {
            // the topologies that follow the nodes are not used yet
            if (PMIX_CHECK_KEY(&entries[m], PMIX_NODE_INFO)) {
                rc = take_controller_node(&entries[m].value);
            }
        }
        if (PMIX_SUCCESS != rc) {
            reason = "its description of a node could not be read";
        }
        break;
    }
    if (NULL != results) {
        PMIx_Info_free(results, nresults);
    }
    if (NULL != reason) {
        pmix_show_help("help-dsched.txt", "controller-nodes", true,
                       PMIX_NAME_PRINT(&dsched_globals.syscontroller), reason);
        return DSCHED_ERR_SILENT;
    }
    return PMIX_SUCCESS;
}

pmix_status_t dsched_nodes_init(void)
{
    pmix_status_t rc;

    if (dsched_globals.controller_connected) {
        rc = pool_from_controller();
        if (PMIX_SUCCESS != rc) {
            return rc;
        }
    }
    pool_done();
    return PMIX_SUCCESS;
}
