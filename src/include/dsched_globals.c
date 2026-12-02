#include "dsched_config.h"

#include <stdarg.h>

#include "src/include/dsched_globals.h"

dsched_globals_t dsched_globals = {
    .myid = PMIX_PROC_STATIC_INIT,
    .pid = 0,
    .evbase = NULL,
    .evactive = false,
    .initialized = false,
    .version_string = NULL,
    .basename = NULL,
    .hostname = NULL,
    .aliases = NULL,
    .nodes = PMIX_POINTER_ARRAY_STATIC_INIT,
    .sessions = PMIX_POINTER_ARRAY_STATIC_INIT,
    .topologies = PMIX_POINTER_ARRAY_STATIC_INIT,
    .blocks = PMIX_POINTER_ARRAY_STATIC_INIT,
    .blockdefs = PMIX_LIST_STATIC_INIT(dsched_globals.blockdefs),
    .userdefs = PMIX_LIST_STATIC_INIT(dsched_globals.userdefs),
    .resource_blocks = NULL,
    .blocks_span_packages = false,
    .pending = PMIX_LIST_STATIC_INIT(dsched_globals.pending),
    .round_active = false,
    .round_again = false,
    .next_session_id = 1,
    .next_alloc_id = 1,
    .avail.nnodes = 0,
    .avail.nslots = 0,
    .param_files = NULL,
    .override_param_file = NULL,
    .suppress_override_warning = false,
    .clean_output = -1,
    .tmpdir = NULL,
    .prohibited_session_dirs = NULL,
    .exit_status = 0,
    .debug = false,
    .verbosity = -1,
    .output = -1,
    .pmix_output = -1,
    .report_uri = NULL,
    .tools = PMIX_LIST_STATIC_INIT(dsched_globals.tools),
    .syscontroller = PMIX_PROC_STATIC_INIT,
    .controller_connected = false,
    .parent_fd = -1,
    .server_initialized = false,
    .progress_thread_cpus = NULL,
    .bind_progress_thread_reqd = false,
    .keep_fqdn_hostnames = false,
    .strip_prefixes = NULL
};

#if DSCHED_PICKY_COMPILERS
void dsched_hide_unused_params(int x, ...)
{
    va_list ap;
    (void)x;
    va_start(ap, x);
    va_end(ap);
}
#endif

bool dsched_check_host_is_local(const char *name)
{
    int i;

    if (0 == strcmp(name, dsched_globals.hostname) ||
        0 == strcmp(name, "localhost") ||
        0 == strcmp(name, "127.0.0.1")) {
        return true;
    }

    if (NULL != dsched_globals.aliases) {
        for (i = 0; NULL != dsched_globals.aliases[i]; i++) {
            if (0 == strcmp(name, dsched_globals.aliases[i])) {
                return true;
            }
        }
    }
    return false;
}


dsched_node_t* dsched_node_match(pmix_list_t *nodes,
                                 const char *name,
                                 uint32_t nodeid)
{
    int m, n;
    dsched_node_t *nptr;
    char *nm;

    /* does the name refer to me? */
    if (NULL != name) {
        if (dsched_check_host_is_local(name)) {
            nm = dsched_globals.hostname;
        } else {
            nm = (char*)name;
        }
    } else {
        nm = NULL;
    }

    if (NULL != nodes) {
        PMIX_LIST_FOREACH(nptr, nodes, dsched_node_t) {
            if (UINT32_MAX != nodeid) {
                if (nptr->nodeid == nodeid) {
                    return nptr;
                }
            }
            if (NULL != nm) {
                if (0 == strcmp(nptr->name, nm)) {
                    return nptr;
                }
                if (NULL == nptr->aliases) {
                    continue;
                }
                /* no choice but an exhaustive search - fortunately, these lists are short! */
                for (m = 0; NULL != nptr->aliases[m]; m++) {
                    if (0 == strcmp(name, nptr->aliases[m])) {
                        /* this is the node! */
                        return nptr;
                    }
                }
            }
        }
    } else {
        if (UINT32_MAX != nodeid) {
            /* get the node object at that index */
            nptr = (dsched_node_t *) pmix_pointer_array_get_item(&dsched_globals.nodes, nodeid);
            if (NULL != nptr) {
                return nptr;
            }
        }
        if (NULL != nm) {
            /* check the node pool */
            for (n=0; n < dsched_globals.nodes.size; n++) {
                nptr = (dsched_node_t*)pmix_pointer_array_get_item(&dsched_globals.nodes, n);
                if (NULL == nptr) {
                    continue;
                }
                if (0 == strcmp(nptr->name, nm)) {
                    return nptr;
                }
                if (NULL == nptr->aliases) {
                    continue;
                }
                /* no choice but an exhaustive search - fortunately, these lists are short! */
                for (m = 0; NULL != nptr->aliases[m]; m++) {
                    if (0 == strcmp(name, nptr->aliases[m])) {
                        /* this is the node! */
                        return nptr;
                    }
                }
            }
        }
    }

    return NULL;
}

bool dsched_nptr_match(dsched_node_t *n1, dsched_node_t *n2)
{
    size_t i, m;

    /* start with the simple check */
    if (0 == strcmp(n1->name, n2->name)) {
        return true;
    }

    if (NULL != n1->aliases) {
        for (i = 0; NULL != n1->aliases[i]; i++) {
            if (0 == strcmp(n1->aliases[i], n2->name)) {
                return true;
            }
            if (NULL != n2->aliases) {
                for (m = 0; NULL != n2->aliases[m]; m++) {
                    if (0 == strcmp(n2->aliases[m], n1->name)) {
                        return true;
                    }
                    if (0 == strcmp(n1->aliases[i], n2->aliases[m])) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}


static void topocon(dsched_topology_t *p)
{
    p->index = -1;
    p->topo = NULL;
    p->sig = NULL;
}
static void topodes(dsched_topology_t *p)
{
    if (NULL != p->topo) {
        hwloc_topology_destroy(p->topo);
    }
    free(p->sig);
}
PMIX_CLASS_INSTANCE(dsched_topology_t, pmix_object_t, topocon, topodes);

static void dsched_node_construct(dsched_node_t *node)
{
    node->index = -1;
    node->name = NULL;
    node->rawname = NULL;
    node->aliases = NULL;
    node->nodeid = UINT32_MAX;
    node->slots = 0;
    node->slots_available = 0;
    node->slots_inuse = 0;
    node->slots_max = 0;
    node->topology = NULL;
    node->available = NULL;
    node->topodiff = NULL;
    node->units = NULL;
    node->nunits = 0;
    node->nallocated = 0;
    node->npackages = 0;
    node->nnuma = 0;
    node->session = NULL;

    node->flags = 0;
    PMIX_CONSTRUCT(&node->attributes, pmix_list_t);
}

static void dsched_node_destruct(dsched_node_t *node)
{
    int n;

    if (NULL != node->name) {
        free(node->name);
        node->name = NULL;
    }
    if (NULL != node->rawname) {
        free(node->rawname);
        node->rawname = NULL;
    }
    if (NULL != node->aliases) {
        PMIx_Argv_free(node->aliases);
        node->aliases = NULL;
    }
    if (NULL != node->topology) {
        PMIX_RELEASE(node->topology);
        node->topology = NULL;
    }
    if (NULL != node->available) {
        hwloc_bitmap_free(node->available);
        node->available = NULL;
    }
    free(node->topodiff);
    node->topodiff = NULL;
    for (n = 0; NULL != node->units && n < node->nunits; n++) {
        if (NULL != node->units[n].cpus) {
            hwloc_bitmap_free(node->units[n].cpus);
        }
        free(node->units[n].name);
    }
    free(node->units);
    node->units = NULL;

    /* release the attributes */
    PMIX_LIST_DESTRUCT(&node->attributes);
}

PMIX_CLASS_INSTANCE(dsched_node_t, pmix_object_t,
                    dsched_node_construct, dsched_node_destruct);

static void sesscon(dsched_session_t *p)
{
    p->index = -1;
    p->session_id = 0;
    p->user_refid = NULL;
    p->alloc_refid = NULL;
    PMIx_Load_procid(&p->requestor, NULL, PMIX_RANK_INVALID);
    p->uid = 0;
    p->gid = 0;
    p->on_rte = false;
    p->returning = false;
    p->answering = NULL;
    p->ends = 0;
    PMIX_CONSTRUCT(&p->nodes, pmix_pointer_array_t);
    pmix_pointer_array_init(&p->nodes, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE,
                            DSCHED_GLOBAL_ARRAY_MAX_SIZE, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
    PMIX_CONSTRUCT(&p->blocks, pmix_pointer_array_t);
    pmix_pointer_array_init(&p->blocks, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE,
                            DSCHED_GLOBAL_ARRAY_MAX_SIZE, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
}
static void sessdes(dsched_session_t *p)
{
    dsched_node_t *node;
    int n, m;

    free(p->user_refid);
    free(p->alloc_refid);
    if (NULL != p->answering) {
        PMIX_RELEASE(p->answering);
    }
    for (n = 0; n < p->nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&p->nodes, n);
        if (NULL != node) {
            if (p == node->session) {
                node->session = NULL;
            }
            PMIX_RELEASE(node);
        }
    }
    PMIX_DESTRUCT(&p->nodes);
    for (n = 0; n < p->blocks.size; n++) {
        dsched_block_t *b = (dsched_block_t *) pmix_pointer_array_get_item(&p->blocks, n);
        if (NULL == b) {
            continue;
        }
        /* whatever of it we still hold is free once we are gone */
        for (m = 0; m < b->nunits; m++) {
            if (p == b->node->units[b->units[m]].session) {
                b->node->units[b->units[m]].session = NULL;
                b->node->nallocated--;
            }
        }
        if (p == b->node->session) {
            b->node->session = NULL;
        }
        PMIX_RELEASE(b);
    }
    PMIX_DESTRUCT(&p->blocks);
}
PMIX_CLASS_INSTANCE(dsched_session_t, pmix_object_t, sesscon, sessdes);


static void scon(dsched_shift_caddy_t *p)
{
    p->status = PMIX_ERROR;
    p->order = 0;
    p->info = NULL;
    p->ninfo = 0;
    p->cbdata = NULL;
    PMIx_Load_procid(&p->target, NULL, PMIX_RANK_INVALID);
    p->uid = 0;
    p->gid = 0;
    p->pid = 0;
    p->flag = false;
    p->hostname = NULL;
    p->cmdline = NULL;
    p->launcher = false;
    p->scheduler = false;
    p->queries = NULL;
    p->nqueries = 0;
    p->req = NULL;
    p->mt = NULL;
    p->alloc = NULL;
    p->trk = NULL;
    PMIX_CONSTRUCT(&p->allocations, pmix_pointer_array_t);
    pmix_pointer_array_init(&p->allocations,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE,
                            DSCHED_GLOBAL_ARRAY_MAX_SIZE,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
    p->evcbfunc = NULL;
    p->infocbfunc = NULL;
    p->toolcbfunc = NULL;
}
static void sdes(dsched_shift_caddy_t *p)
{
    int n;
    void *ptr;

    for (n=0; n < p->allocations.size; n++) {
        ptr = pmix_pointer_array_get_item(&p->allocations, n);
        if (NULL != ptr) {
            PMIX_RELEASE(ptr);
        }
    }
    if (NULL != p->trk) {
        PMIX_RELEASE(p->trk);
    }
    if (NULL != p->hostname) {
        free(p->hostname);
    }
    if (NULL != p->cmdline) {
        free(p->cmdline);
    }
}
PMIX_CLASS_INSTANCE(dsched_shift_caddy_t,
                    pmix_object_t,
                    scon, sdes);

static void req_con(dsched_req_t *p)
{
    PMIx_Load_procid(&p->requestor, NULL, PMIX_RANK_INVALID);
    p->directive = 0;
    p->pending = false;
    p->copy = false;  // data is not a local copy
    p->data = NULL;
    p->ndata = 0;
    p->cbfunc = NULL;
    p->cbdata = NULL;
    p->status = PMIX_ERR_NOT_SUPPORTED;
    p->user_refid = NULL;
    p->alloc_refid = NULL;
    p->num_nodes = 0;
    p->nlist = NULL;
    p->exclude = NULL;
    p->num_cpus = 0;
    p->ncpulist = NULL;
    p->cpulist = NULL;
    p->memsize = 0.0;
    p->time = NULL;
    p->timelimit = -1;
    p->tlimit = NULL;
    p->timeset = -1;
    p->queue = NULL;
    p->preemptible = false;
    p->lend = NULL;
    p->image = NULL;
    p->waitall = false;
    p->share = false;
    p->noshell = false;
    p->dependency = NULL;
    p->begintime = NULL;
    p->sessionID = UINT32_MAX;
    p->grant_id = NULL;
    p->target = NULL;
    p->received = 0;
    p->allocation = NULL;
    p->nodes_wanted = NULL;
    p->nodes_excluded = NULL;
    PMIx_Load_procid(&p->client, NULL, PMIX_RANK_INVALID);
    p->rblock = NULL;
    p->nblocks = 0;
    p->rbdef = NULL;
    PMIX_CONSTRUCT(&p->followers, pmix_list_t);
    p->uid = 0;
    p->gid = 0;
    p->have_uid = false;
    p->alloc_uid = 0;
    p->alloc_gid = 0;
    p->have_alloc_uid = false;
    p->have_alloc_gid = false;
}
static void req_des(dsched_req_t *p)
{
    if (NULL != p->data && p->copy) {
        PMIx_Info_free(p->data, p->ndata);
    }
    if (NULL != p->user_refid) {
        free(p->user_refid);
    }
    if (NULL != p->alloc_refid) {
        free(p->alloc_refid);
    }
    if (NULL != p->nlist) {
        free(p->nlist);
    }
    if (NULL != p->exclude) {
        free(p->exclude);
    }
    if (NULL != p->ncpulist) {
        free(p->ncpulist);
    }
    if (NULL != p->cpulist) {
        free(p->cpulist);
    }
    if (NULL != p->time) {
        free(p->time);
    }
    if (NULL != p->queue) {
        free(p->queue);
    }
    if (NULL != p->lend) {
        free(p->lend);
    }
    if (NULL != p->image) {
        free(p->image);
    }
    if (NULL != p->dependency) {
        free(p->dependency);
    }
    if (NULL != p->begintime) {
        free(p->begintime);
    }
    PMIx_Argv_free(p->nodes_wanted);
    PMIx_Argv_free(p->nodes_excluded);
    free(p->rblock);
    free(p->grant_id);
    free(p->tlimit);
    if (NULL != p->target) {
        PMIX_RELEASE(p->target);
    }
    if (NULL != p->rbdef) {
        PMIX_RELEASE(p->rbdef);
    }
    PMIX_LIST_DESTRUCT(&p->followers);
    /* a request that was refused, or not yet scheduled, holds none */
    if (NULL != p->allocation) {
        PMIX_RELEASE(p->allocation);
    }
}
PMIX_CLASS_INSTANCE(dsched_req_t,
                    pmix_list_item_t,
                    req_con, req_des);

static void drtcon(dsched_req_item_t *p)
{
    p->req = NULL;
}
static void drtdes(dsched_req_item_t *p)
{
    if (NULL != p->req) {
        PMIX_RELEASE(p->req);
    }
}
PMIX_CLASS_INSTANCE(dsched_req_item_t,
                    pmix_list_item_t,
                    drtcon, drtdes);

static void alloc_con(dsched_alloc_t *p)
{
    p->scheduler = NULL;
    p->pri = 0;
    p->req = NULL;
    p->status = PMIX_SUCCESS;
    PMIX_CONSTRUCT(&p->allocation, pmix_pointer_array_t);
    pmix_pointer_array_init(&p->allocation,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE,
                            DSCHED_GLOBAL_ARRAY_MAX_SIZE,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
}
static void alloc_des(dsched_alloc_t *p)
{
    void *ptr;
    int n;

    if (NULL != p->scheduler) {
        free(p->scheduler);
    }
    if (NULL != p->req) {
        PMIX_RELEASE(p->req);
    }
    for (n=0; n < p->allocation.size; n++) {
        ptr = pmix_pointer_array_get_item(&p->allocation, n);
        if (NULL != ptr) {
            PMIX_RELEASE(ptr);
        }
    }
    PMIX_DESTRUCT(&p->allocation);
}
PMIX_CLASS_INSTANCE(dsched_alloc_t,
                    pmix_list_item_t,
                    alloc_con, alloc_des);

static void dmetacon(dsched_meta_t *p)
{
    p->cbfunc = NULL;
    p->nactive = 0;
    p->nresponded = 0;
    p->pool = NULL;
    p->npool = 0;
    p->blocks = NULL;
    p->nblocks = 0;
    p->pending = NULL;
    p->npending = 0;
    p->alloc = NULL;
}
static void dmetades(dsched_meta_t *p)
{
    int n;

    for (n = 0; NULL != p->pool && n < p->npool; n++) {
        PMIX_RELEASE(p->pool[n].node);
    }
    free(p->pool);
    for (n = 0; NULL != p->blocks && n < p->nblocks; n++) {
        PMIX_RELEASE(p->blocks[n].block);
    }
    free(p->blocks);
    for (n = 0; NULL != p->pending && n < p->npending; n++) {
        PMIX_RELEASE(p->pending[n]);
    }
    free(p->pending);
    if (NULL != p->alloc) {
        PMIX_RELEASE(p->alloc);
    }
}
PMIX_CLASS_INSTANCE(dsched_meta_t,
                    pmix_object_t,
                    dmetacon, dmetades);

static void tcon(dsched_op_tracker_t *p)
{
    p->nactive = 0;
    p->nresponded = 0;
    p->cbdata = NULL;
}
PMIX_CLASS_INSTANCE(dsched_op_tracker_t,
                    pmix_object_t,
                    tcon, NULL);
