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
 * With each node the controller reports its topology, as an index into
 * the topologies it sends once each (PMIX_TOPOLOGY_INFO); the PUs the
 * node offers (PMIX_AVAIL_CPUSET); and how it differs from that topology
 * (PMIX_TOPOLOGY_DIFF). A controller that sends topologies the older way,
 * as bare PMIX_HWLOC_XML_V2 strings, has them matched to their index by
 * position, which is what that form meant.
 *
 * A controller that attaches after startup - one started after dsched -
 * gives the pool its nodes then (dsched_nodes_controller_attached). That
 * happens once: nodes taken from a controller are kept when a controller
 * attaches again, so a controller that drops and reconnects does not
 * rebuild the pool.
 *
 * The pool is built during startup, from dsched_server_init, after we
 * attach to the controller and before our server module is registered.
 * The order matters: a tool that has a server module has its own
 * queries answered by that module, never by its server, so once ours is
 * registered a PMIX_QUERY_ALLOCATION would come back to us - posted to
 * an event loop that is not running yet - and not reach the
 * controller. Waiting for the answer here parks nothing: the event loop
 * has not started. A controller that attaches later is asked once our
 * module is registered, which a scheduler's PMIx sends to its controller
 * all the same (PMIX_CAP_SCHED_QUERY_CONTROLLER), and the answer is
 * taken on our event base.
 */

#include "dsched_config.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_printf.h"
#include "src/util/pmix_show_help.h"

#include "src/include/dsched_constants.h"
#include "src/include/dsched_globals.h"
#include "src/runtime/dsched_blocks.h"
#include "src/tools/dsched/dsched.h"

/* the pool came from a controller - a controller attaching later, the
 * same one reconnecting or another, does not replace it */
static bool pool_from_ctrl = false;

/* The most topologies an answer may index. A controller sends one for each
 * distinct kind of node, and an index past this is not one we will size an
 * array for */
#define DSCHED_MAX_TOPOLOGY_INDEX 65535

/* Record a topology the controller sent, under the index its nodes name it
 * by - a copy of src, or else loaded from xml. Loaded as PMIx loads one it
 * unpacks: keeping the PUs a cgroup denies (they are told apart by the
 * allowed set) and the I/O devices that matter, the GPUs and NICs among
 * them */
static pmix_status_t topology_add(int index, hwloc_topology_t src, const char *xml)
{
    dsched_topology_t *t;

    if (0 > index || DSCHED_MAX_TOPOLOGY_INDEX < index ||
        NULL != pmix_pointer_array_get_item(&dsched_globals.topologies, index)) {
        return PMIX_ERR_BAD_PARAM;
    }
    t = PMIX_NEW(dsched_topology_t);
    if (NULL == t) {
        return PMIX_ERR_NOMEM;
    }
    t->index = index;
    if (NULL != src) {
        if (0 != hwloc_topology_dup(&t->topo, src)) {
            t->topo = NULL;
            PMIX_RELEASE(t);
            return PMIX_ERR_NOMEM;
        }
    } else {
        if (0 != hwloc_topology_init(&t->topo)) {
            t->topo = NULL;
            PMIX_RELEASE(t);
            return PMIX_ERR_NOMEM;
        }
        if (0 != hwloc_topology_set_xmlbuffer(t->topo, xml, (int) strlen(xml) + 1) ||
            0 != hwloc_topology_set_io_types_filter(t->topo, HWLOC_TYPE_FILTER_KEEP_IMPORTANT) ||
            0 != hwloc_topology_set_flags(t->topo, HWLOC_TOPOLOGY_FLAG_INCLUDE_DISALLOWED |
                                                       HWLOC_TOPOLOGY_FLAG_IMPORT_SUPPORT) ||
            0 != hwloc_topology_load(t->topo)) {
            PMIX_RELEASE(t);
            return PMIX_ERR_BAD_PARAM;
        }
    }
    if (0 != pmix_pointer_array_set_item(&dsched_globals.topologies, index, t)) {
        PMIX_RELEASE(t);
        return PMIX_ERR_NOMEM;
    }
    return PMIX_SUCCESS;
}

/* One PMIX_TOPOLOGY_INFO entry of the controller's answer: the topology
 * (PMIX_TOPOLOGY2) and the index its nodes name it by */
static pmix_status_t take_topology(const pmix_value_t *val)
{
    pmix_info_t *info;
    size_t n, ninfo;
    int index = -1;
    bool have_index = false;
    pmix_topology_t *topo = NULL;

    if (PMIX_DATA_ARRAY != val->type || NULL == val->data.darray ||
        PMIX_INFO != val->data.darray->type) {
        return PMIX_ERR_BAD_PARAM;
    }
    info = (pmix_info_t *) val->data.darray->array;
    ninfo = val->data.darray->size;
    for (n = 0; NULL != info && n < ninfo; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_TOPOLOGY_INDEX)) {
            if (PMIX_SUCCESS != PMIx_Value_get_number(&info[n].value, &index, PMIX_INT)) {
                return PMIX_ERR_BAD_PARAM;
            }
            have_index = true;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_TOPOLOGY2)) {
            if (PMIX_TOPO != info[n].value.type || NULL == info[n].value.data.topo ||
                NULL == info[n].value.data.topo->source ||
                0 != strncmp(info[n].value.data.topo->source, "hwloc", 5) ||
                NULL == info[n].value.data.topo->topology) {
                return PMIX_ERR_BAD_PARAM;
            }
            topo = info[n].value.data.topo;
        }
    }
    if (!have_index || NULL == topo) {
        return PMIX_ERR_BAD_PARAM;
    }
    return topology_add(index, (hwloc_topology_t) topo->topology, NULL);
}

/* the topologies the pool came with - dropped with the pool */
static void topologies_empty(void)
{
    dsched_topology_t *t;
    int n;

    for (n = 0; n < dsched_globals.topologies.size; n++) {
        t = (dsched_topology_t *) pmix_pointer_array_get_item(&dsched_globals.topologies, n);
        if (NULL != t) {
            pmix_pointer_array_set_item(&dsched_globals.topologies, n, NULL);
            PMIX_RELEASE(t);
        }
    }
}

/* A host name, as dsched takes one: not empty, and nothing that would
 * make it a login (user@host) or a separator */
static bool good_name(const char *name)
{
    if ('\0' == name[0]) {
        return false;
    }
    return NULL == strpbrk(name, "@,:= \t");
}

/* how many units of a type a node's inventory holds */
static int node_count(const dsched_node_t *node, pmix_device_type_t type)
{
    int n, k = 0;

    for (n = 0; n < node->nunits; n++) {
        if (type == node->units[n].type) {
            ++k;
        }
    }
    return k;
}

/* Add one node to the pool */
static pmix_status_t pool_add(const char *name, char **aliases, int slots,
                              dsched_node_t **added)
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
    *added = node;
    return PMIX_SUCCESS;
}

/* One PMIX_NODE_INFO entry of the controller's answer */
static pmix_status_t take_controller_node(const pmix_value_t *val)
{
    pmix_info_t *info;
    size_t n, ninfo;
    const char *name = NULL, *avail = NULL, *diff = NULL;
    char **aliases = NULL;
    uint32_t nslots = 0;
    bool have_slots = false, have_topo = false;
    int slots, topo = -1;
    pmix_status_t rc;
    dsched_node_t *node;
    dsched_topology_t *t;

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
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_TOPOLOGY_INDEX)) {
            if (PMIX_SUCCESS != PMIx_Value_get_number(&info[n].value, &topo, PMIX_INT)) {
                PMIx_Argv_free(aliases);
                return PMIX_ERR_BAD_PARAM;
            }
            have_topo = true;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_AVAIL_CPUSET)) {
            if (PMIX_STRING != info[n].value.type || NULL == info[n].value.data.string) {
                PMIx_Argv_free(aliases);
                return PMIX_ERR_BAD_PARAM;
            }
            avail = info[n].value.data.string;
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_TOPOLOGY_DIFF)) {
            if (PMIX_STRING != info[n].value.type || NULL == info[n].value.data.string) {
                PMIx_Argv_free(aliases);
                return PMIX_ERR_BAD_PARAM;
            }
            diff = info[n].value.data.string;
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
    rc = pool_add(name, aliases, slots, &node);
    PMIx_Argv_free(aliases);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }

    /* what it is made of. A node whose topology we were not sent can still
     * be allocated whole, so that is said and not refused */
    if (have_topo) {
        t = (dsched_topology_t *) pmix_pointer_array_get_item(&dsched_globals.topologies, topo);
        if (NULL == t) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s node pool: %s names topology %d, which was not sent",
                                PMIX_NAME_PRINT(&dsched_globals.myid), name, topo);
        } else {
            PMIX_RETAIN(t);
            node->topology = t;
        }
    }
    if (NULL != avail) {
        node->available = hwloc_bitmap_alloc();
        if (NULL == node->available) {
            return PMIX_ERR_NOMEM;
        }
        if (0 != hwloc_bitmap_list_sscanf(node->available, avail)) {
            return PMIX_ERR_BAD_PARAM;
        }
    }
    if (NULL != diff) {
        node->topodiff = strdup(diff);
        if (NULL == node->topodiff) {
            return PMIX_ERR_NOMEM;
        }
    }
    pmix_output_verbose(2, dsched_globals.output,
                        "%s node pool: %s has topology %d, PUs %s%s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), name,
                        (NULL == node->topology) ? -1 : node->topology->index,
                        (NULL == avail) ? "(all allowed)" : avail,
                        (NULL == diff) ? "" : ", and differs from its topology");
    return PMIX_SUCCESS;
}

/* Work out each node's inventory, and cut it into blocks: the whole node,
 * then the blocks of each of the site's definitions. A node yields none of
 * a definition it cannot make one whole block of, and what is left over
 * once it has made all it can stays idle */
static void pool_blocks(void)
{
    pmix_pointer_array_t cut;
    dsched_blockdef_t *def;
    dsched_block_t *b;
    dsched_node_t *node;
    char **counts = NULL, *str;
    int n, m, made;

    PMIX_CONSTRUCT(&cut, pmix_pointer_array_t);
    pmix_pointer_array_init(&cut, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE, DSCHED_GLOBAL_ARRAY_MAX_SIZE,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
    for (n = 0; n < dsched_globals.nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&dsched_globals.nodes, n);
        if (NULL == node) {
            continue;
        }
        if (PMIX_SUCCESS != dsched_inventory_build(node)) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s node pool: the inventory of %s could not be worked out - it "
                                "can be allocated only whole",
                                PMIX_NAME_PRINT(&dsched_globals.myid), node->name);
        }
        (void) dsched_blocks_cut(node, NULL, false, &cut);
        PMIX_LIST_FOREACH (def, &dsched_globals.blockdefs, dsched_blockdef_t) {
            made = dsched_blocks_cut(node, def, dsched_globals.blocks_span_packages, &cut);
            pmix_asprintf(&str, "%d %s", (0 > made) ? 0 : made, def->name);
            PMIx_Argv_append_nosize(&counts, str);
            free(str);
        }
        str = PMIx_Argv_join(counts, ',');
        pmix_output_verbose(2, dsched_globals.output,
                            "%s node pool: %s holds %d cores and %d devices in %d package%s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), node->name,
                            node_count(node, PMIX_DEVTYPE_CORE),
                            node->nunits - node_count(node, PMIX_DEVTYPE_CORE), node->npackages,
                            (1 == node->npackages) ? "" : "s", (NULL == str) ? "" : str);
        free(str);
        PMIx_Argv_free(counts);
        counts = NULL;
    }
    for (m = 0; m < cut.size; m++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&cut, m);
        if (NULL != b) {
            b->index = pmix_pointer_array_add(&dsched_globals.blocks, b);
        }
    }
    PMIX_DESTRUCT(&cut);
}

static void pool_done(void)
{
    pool_blocks();
    if (0 == dsched_globals.avail.nnodes) {
        pmix_show_help("help-dsched.txt", "no-nodes", true);
    } else {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s node pool: %d nodes, %d slots, from the system controller",
                            PMIX_NAME_PRINT(&dsched_globals.myid), dsched_globals.avail.nnodes,
                            dsched_globals.avail.nslots);
    }
}

/* Take the nodes of the controller's answer to PMIX_QUERY_ALLOCATION
 * into the pool. On failure, say so - as fatal at startup, or not when
 * the controller attached later - and return DSCHED_ERR_SILENT */
static pmix_status_t take_allocation(pmix_status_t qrc, pmix_info_t *results, size_t nresults,
                                     bool late)
{
    pmix_info_t *entries;
    size_t n, m, k, nentries, ninfo;
    pmix_status_t rc;
    const char *reason = NULL;

    if (PMIX_SUCCESS != qrc && PMIX_ERR_PARTIAL_SUCCESS != qrc) {
        reason = PMIx_Error_string(qrc);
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
        /* the topologies first - they follow the nodes that name them */
        rc = PMIX_SUCCESS;
        ninfo = 0;
        for (m = 0; PMIX_SUCCESS == rc && NULL != entries && m < nentries; m++) {
            if (PMIX_CHECK_KEY(&entries[m], PMIX_TOPOLOGY_INFO)) {
                rc = take_topology(&entries[m].value);
                ++ninfo;
            }
        }
        /* the older form, if that is what we were sent: by position */
        for (m = 0, k = 0; 0 == ninfo && PMIX_SUCCESS == rc && NULL != entries && m < nentries;
             m++) {
            if (PMIX_CHECK_KEY(&entries[m], PMIX_HWLOC_XML_V2)) {
                if (PMIX_STRING != entries[m].value.type || NULL == entries[m].value.data.string) {
                    rc = PMIX_ERR_BAD_PARAM;
                } else {
                    rc = topology_add(k++, NULL, entries[m].value.data.string);
                }
            }
        }
        if (PMIX_SUCCESS != rc) {
            reason = "its description of a topology could not be read";
            break;
        }
        for (m = 0; PMIX_SUCCESS == rc && NULL != entries && m < nentries; m++) {
            if (PMIX_CHECK_KEY(&entries[m], PMIX_NODE_INFO)) {
                rc = take_controller_node(&entries[m].value);
            }
        }
        if (PMIX_SUCCESS != rc) {
            reason = "its description of a node could not be read";
        }
        break;
    }
    if (NULL != reason) {
        if (late) {
            pmix_show_help("help-dsched.txt", "controller-nodes-late", true,
                           PMIX_NAME_PRINT(&dsched_globals.syscontroller), reason);
        } else {
            pmix_show_help("help-dsched.txt", "controller-nodes", true,
                           PMIX_NAME_PRINT(&dsched_globals.syscontroller), reason);
        }
        return DSCHED_ERR_SILENT;
    }
    pool_from_ctrl = true;
    return PMIX_SUCCESS;
}

/* Ask the controller for the nodes in its DVM, at startup */
static pmix_status_t pool_from_controller(void)
{
    pmix_query_t query;
    pmix_info_t *results = NULL;
    size_t nresults = 0;
    pmix_status_t rc;

    PMIX_QUERY_CONSTRUCT(&query);
    PMIx_Argv_append_nosize(&query.keys, PMIX_QUERY_ALLOCATION);
    rc = PMIx_Query_info(&query, 1, &results, &nresults);
    PMIX_QUERY_DESTRUCT(&query);
    rc = take_allocation(rc, results, nresults, false);
    if (NULL != results) {
        PMIx_Info_free(results, nresults);
    }
    return rc;
}

pmix_status_t dsched_nodes_init(void)
{
    pmix_status_t rc;
    char *error = NULL;

    /* the site's resource blocks, which every node is cut into */
    rc = dsched_blockdefs_parse(dsched_globals.resource_blocks, &dsched_globals.blockdefs,
                                &error);
    if (PMIX_SUCCESS != rc) {
        pmix_show_help("help-dsched.txt", "bad-resource-blocks", true,
                       (NULL == dsched_globals.resource_blocks) ? "(none)"
                                                                : dsched_globals.resource_blocks,
                       (NULL == error) ? PMIx_Error_string(rc) : error);
        free(error);
        return DSCHED_ERR_SILENT;
    }

    if (dsched_globals.controller_connected) {
        rc = pool_from_controller();
        if (PMIX_SUCCESS != rc) {
            return rc;
        }
    }
    pool_done();
    return PMIX_SUCCESS;
}

/* take every node out of the pool, and zero the counts */
static void pool_empty(void)
{
    dsched_node_t *node;
    dsched_block_t *b;
    int n;

    for (n = 0; n < dsched_globals.blocks.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&dsched_globals.blocks, n);
        if (NULL != b) {
            pmix_pointer_array_set_item(&dsched_globals.blocks, n, NULL);
            PMIX_RELEASE(b);
        }
    }

    for (n = 0; n < dsched_globals.nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&dsched_globals.nodes, n);
        if (NULL != node) {
            pmix_pointer_array_set_item(&dsched_globals.nodes, n, NULL);
            PMIX_RELEASE(node);
        }
    }
    dsched_globals.avail.nnodes = 0;
    dsched_globals.avail.nslots = 0;
    topologies_empty();
}

/* The controller's answer, on dsched_globals.evbase: its nodes become
 * the pool, which until now was empty */
static void ctrl_pool(int sd, short args, void *cbdata)
{
    dsched_shift_caddy_t *cd = (dsched_shift_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    /* another controller's nodes may have been taken while this one
     * answered */
    if (!pool_from_ctrl) {
        if (PMIX_SUCCESS == take_allocation(cd->status, cd->info, cd->ninfo, true)) {
            pool_done();
        } else {
            /* drop whatever was taken before the answer failed */
            pool_empty();
        }
    }
    if (NULL != cd->info) {
        PMIx_Info_free(cd->info, cd->ninfo);
    }
    PMIX_RELEASE(cd);
}

/* The controller's answer, on PMIx's progress thread: copy it and shift
 * it to dsched_globals.evbase */
static void ctrl_query_cb(pmix_status_t status, pmix_info_t *info, size_t ninfo, void *cbdata,
                          pmix_release_cbfunc_t release_fn, void *release_cbdata)
{
    dsched_shift_caddy_t *cd;
    size_t n;
    DSCHED_HIDE_UNUSED_PARAMS(cbdata);

    cd = PMIX_NEW(dsched_shift_caddy_t);
    cd->status = status;
    if (NULL != info && 0 < ninfo) {
        cd->info = PMIx_Info_create(ninfo);
        if (NULL == cd->info) {
            cd->status = PMIX_ERR_NOMEM;
        } else {
            cd->ninfo = ninfo;
            for (n = 0; n < ninfo; n++) {
                PMIx_Info_xfer(&cd->info[n], &info[n]);
            }
        }
    }
    if (NULL != release_fn) {
        release_fn(release_cbdata);
    }
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, ctrl_pool);
}

/* A system controller has attached after startup, and is now our PMIx
 * server: take its nodes as the pool, unless the pool already came from
 * a controller. Runs on dsched_globals.evbase. */
void dsched_nodes_controller_attached(void)
{
    pmix_query_t query;
    pmix_status_t rc;

    if (pool_from_ctrl) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s node pool: keeping the nodes already taken from a system controller",
                            PMIX_NAME_PRINT(&dsched_globals.myid));
        return;
    }

    /* PMIx copies the query, so it need not outlive the call */
    PMIX_QUERY_CONSTRUCT(&query);
    PMIx_Argv_append_nosize(&query.keys, PMIX_QUERY_ALLOCATION);
    rc = PMIx_Query_info_nb(&query, 1, ctrl_query_cb, NULL);
    PMIX_QUERY_DESTRUCT(&query);
    if (PMIX_SUCCESS != rc) {
        pmix_show_help("help-dsched.txt", "controller-nodes-late", true,
                       PMIX_NAME_PRINT(&dsched_globals.syscontroller), PMIx_Error_string(rc));
    }
}
