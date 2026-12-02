/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * Scheduling rounds, and what they grant.
 *
 * Allocation requests wait on dsched_globals.pending, oldest first. A
 * round hands the schedulers a snapshot of the pool, its resource blocks
 * and that queue; they propose, the meta component chooses one proposal,
 * and the round applies it here. A refusal answers the requester with the
 * reason. A grant takes the blocks, and is carried out by the runtime that
 * is to run the session: with a system controller attached, dsched directs
 * it to instantiate the session (PMIx_Session_control), and answers the
 * requester - with the grant, node by node - only once the controller has.
 * The answer informs the requester; it is not what makes the session.
 * Without a controller there is no runtime to direct, and the answer is
 * all there is. A round that decided anything runs another, since the next
 * request may now be decided too. Only one round runs at a time, so a
 * proposal is always made from the state it is applied to.
 *
 * Everything here runs on dsched_globals.evbase.
 */

#include "dsched_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_printf.h"

#include "src/mca/dsched/base/base.h"
#include "src/runtime/dsched_blocks.h"
#include "src/tools/dsched/dsched.h"

static void reply_release(void *cbdata)
{
    pmix_data_array_t *d = (pmix_data_array_t *) cbdata;

    PMIx_Data_array_destruct(d);
    free(d);
}

/* Answer a request, with the info list ilist if one is given (it is
 * consumed), and make sure it is never answered again: PMIx releases
 * its tracker, and the directives with it, once the answer is made. */
void dsched_reply(dsched_req_t *req, pmix_status_t status, void *ilist)
{
    pmix_data_array_t *d = NULL;
    pmix_status_t rc;

    if (NULL == req->cbfunc) {
        if (NULL != ilist) {
            PMIx_Info_list_release(ilist);
        }
        return;
    }
    if (NULL != ilist) {
        d = (pmix_data_array_t *) calloc(1, sizeof(pmix_data_array_t));
        if (NULL == d) {
            status = PMIX_ERR_NOMEM;
        } else if (PMIX_SUCCESS != (rc = PMIx_Info_list_convert(ilist, d))) {
            free(d);
            d = NULL;
            status = rc;
        }
        PMIx_Info_list_release(ilist);
    }
    if (NULL != d) {
        req->cbfunc(status, (pmix_info_t *) d->array, d->size, req->cbdata, reply_release, d);
    } else {
        req->cbfunc(status, NULL, 0, req->cbdata, NULL, NULL);
    }
    req->cbfunc = NULL;
    req->cbdata = NULL;
    req->data = NULL;
    req->ndata = 0;
}

/* Answer the requests that repeat req as req was answered: with the grant
 * of session, or with status */
static void answer_followers(dsched_req_t *req, pmix_status_t status, dsched_session_t *session)
{
    dsched_req_item_t *item;

    while (NULL != (item = (dsched_req_item_t *) pmix_list_remove_first(&req->followers))) {
        if (NULL != session) {
            dsched_reply(item->req, PMIX_SUCCESS, dsched_grant_info(session, item->req));
        } else {
            dsched_reply(item->req, status, NULL);
        }
        PMIX_RELEASE(item);
    }
}

/* take a request off the queue, dropping the queue's reference */
static void dequeue(dsched_req_t *req)
{
    if (req->pending) {
        pmix_list_remove_item(&dsched_globals.pending, &req->super);
        req->pending = false;
        PMIX_RELEASE(req);
    }
}

/* A new allocation id */
char *dsched_new_alloc_id(void)
{
    char *id = NULL;

    pmix_asprintf(&id, "%s.%u", dsched_globals.myid.nspace, dsched_globals.next_alloc_id++);
    return id;
}

/* A session is over: what it holds is free, and the blocks its users
 * defined in it go */
void dsched_end_session(dsched_session_t *session)
{
    dsched_blocks_drop_session(session->session_id);
    if (0 <= session->index) {
        pmix_pointer_array_set_item(&dsched_globals.sessions, session->index, NULL);
        session->index = -1;
        PMIX_RELEASE(session);
    }
}

/* Does a block take its whole node - so that, held, it holds the node? */
static bool takes_node(const dsched_block_t *b)
{
    return NULL == b->def || PMIX_DEVTYPE_NODE == b->def->units[0].type;
}

/* Hold a block for a session, or let it go */
static void hold(dsched_block_t *b, dsched_session_t *session)
{
    dsched_node_t *node = b->node;
    int n;

    for (n = 0; n < b->nunits; n++) {
        if (NULL == node->units[b->units[n]].session) {
            node->units[b->units[n]].session = session;
            node->nallocated++;
        }
    }
    if (takes_node(b)) {
        node->session = session;
    }
}

static void let_go(dsched_block_t *b, dsched_session_t *session)
{
    dsched_node_t *node = b->node;
    int n;

    for (n = 0; n < b->nunits; n++) {
        if (session == node->units[b->units[n]].session) {
            node->units[b->units[n]].session = NULL;
            node->nallocated--;
        }
    }
    if (session == node->session) {
        node->session = NULL;
    }
}

/* What a session was granted on one node, as a PMIX_NODE_INFO_ARRAY for
 * PMIX_ALLOC_NODE_RESOURCES: the node's name and - unless it holds the
 * whole node - the PUs and devices it holds there */
static pmix_status_t node_grant(dsched_session_t *session, dsched_node_t *node, void *list)
{
    hwloc_bitmap_t cpus;
    char **devs = NULL, *str = NULL;
    void *ni;
    pmix_data_array_t darray;
    pmix_status_t rc;
    int n;

    ni = PMIx_Info_list_start();
    rc = PMIx_Info_list_add(ni, PMIX_HOSTNAME, node->name, PMIX_STRING);
    if (session != node->session) {
        cpus = hwloc_bitmap_alloc();
        for (n = 0; NULL != cpus && n < node->nunits; n++) {
            if (session != node->units[n].session) {
                continue;
            }
            if (PMIX_DEVTYPE_CORE == node->units[n].type) {
                hwloc_bitmap_or(cpus, cpus, node->units[n].cpus);
            } else if (NULL != node->units[n].name) {
                PMIx_Argv_append_nosize(&devs, node->units[n].name);
            }
        }
        if (NULL != cpus && !hwloc_bitmap_iszero(cpus) &&
            0 <= hwloc_bitmap_list_asprintf(&str, cpus)) {
            rc = PMIx_Info_list_add(ni, PMIX_ALLOC_CPUSET, str, PMIX_STRING);
            free(str);
        }
        if (NULL != cpus) {
            hwloc_bitmap_free(cpus);
        }
        if (NULL != devs) {
            str = PMIx_Argv_join(devs, ',');
            rc = PMIx_Info_list_add(ni, PMIX_ALLOC_DEVICES, str, PMIX_STRING);
            free(str);
            PMIx_Argv_free(devs);
        }
    }
    rc = PMIx_Info_list_convert(ni, &darray);
    PMIx_Info_list_release(ni);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }
    rc = PMIx_Info_list_add(list, PMIX_NODE_INFO_ARRAY, &darray, PMIX_DATA_ARRAY);
    PMIX_DATA_ARRAY_DESTRUCT(&darray);
    return rc;
}

/* The answer that describes a grant: its ids, its nodes, and what it holds
 * on each. Built afresh each time it is asked for, so that a duplicate of
 * the request can be given the same answer */
void *dsched_grant_info(dsched_session_t *session, dsched_req_t *req)
{
    dsched_node_t *node;
    dsched_block_t *b;
    char **names = NULL, *list;
    void *ilist, *nodes;
    pmix_data_array_t darray;
    uint64_t nnodes = 0, ncpus = 0;
    pmix_status_t rc;
    int n;

    nodes = PMIx_Info_list_start();
    for (n = 0; n < session->nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&session->nodes, n);
        if (NULL == node) {
            continue;
        }
        PMIx_Argv_append_nosize(&names, node->name);
        ++nnodes;
        (void) node_grant(session, node, nodes);
    }
    for (n = 0; n < session->blocks.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&session->blocks, n);
        if (NULL != b) {
            ncpus += (uint64_t) b->ncpus;
        }
    }
    list = PMIx_Argv_join(names, ',');
    PMIx_Argv_free(names);

    ilist = PMIx_Info_list_start();
    PMIx_Info_list_add(ilist, PMIX_ALLOC_ID, session->alloc_refid, PMIX_STRING);
    PMIx_Info_list_add(ilist, PMIX_SESSION_ID, &session->session_id, PMIX_UINT32);
    PMIx_Info_list_add(ilist, PMIX_ALLOC_NODE_LIST, (NULL == list) ? "" : list, PMIX_STRING);
    PMIx_Info_list_add(ilist, PMIX_ALLOC_NUM_NODES, &nnodes, PMIX_UINT64);
    PMIx_Info_list_add(ilist, PMIX_ALLOC_NUM_CPUS, &ncpus, PMIX_UINT64);
    rc = PMIx_Info_list_convert(nodes, &darray);
    if (PMIX_SUCCESS == rc) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_NODE_RESOURCES, &darray, PMIX_DATA_ARRAY);
        PMIX_DATA_ARRAY_DESTRUCT(&darray);
    }
    PMIx_Info_list_release(nodes);
    if (NULL != session->user_refid) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_REQ_ID, session->user_refid, PMIX_STRING);
    }
#ifdef PMIX_ALLOC_UID
    /* whom the allocation is for, if the request said: a requester
     * acting for someone else checks that we agree */
    if (NULL != req && req->have_alloc_uid) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_UID, &req->alloc_uid, PMIX_UINT32);
    }
    if (NULL != req && req->have_alloc_gid) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_GID, &req->alloc_gid, PMIX_UINT32);
    }
#else
    DSCHED_HIDE_UNUSED_PARAMS(req);
#endif
    free(list);
    return ilist;
}

/* Directing the controller to instantiate a granted session */
typedef struct {
    pmix_object_t super;
    dsched_event_t ev;
    dsched_session_t *session;  // retained
    pmix_data_array_t dirs;     // the directives, kept until PMIx is done
    pmix_status_t status;
} dsched_inst_caddy_t;

static void icon(dsched_inst_caddy_t *p)
{
    p->session = NULL;
    PMIX_DATA_ARRAY_CONSTRUCT(&p->dirs, 0, PMIX_INFO);
    p->status = PMIX_ERROR;
}
static void ides(dsched_inst_caddy_t *p)
{
    if (NULL != p->session) {
        PMIX_RELEASE(p->session);
    }
    PMIX_DATA_ARRAY_DESTRUCT(&p->dirs);
}
static PMIX_CLASS_INSTANCE(dsched_inst_caddy_t, pmix_object_t, icon, ides);

/* Back on dsched_globals.evbase: the controller has taken the grant, and
 * the requester is told - or it has not, and the grant is undone */
static void instantiated(int sd, short args, void *cbdata)
{
    dsched_inst_caddy_t *cd = (dsched_inst_caddy_t *) cbdata;
    dsched_session_t *session = cd->session;
    dsched_req_t *req = session->answering;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    session->answering = NULL;
    if (PMIX_SUCCESS == cd->status) {
        session->on_rte = true;
        pmix_output_verbose(1, dsched_globals.output,
                            "%s %s instantiated as session %u by %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                            session->session_id,
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        if (NULL != req) {
            dsched_reply(req, PMIX_SUCCESS, dsched_grant_info(session, req));
            answer_followers(req, PMIX_SUCCESS, session);
        }
    } else {
        /* nothing was made of it, so it is ours again */
        pmix_output_verbose(1, dsched_globals.output,
                            "%s %s for %s was not instantiated by %s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                            PMIX_NAME_PRINT(&session->requestor),
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller),
                            PMIx_Error_string(cd->status));
        dsched_end_session(session);
        if (NULL != req) {
            dsched_reply(req, cd->status, NULL);
            answer_followers(req, cd->status, NULL);
        }
        dsched_schedule_requests();
    }
    if (NULL != req) {
        PMIX_RELEASE(req);
    }
    PMIX_RELEASE(cd);
}

/* On the PMIx progress thread: capture and shift */
static void instantiate_cb(pmix_status_t status, pmix_info_t *info, size_t ninfo, void *cbdata,
                           pmix_release_cbfunc_t release_fn, void *release_cbdata)
{
    dsched_inst_caddy_t *cd = (dsched_inst_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(info, ninfo);

    cd->status = status;
    if (NULL != release_fn) {
        release_fn(release_cbdata);
    }
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, instantiated);
}

/* Direct the controller to instantiate a session: on the nodes it was
 * granted, holding what it was granted on each, for the user it was
 * granted to, and named by our ids. The requester is named too, so that a
 * controller that passed the request on can finish it. */
static pmix_status_t instantiate(dsched_session_t *session, dsched_req_t *req)
{
    dsched_inst_caddy_t *cd;
    void *dirs, *res, *grant;
    pmix_data_array_t darray;
    pmix_info_t *info;
    pmix_proc_t requestor;
    uint32_t uid, gid;
    bool yes = true;
    size_t n;
    pmix_status_t rc;

    /* the grant's node list and per-node resources are the session's
     * resources */
    grant = dsched_grant_info(session, NULL);
    PMIX_DATA_ARRAY_CONSTRUCT(&darray, 0, PMIX_INFO);
    rc = PMIx_Info_list_convert(grant, &darray);
    PMIx_Info_list_release(grant);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }
    res = PMIx_Info_list_start();
    info = (pmix_info_t *) darray.array;
    for (n = 0; n < darray.size; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_ALLOC_NODE_LIST) ||
            PMIX_CHECK_KEY(&info[n], PMIX_ALLOC_NODE_RESOURCES)) {
            PMIx_Info_list_xfer(res, &info[n]);
        }
    }
    PMIX_DATA_ARRAY_DESTRUCT(&darray);

    dirs = PMIx_Info_list_start();
    PMIx_Info_list_add(dirs, PMIX_SESSION_INSTANTIATE, &yes, PMIX_BOOL);
    rc = PMIx_Info_list_convert(res, &darray);
    PMIx_Info_list_release(res);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(dirs);
        return rc;
    }
    PMIx_Info_list_add(dirs, PMIX_SESSION_RESOURCES, &darray, PMIX_DATA_ARRAY);
    PMIX_DATA_ARRAY_DESTRUCT(&darray);
    PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, session->alloc_refid, PMIX_STRING);
    if (NULL != session->user_refid) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_REQ_ID, session->user_refid, PMIX_STRING);
    }
    /* whom it belongs to: whom the request asked for, else the requester */
    uid = (req->have_alloc_uid) ? req->alloc_uid : session->uid;
    gid = (req->have_alloc_gid) ? req->alloc_gid : session->gid;
    PMIx_Info_list_add(dirs, PMIX_ALLOC_UID, &uid, PMIX_UINT32);
    PMIx_Info_list_add(dirs, PMIX_ALLOC_GID, &gid, PMIX_UINT32);
    PMIx_Load_procid(&requestor, session->requestor.nspace, session->requestor.rank);
    PMIx_Info_list_add(dirs, PMIX_REQUESTOR, &requestor, PMIX_PROC);

    cd = PMIX_NEW(dsched_inst_caddy_t);
    rc = PMIx_Info_list_convert(dirs, &cd->dirs);
    PMIx_Info_list_release(dirs);
    if (PMIX_SUCCESS != rc) {
        PMIX_RELEASE(cd);
        return rc;
    }
    PMIX_RETAIN(session);
    cd->session = session;
    rc = PMIx_Session_control(session->session_id, (pmix_info_t *) cd->dirs.array,
                              cd->dirs.size, instantiate_cb, cd);
    if (PMIX_SUCCESS != rc) {
        // PMIx will not call back
        PMIX_RELEASE(cd);
    }
    return rc;
}

/* Apply a grant: the request gets the proposal's blocks. Returns false,
 * changing nothing, if one of them is no longer free - which a round
 * run on the state it applies to cannot propose. */
static bool grant(dsched_req_t *req, dsched_alloc_t *alloc)
{
    dsched_session_t *session;
    dsched_block_t *b;
    dsched_node_t *node;
    char **names = NULL, *list;
    pmix_status_t rc;
    int n, m;
    bool have;

    for (n = 0; n < alloc->allocation.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&alloc->allocation, n);
        if (NULL != b && !dsched_block_free(b)) {
            pmix_output_verbose(2, dsched_globals.output,
                                "%s proposal for request %s names a held block of %s - not applied",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&req->requestor), b->node->name);
            return false;
        }
    }

    session = PMIX_NEW(dsched_session_t);
    session->session_id = dsched_globals.next_session_id++;
    if (UINT32_MAX == dsched_globals.next_session_id) {
        // UINT32_MAX means "no session" - never hand it out
        dsched_globals.next_session_id = 1;
    }
    if (NULL != req->grant_id) {
        // the id the requester was told when it chose not to wait
        session->alloc_refid = strdup(req->grant_id);
    } else {
        session->alloc_refid = dsched_new_alloc_id();
    }
    if (NULL != req->user_refid) {
        session->user_refid = strdup(req->user_refid);
    }
    PMIx_Load_procid(&session->requestor, req->requestor.nspace, req->requestor.rank);
    session->uid = req->uid;
    session->gid = req->gid;
    for (n = 0; n < alloc->allocation.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&alloc->allocation, n);
        if (NULL == b) {
            continue;
        }
        PMIX_RETAIN(b);
        pmix_pointer_array_add(&session->blocks, b);
        hold(b, session);
        node = b->node;
        for (m = 0, have = false; !have && m < session->nodes.size; m++) {
            have = (node == pmix_pointer_array_get_item(&session->nodes, m));
        }
        if (!have) {
            PMIX_RETAIN(node);
            pmix_pointer_array_add(&session->nodes, node);
            PMIx_Argv_append_nosize(&names, node->name);
        }
    }
    session->index = pmix_pointer_array_add(&dsched_globals.sessions, session);

    list = PMIx_Argv_join(names, ',');
    PMIx_Argv_free(names);
    pmix_output_verbose(1, dsched_globals.output,
                        "%s granted %s to %s: %s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        PMIX_NAME_PRINT(&req->requestor), (NULL == list) ? "" : list);
    free(list);

    if (dsched_globals.controller_connected) {
        /* the requester hears once the controller has made the session -
         * and its repeats with it */
        PMIX_RETAIN(req);
        session->answering = req;
        rc = instantiate(session, req);
        if (PMIX_SUCCESS != rc) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s could not direct %s to instantiate %s: %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&dsched_globals.syscontroller),
                                session->alloc_refid, PMIx_Error_string(rc));
            session->answering = NULL;
            dsched_end_session(session);
            dsched_reply(req, rc, NULL);
            answer_followers(req, rc, NULL);
            PMIX_RELEASE(req);
        }
    } else {
        dsched_reply(req, PMIX_SUCCESS, dsched_grant_info(session, req));
        answer_followers(req, PMIX_SUCCESS, session);
    }
    dequeue(req);
    return true;
}

/* the round is over - apply what it chose, and run another if that
 * may decide the next request */
static void round_done(dsched_meta_t *mt)
{
    dsched_alloc_t *alloc = mt->alloc;
    dsched_req_t *req;
    bool decided = false;

    dsched_globals.round_active = false;

    /* the request may have left the queue while the round ran - its
     * requester went away - and then there is nothing to apply */
    if (NULL != alloc && NULL != alloc->req && alloc->req->pending) {
        req = alloc->req;
        if (PMIX_SUCCESS == alloc->status) {
            decided = grant(req, alloc);
            if (!decided) {
                dsched_globals.round_again = true;
            }
        } else {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s refused a request from %s: %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&req->requestor),
                                PMIx_Error_string(alloc->status));
            dsched_reply(req, alloc->status, NULL);
            answer_followers(req, alloc->status, NULL);
            dequeue(req);
            decided = true;
        }
    }
    PMIX_RELEASE(mt);

    if (decided || dsched_globals.round_again) {
        dsched_globals.round_again = false;
        dsched_schedule_requests();
    }
}

/* Start a round, if there is anything to decide and no round running.
 * A round asked for while one runs is run after it. */
void dsched_schedule_requests(void)
{
    dsched_meta_t *mt;
    dsched_node_t *node;
    dsched_block_t *b;
    dsched_req_t *req;
    int n, m, cnt, *poolidx;

    if (dsched_globals.round_active) {
        dsched_globals.round_again = true;
        return;
    }
    if (0 == pmix_list_get_size(&dsched_globals.pending)) {
        return;
    }

    mt = PMIX_NEW(dsched_meta_t);
    mt->cbfunc = round_done;

    /* the pool, as the round sees it */
    cnt = 0;
    for (n = 0; n < dsched_globals.nodes.size; n++) {
        if (NULL != pmix_pointer_array_get_item(&dsched_globals.nodes, n)) {
            ++cnt;
        }
    }
    if (0 < cnt) {
        mt->pool = (dsched_node_snap_t *) calloc(cnt, sizeof(dsched_node_snap_t));
    }
    for (n = 0; NULL != mt->pool && n < dsched_globals.nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&dsched_globals.nodes, n);
        if (NULL == node) {
            continue;
        }
        PMIX_RETAIN(node);
        mt->pool[mt->npool].node = node;
        mt->pool[mt->npool].slots = node->slots;
        mt->pool[mt->npool].free = (NULL == node->session && 0 == node->nallocated);
        mt->npool++;
    }

    /* and its blocks - which were cut node by node in pool order, and so
     * are in that order already */
    cnt = 0;
    for (n = 0; n < dsched_globals.blocks.size; n++) {
        if (NULL != pmix_pointer_array_get_item(&dsched_globals.blocks, n)) {
            ++cnt;
        }
    }
    poolidx = (int *) calloc((size_t) (0 < dsched_globals.nodes.size ? dsched_globals.nodes.size : 1),
                             sizeof(int));
    if (0 < cnt && NULL != poolidx) {
        mt->blocks = (dsched_block_snap_t *) calloc(cnt, sizeof(dsched_block_snap_t));
        for (m = 0; m < mt->npool; m++) {
            if (0 <= mt->pool[m].node->index && mt->pool[m].node->index < dsched_globals.nodes.size) {
                poolidx[mt->pool[m].node->index] = m;
            }
        }
    }
    for (n = 0; NULL != mt->blocks && n < dsched_globals.blocks.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&dsched_globals.blocks, n);
        if (NULL == b || 0 > b->node->index || dsched_globals.nodes.size <= b->node->index) {
            continue;
        }
        PMIX_RETAIN(b);
        mt->blocks[mt->nblocks].block = b;
        mt->blocks[mt->nblocks].node = poolidx[b->node->index];
        mt->blocks[mt->nblocks].whole = (NULL == b->def);
        mt->blocks[mt->nblocks].mau = (NULL != b->def && NULL == b->def->scope &&
                                       0 == strcmp("mau", b->def->name));
        mt->blocks[mt->nblocks].free = dsched_block_free(b);
        mt->nblocks++;
    }
    free(poolidx);

    /* the pending requests, oldest first */
    cnt = (int) pmix_list_get_size(&dsched_globals.pending);
    mt->pending = (dsched_req_t **) calloc(cnt, sizeof(dsched_req_t *));
    if (NULL != mt->pending) {
        PMIX_LIST_FOREACH(req, &dsched_globals.pending, dsched_req_t) {
            PMIX_RETAIN(req);
            mt->pending[mt->npending++] = req;
        }
    }

    dsched_globals.round_active = true;
    dsched_sched_base_schedule(mt);
}

static bool name_matches(const dsched_node_t *node, const char *name)
{
    int m;

    if (0 == strcmp(node->name, name)) {
        return true;
    }
    for (m = 0; NULL != node->aliases && NULL != node->aliases[m]; m++) {
        if (0 == strcmp(node->aliases[m], name)) {
            return true;
        }
    }
    return false;
}

/* A session lets go of one of its nodes - the one at index n of its nodes
 * - and of everything it holds there */
static void drop_node(dsched_session_t *session, int n)
{
    dsched_node_t *node;
    dsched_block_t *b;
    int m;

    node = (dsched_node_t *) pmix_pointer_array_get_item(&session->nodes, n);
    if (NULL == node) {
        return;
    }
    pmix_output_verbose(2, dsched_globals.output,
                        "%s released %s from %s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), node->name,
                        session->alloc_refid);
    for (m = 0; m < session->blocks.size; m++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&session->blocks, m);
        if (NULL != b && node == b->node) {
            let_go(b, session);
            pmix_pointer_array_set_item(&session->blocks, m, NULL);
            PMIX_RELEASE(b);
        }
    }
    pmix_pointer_array_set_item(&session->nodes, n, NULL);
    PMIX_RELEASE(node);
}

/* The index of a session's node by one of its names, or -1 */
static int find_node(dsched_session_t *session, const char *given)
{
    dsched_node_t *node;
    const char *name;
    int n;

    name = dsched_check_host_is_local(given) ? dsched_globals.hostname : given;
    for (n = 0; n < session->nodes.size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(&session->nodes, n);
        if (NULL != node && name_matches(node, name)) {
            return n;
        }
    }
    return -1;
}

void dsched_session_returned(dsched_session_t *session, char **nodes)
{
    int m, n;

    for (m = 0; NULL != nodes && NULL != nodes[m]; m++) {
        n = find_node(session, nodes[m]);
        if (0 > n) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s %s returned from session %u is not one of its nodes",
                                PMIX_NAME_PRINT(&dsched_globals.myid), nodes[m],
                                session->session_id);
            continue;
        }
        drop_node(session, n);
    }
}

/* Directing the controller to terminate a session someone released
 * without going through it */
typedef struct {
    pmix_object_t super;
    dsched_event_t ev;
    dsched_req_t *req;          // retained, answered with the outcome
    pmix_info_t dir;
    pmix_status_t status;
} dsched_term_caddy_t;

static void tmcon(dsched_term_caddy_t *p)
{
    p->req = NULL;
    PMIX_INFO_CONSTRUCT(&p->dir);
    p->status = PMIX_ERROR;
}
static void tmdes(dsched_term_caddy_t *p)
{
    if (NULL != p->req) {
        PMIX_RELEASE(p->req);
    }
    PMIX_INFO_DESTRUCT(&p->dir);
}
static PMIX_CLASS_INSTANCE(dsched_term_caddy_t, pmix_object_t, tmcon, tmdes);

static void terminated(int sd, short args, void *cbdata)
{
    dsched_term_caddy_t *cd = (dsched_term_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);
    dsched_reply(cd->req, cd->status, NULL);
    PMIX_RELEASE(cd);
}

static void terminate_cb(pmix_status_t status, pmix_info_t *info, size_t ninfo, void *cbdata,
                         pmix_release_cbfunc_t release_fn, void *release_cbdata)
{
    dsched_term_caddy_t *cd = (dsched_term_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(info, ninfo);

    cd->status = status;
    if (NULL != release_fn) {
        release_fn(release_cbdata);
    }
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, terminated);
}

/* A session the controller runs is released whole. If the release came
 * through the controller, the controller acts on our answer; otherwise
 * it is directed to terminate the session. Either way the session's
 * blocks stay held until the controller reports it complete: only what
 * the runtime has given back is free. Answers req itself, and returns
 * PMIX_OPERATION_IN_PROGRESS when it will do so later. */
static pmix_status_t return_session(dsched_session_t *session, dsched_req_t *req)
{
    dsched_term_caddy_t *cd;
    bool yes = true;
    pmix_status_t rc;

    session->returning = true;
    if (PMIx_Check_procid(&req->client, &dsched_globals.syscontroller)) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s released %s - held until %s gives it back",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        return PMIX_SUCCESS;
    }
    cd = PMIX_NEW(dsched_term_caddy_t);
    PMIX_RETAIN(req);
    cd->req = req;
    PMIx_Info_load(&cd->dir, PMIX_SESSION_TERMINATE, &yes, PMIX_BOOL);
    rc = PMIx_Session_control(session->session_id, &cd->dir, 1, terminate_cb, cd);
    if (PMIX_SUCCESS != rc) {
        session->returning = false;
        PMIX_RELEASE(cd);
        return rc;
    }
    pmix_output_verbose(1, dsched_globals.output,
                        "%s released %s - directed %s to terminate it",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        PMIX_NAME_PRINT(&dsched_globals.syscontroller));
    return PMIX_OPERATION_IN_PROGRESS;
}

/* Release an allocation, or some of its nodes: the request names it by
 * PMIX_ALLOC_ID or PMIX_SESSION_ID, and names the nodes to release with
 * PMIX_ALLOC_NODE_LIST, else all of them. Only root and the user who
 * was granted the allocation may release it. A session the controller
 * runs is freed only when the controller gives it back, and then whole;
 * PMIX_OPERATION_IN_PROGRESS means the request will be answered later. */
pmix_status_t dsched_release_allocation(dsched_req_t *req)
{
    dsched_session_t *session = NULL, *s;
    int n, m, nleft;

    for (n = 0; NULL == session && n < dsched_globals.sessions.size; n++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, n);
        if (NULL == s) {
            continue;
        }
        if (NULL != req->alloc_refid) {
            if (0 == strcmp(s->alloc_refid, req->alloc_refid)) {
                session = s;
            }
        } else if (UINT32_MAX != req->sessionID && s->session_id == req->sessionID) {
            session = s;
        }
    }
    if (NULL == session) {
        return (NULL == req->alloc_refid && UINT32_MAX == req->sessionID) ? PMIX_ERR_BAD_PARAM
                                                                        : PMIX_ERR_NOT_FOUND;
    }
    if (!req->have_uid || (0 != req->uid && req->uid != session->uid)) {
        return PMIX_ERR_NO_PERMISSIONS;
    }
    if (NULL != session->answering) {
        // not instantiated yet - there is nothing to release
        return PMIX_ERR_NOT_FOUND;
    }
    if (session->returning) {
        // released already, and on its way back
        return PMIX_SUCCESS;
    }
    if (session->on_rte && NULL == req->nodes_wanted) {
        return return_session(session, req);
    }

    /* every node named must be in the allocation - check them all before
     * releasing any */
    for (m = 0; NULL != req->nodes_wanted && NULL != req->nodes_wanted[m]; m++) {
        if (0 > find_node(session, req->nodes_wanted[m])) {
            return PMIX_ERR_BAD_PARAM;
        }
    }

#if defined(PMIX_SESSION_RETURNED)
    /* Some of the nodes of a session the controller runs. They are free
     * once the controller reports them returned (PMIX_SESSION_RETURNED),
     * after it has acted on our answer. Nothing can yet direct it to
     * release part of a session, so a release made any other way is not
     * one it would hear of. */
    if (session->on_rte) {
        if (!PMIx_Check_procid(&req->client, &dsched_globals.syscontroller)) {
            return PMIX_ERR_NOT_SUPPORTED;
        }
        pmix_output_verbose(1, dsched_globals.output,
                            "%s released %d of the nodes of %s - held until %s gives them back",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            (int) PMIx_Argv_count(req->nodes_wanted), session->alloc_refid,
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        return PMIX_SUCCESS;
    }
#endif

    if (NULL == req->nodes_wanted) {
        for (n = 0; n < session->nodes.size; n++) {
            drop_node(session, n);
        }
    } else {
        for (m = 0; NULL != req->nodes_wanted[m]; m++) {
            n = find_node(session, req->nodes_wanted[m]);
            if (0 <= n) {
                drop_node(session, n);
            }
        }
    }
    nleft = 0;
    for (n = 0; n < session->nodes.size; n++) {
        if (NULL != pmix_pointer_array_get_item(&session->nodes, n)) {
            ++nleft;
        }
    }
    pmix_output_verbose(1, dsched_globals.output,
                        "%s released %s%s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        (0 < nleft) ? " in part" : "");
    if (0 == nleft) {
        dsched_end_session(session);
    }
    return PMIX_SUCCESS;
}

/* A requester has gone. Its requests that are still waiting for an
 * answer can no longer be given one, so they leave the queue - answered
 * all the same, which is what releases PMIx's hold on them. A request
 * that was not waiting stays: its requester was never going to hear.
 * What was granted stays granted until it is released. */
void dsched_drop_requests(const pmix_proc_t *requestor)
{
    dsched_req_t *req, *next, *heir;
    dsched_req_item_t *item;
    bool dropped = false;

    PMIX_LIST_FOREACH_SAFE(req, next, &dsched_globals.pending, dsched_req_t) {
        if (NULL != req->cbfunc && PMIx_Check_procid(&req->client, requestor)) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s dropped a request from departed %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(requestor));
            /* a request that repeats it - made over another connection -
             * still wants an answer, so it takes this one's place in the
             * queue, with any others behind it */
            item = (dsched_req_item_t *) pmix_list_remove_first(&req->followers);
            if (NULL != item) {
                heir = item->req;
                item->req = NULL;
                PMIX_RELEASE(item);
                pmix_list_join(&heir->followers, pmix_list_get_end(&heir->followers),
                               &req->followers);
                pmix_list_insert_pos(&dsched_globals.pending, &req->super, &heir->super);
                heir->pending = true;
            }
            dsched_reply(req, PMIX_ERR_LOST_CONNECTION, NULL);
            dequeue(req);
            dropped = true;
        }
    }
    if (dropped) {
        // the request that was holding up the queue may have gone
        dsched_schedule_requests();
    }
}
