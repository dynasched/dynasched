/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * Scheduling cycles, and what they grant.
 *
 * Allocation requests wait on dsched_globals.pending: extensions first,
 * then the rest, oldest first. A cycle is one pass through the cycle
 * machine (src/runtime/dsched_state.h): it is TRIGGERED by something the
 * selected scheduler asked to be woken for, the core builds its VIEW - a
 * snapshot of the pool, its resource blocks and that queue - the
 * scheduler's own states propose from it, and once it is PROPOSED the
 * core checks the proposal against the state as it is now and COMMITTED
 * applies it. A refusal answers the requester with the reason. A grant
 * takes the blocks, and is carried out by the runtime that is to run the
 * session: with a system controller attached, dsched directs it to
 * instantiate the session (PMIx_Session_control), and answers the
 * requester - with the grant, node by node - only once the controller
 * has. The answer informs the requester; it is not what makes the
 * session. Without a controller there is no runtime to direct, and the
 * answer is all there is. Once DONE, a cycle that decided anything runs
 * another, if the scheduler wants it, since the next request may now be
 * decided too. Only one cycle runs at a time.
 *
 * Requests and sessions move through their own machines as this happens,
 * so that every step can be observed and logged.
 *
 * Everything here runs on dsched_globals.evbase.
 */

#include "dsched_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_printf.h"

#include "src/mca/dsched/base/base.h"
#include "src/runtime/dsched_blocks.h"
#include "src/runtime/dsched_state.h"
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

/* A request is done with: its requester has had every answer it will get */
void dsched_req_finished(dsched_req_t *req)
{
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_ANSWERED);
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
        dsched_req_finished(item->req);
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

/* A session is over: what it holds is free, the blocks its users defined
 * in it go, and a request to extend it has nothing left to extend */
void dsched_end_session(dsched_session_t *session)
{
    dsched_req_t *req, *next;

    if (0 <= session->index) {
        DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_ENDED);
    }
    PMIX_LIST_FOREACH_SAFE(req, next, &dsched_globals.pending, dsched_req_t) {
        if (session != req->target) {
            continue;
        }
        pmix_output_verbose(1, dsched_globals.output,
                            "%s %s has ended - dropped a request from %s to extend it",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                            PMIX_NAME_PRINT(&req->requestor));
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_CANCELLED);
        dsched_reply(req, PMIX_ERR_NOT_FOUND, NULL);
        answer_followers(req, PMIX_ERR_NOT_FOUND, NULL);
        dsched_req_finished(req);
        dequeue(req);
    }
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

/* The answer that describes what a session was granted - all of it, or
 * one extension of it: its ids, the nodes, and what it holds on each. An
 * extension of time alone names no nodes. refid is the PMIX_ALLOC_REQ_ID
 * the request was made under, if any */
static void *grant_info_of(dsched_session_t *session, dsched_req_t *req,
                           pmix_pointer_array_t *nodelist, pmix_pointer_array_t *blocks,
                           const char *refid)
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
    for (n = 0; n < nodelist->size; n++) {
        node = (dsched_node_t *) pmix_pointer_array_get_item(nodelist, n);
        if (NULL == node) {
            continue;
        }
        PMIx_Argv_append_nosize(&names, node->name);
        ++nnodes;
        (void) node_grant(session, node, nodes);
    }
    for (n = 0; n < blocks->size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(blocks, n);
        if (NULL != b) {
            ncpus += (uint64_t) b->ncpus;
        }
    }
    list = PMIx_Argv_join(names, ',');
    PMIx_Argv_free(names);

    ilist = PMIx_Info_list_start();
    PMIx_Info_list_add(ilist, PMIX_ALLOC_ID, session->alloc_refid, PMIX_STRING);
    PMIx_Info_list_add(ilist, PMIX_SESSION_ID, &session->session_id, PMIX_UINT32);
    if (0 < nnodes || nodelist == &session->nodes) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_NODE_LIST, (NULL == list) ? "" : list, PMIX_STRING);
        PMIx_Info_list_add(ilist, PMIX_ALLOC_NUM_NODES, &nnodes, PMIX_UINT64);
        PMIx_Info_list_add(ilist, PMIX_ALLOC_NUM_CPUS, &ncpus, PMIX_UINT64);
        rc = PMIx_Info_list_convert(nodes, &darray);
        if (PMIX_SUCCESS == rc) {
            PMIx_Info_list_add(ilist, PMIX_ALLOC_NODE_RESOURCES, &darray, PMIX_DATA_ARRAY);
            PMIX_DATA_ARRAY_DESTRUCT(&darray);
        }
    }
    PMIx_Info_list_release(nodes);
    if (NULL != refid) {
        PMIx_Info_list_add(ilist, PMIX_ALLOC_REQ_ID, refid, PMIX_STRING);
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

/* The answer that describes a session's grant. Built afresh each time it
 * is asked for, so that a duplicate of the request can be given the same
 * answer */
void *dsched_grant_info(dsched_session_t *session, dsched_req_t *req)
{
    void *ilist;

    ilist = grant_info_of(session, req, &session->nodes, &session->blocks, session->user_refid);
    /* the job the request brought, as the controller named it */
    if (NULL != ilist && !PMIx_Nspace_invalid(session->job)) {
        PMIx_Info_list_add(ilist, PMIX_NSPACE, session->job, PMIX_STRING);
    }
    return ilist;
}

/* A granted session's time limit starts: the runtime counts it from when
 * it makes the session */
static void start_limit(dsched_session_t *session, const dsched_req_t *req)
{
    if (NULL == req || 0 > req->timelimit) {
        return;
    }
    session->ends = time(NULL) + (time_t) req->timelimit;
    pmix_output_verbose(2, dsched_globals.output,
                        "%s %s may run for %ld seconds",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        req->timelimit);
}

/* What a change of time does to a session's limit, as the runtime applies
 * it: PMIX_ALLOC_TIME_LIMIT sets it, from now; PMIX_ALLOC_TIME is added to
 * what it has left by an extension, and taken off it by a release (reduce) -
 * down to nothing, which ends the session. A session with no limit has no
 * end to move by adding or taking, and keeps none */
static void change_limit(dsched_session_t *session, const dsched_req_t *req, bool reduce)
{
    time_t now = time(NULL);

    if (NULL == req) {
        return;
    }
    if (0 <= req->timeset) {
        session->ends = now + (time_t) req->timeset;
    } else if (0 > req->timelimit || 0 == session->ends) {
        return;
    } else {
        if (session->ends < now) {
            session->ends = now;
        }
        if (!reduce) {
            session->ends += (time_t) req->timelimit;
        } else if ((long) (session->ends - now) > req->timelimit) {
            session->ends -= (time_t) req->timelimit;
        } else {
            session->ends = now;
        }
    }
    pmix_output_verbose(2, dsched_globals.output,
                        "%s %s may run for %ld more seconds",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        (long) (session->ends - now));
}

/* Directing the controller to instantiate a granted session */
typedef struct {
    pmix_object_t super;
    dsched_event_t ev;
    dsched_session_t *session;  // retained
    pmix_data_array_t dirs;     // the directives, kept until PMIx is done
    pmix_status_t status;
    pmix_nspace_t job;          // the job it launched there, if it was given one
} dsched_inst_caddy_t;

static void icon(dsched_inst_caddy_t *p)
{
    p->session = NULL;
    PMIX_DATA_ARRAY_CONSTRUCT(&p->dirs, 0, PMIX_INFO);
    p->status = PMIX_ERROR;
    PMIx_Load_nspace(p->job, NULL);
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
        PMIx_Load_nspace(session->job, cd->job);
        start_limit(session, req);
        pmix_output_verbose(1, dsched_globals.output,
                            "%s %s instantiated as session %u by %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                            session->session_id,
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_ACTIVE);
        if (NULL != req) {
            DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_APPLIED);
            dsched_reply(req, PMIX_SUCCESS, dsched_grant_info(session, req));
            answer_followers(req, PMIX_SUCCESS, session);
            dsched_req_finished(req);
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
            dsched_req_finished(req);
        }
        dsched_cycle_trigger(DSCHED_TRIGGER_FREED);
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
    size_t n;

    cd->status = status;
    /* the job the grant brought, if the controller launched one there */
    for (n = 0; PMIX_SUCCESS == status && NULL != info && n < ninfo; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_NSPACE) && PMIX_STRING == info[n].value.type &&
            NULL != info[n].value.data.string) {
            PMIx_Load_nspace(cd->job, info[n].value.data.string);
        }
    }
    if (NULL != release_fn) {
        release_fn(release_cbdata);
    }
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, instantiated);
}

/* Direct the controller to instantiate a session: on the nodes it was
 * granted, holding what it was granted on each, for the user it was
 * granted to, and named by our ids. The requester is named too, so that a
 * controller that passed the request on can finish it. A job the request
 * brought goes with it, for the controller to launch there: the session
 * then lasts as long as the job does. */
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
    /* how long it may run: the runtime enforces it */
    if (NULL != req->time) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, req->time, PMIX_STRING);
    }
    /* whom it belongs to: whom the request asked for, else the requester */
    uid = (req->have_alloc_uid) ? req->alloc_uid : session->uid;
    gid = (req->have_alloc_gid) ? req->alloc_gid : session->gid;
    PMIx_Info_list_add(dirs, PMIX_ALLOC_UID, &uid, PMIX_UINT32);
    PMIx_Info_list_add(dirs, PMIX_ALLOC_GID, &gid, PMIX_UINT32);
    PMIx_Load_procid(&requestor, session->requestor.nspace, session->requestor.rank);
    PMIx_Info_list_add(dirs, PMIX_REQUESTOR, &requestor, PMIX_PROC);
#if defined(PMIX_ALLOC_INHERITANCE)
    /* what becomes of its nodes when it ends, if the requester said: the
     * runtime needs it from the start, for a session that ends with its job
     * may end before the requester is answered */
    if (req->have_inherit) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_INHERITANCE, &req->inherit, PMIX_ALLOC_INHERIT);
    }
#endif
    /* the job to run in it, as the requester gave it */
    if (NULL != req->job_apps) {
        PMIx_Info_list_xfer(dirs, req->job_apps);
    }
    if (NULL != req->job_info) {
        PMIx_Info_list_xfer(dirs, req->job_info);
    }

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

/* Extending a session: what one extension adds, while the controller is
 * directed to apply it */
typedef struct {
    pmix_object_t super;
    dsched_event_t ev;
    dsched_session_t *session;  // retained
    dsched_req_t *req;          // retained, answered with the outcome
    pmix_pointer_array_t blocks; // the blocks it adds, each retained
    pmix_pointer_array_t nodes;  // the nodes they are on, each retained
    pmix_pointer_array_t fresh;  // those of them new to the session, retained
    // a reduction (PMIX_SESSION_REDUCE) rather than an extension, and the
    // nodes it releases, if any
    bool reduce;
    char **release;
    pmix_data_array_t dirs;     // the directives, kept until PMIx is done
    pmix_status_t status;
} dsched_ext_caddy_t;

static void init_array(pmix_pointer_array_t *a)
{
    PMIX_CONSTRUCT(a, pmix_pointer_array_t);
    pmix_pointer_array_init(a, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE, DSCHED_GLOBAL_ARRAY_MAX_SIZE,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
}
static void release_array(pmix_pointer_array_t *a)
{
    pmix_object_t *obj;
    int n;

    for (n = 0; n < a->size; n++) {
        obj = (pmix_object_t *) pmix_pointer_array_get_item(a, n);
        if (NULL != obj) {
            PMIX_RELEASE(obj);
        }
    }
    PMIX_DESTRUCT(a);
}
static bool has_items(pmix_pointer_array_t *a)
{
    int n;

    for (n = 0; n < a->size; n++) {
        if (NULL != pmix_pointer_array_get_item(a, n)) {
            return true;
        }
    }
    return false;
}
static void xcon(dsched_ext_caddy_t *p)
{
    p->session = NULL;
    p->req = NULL;
    init_array(&p->blocks);
    init_array(&p->nodes);
    init_array(&p->fresh);
    p->reduce = false;
    p->release = NULL;
    PMIX_DATA_ARRAY_CONSTRUCT(&p->dirs, 0, PMIX_INFO);
    p->status = PMIX_ERROR;
}
static void xdes(dsched_ext_caddy_t *p)
{
    if (NULL != p->session) {
        PMIX_RELEASE(p->session);
    }
    if (NULL != p->req) {
        PMIX_RELEASE(p->req);
    }
    release_array(&p->blocks);
    release_array(&p->nodes);
    release_array(&p->fresh);
    PMIx_Argv_free(p->release);
    PMIX_DATA_ARRAY_DESTRUCT(&p->dirs);
}
static PMIX_CLASS_INSTANCE(dsched_ext_caddy_t, pmix_object_t, xcon, xdes);

/* Take back what an extension added, which the controller did not apply */
static void undo_extension(dsched_ext_caddy_t *cd)
{
    dsched_session_t *session = cd->session;
    void *obj;
    int n, m;

    for (n = 0; n < cd->blocks.size; n++) {
        obj = pmix_pointer_array_get_item(&cd->blocks, n);
        if (NULL == obj) {
            continue;
        }
        let_go((dsched_block_t *) obj, session);
        for (m = 0; m < session->blocks.size; m++) {
            if (obj == pmix_pointer_array_get_item(&session->blocks, m)) {
                pmix_pointer_array_set_item(&session->blocks, m, NULL);
                PMIX_RELEASE(obj);
                break;
            }
        }
    }
    for (n = 0; n < cd->fresh.size; n++) {
        obj = pmix_pointer_array_get_item(&cd->fresh, n);
        if (NULL == obj) {
            continue;
        }
        for (m = 0; m < session->nodes.size; m++) {
            if (obj == pmix_pointer_array_get_item(&session->nodes, m)) {
                pmix_pointer_array_set_item(&session->nodes, m, NULL);
                PMIX_RELEASE(obj);
                break;
            }
        }
    }
}

/* Tell an extension's requester the outcome - and those repeating it */
static void answer_extension(dsched_ext_caddy_t *cd, pmix_status_t status)
{
    dsched_req_item_t *item;

    if (PMIX_SUCCESS == status) {
        DSCHED_ACTIVATE_REQ_STATE(cd->req, DSCHED_REQ_STATE_APPLIED);
        dsched_reply(cd->req, status,
                     grant_info_of(cd->session, cd->req, &cd->nodes, &cd->blocks,
                                   cd->req->user_refid));
    } else {
        dsched_reply(cd->req, status, NULL);
    }
    while (NULL != (item = (dsched_req_item_t *) pmix_list_remove_first(&cd->req->followers))) {
        dsched_reply(item->req, status, NULL);
        dsched_req_finished(item->req);
        PMIX_RELEASE(item);
    }
    dsched_req_finished(cd->req);
}

/* Back on dsched_globals.evbase: the controller has applied the extension,
 * and the requester is told - or it has not, and the extension is undone */
static void extended(int sd, short args, void *cbdata)
{
    dsched_ext_caddy_t *cd = (dsched_ext_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);
    if (0 <= cd->session->index && !cd->session->returning) {
        // the change is over, one way or the other
        DSCHED_ACTIVATE_SSN_STATE(cd->session, DSCHED_SSN_STATE_ACTIVE);
    }
    if (PMIX_SUCCESS == cd->status) {
        change_limit(cd->session, cd->req, cd->reduce);
        pmix_output_verbose(1, dsched_globals.output,
                            "%s session %u (%s) %s by %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), cd->session->session_id,
                            cd->session->alloc_refid, cd->reduce ? "reduced" : "extended",
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        answer_extension(cd, PMIX_SUCCESS);
    } else {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s session %u (%s) was not %s by %s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), cd->session->session_id,
                            cd->session->alloc_refid, cd->reduce ? "reduced" : "extended",
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller),
                            PMIx_Error_string(cd->status));
        undo_extension(cd);
        answer_extension(cd, cd->status);
        dsched_cycle_trigger(DSCHED_TRIGGER_FREED);
    }
    PMIX_RELEASE(cd);
}

/* On the PMIx progress thread: capture and shift */
static void extend_cb(pmix_status_t status, pmix_info_t *info, size_t ninfo, void *cbdata,
                      pmix_release_cbfunc_t release_fn, void *release_cbdata)
{
    dsched_ext_caddy_t *cd = (dsched_ext_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(info, ninfo);

    cd->status = status;
    if (NULL != release_fn) {
        release_fn(release_cbdata);
    }
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, extended);
}

/* Direct the controller to extend a session - with the nodes the extension
 * adds and what it holds on each, and the time it asked for - or to reduce
 * one, by the nodes it releases and the time. Consumes cd if it succeeds;
 * the caller keeps it otherwise */
static pmix_status_t direct_extension(dsched_ext_caddy_t *cd)
{
    dsched_session_t *session = cd->session;
    dsched_req_t *req = cd->req;
    void *dirs, *res, *grant;
    pmix_data_array_t darray;
    pmix_info_t *info;
    pmix_proc_t requestor;
    bool yes = true;
    size_t n;
    pmix_status_t rc;

    dirs = PMIx_Info_list_start();
#if defined(PMIX_SESSION_REDUCE)
    if (cd->reduce) {
        PMIx_Info_list_add(dirs, PMIX_SESSION_REDUCE, &yes, PMIX_BOOL);
        if (NULL != cd->release) {
            char *list = PMIx_Argv_join(cd->release, ',');

            res = PMIx_Info_list_start();
            PMIx_Info_list_add(res, PMIX_ALLOC_NODE_LIST, list, PMIX_STRING);
            free(list);
            rc = PMIx_Info_list_convert(res, &darray);
            PMIx_Info_list_release(res);
            if (PMIX_SUCCESS != rc) {
                PMIx_Info_list_release(dirs);
                return rc;
            }
            PMIx_Info_list_add(dirs, PMIX_SESSION_RESOURCES, &darray, PMIX_DATA_ARRAY);
            PMIX_DATA_ARRAY_DESTRUCT(&darray);
        }
    } else
#endif
    {
        PMIx_Info_list_add(dirs, PMIX_SESSION_EXTEND, &yes, PMIX_BOOL);
    }
    if (!cd->reduce && has_items(&cd->nodes)) {
        grant = grant_info_of(session, NULL, &cd->nodes, &cd->blocks, NULL);
        PMIX_DATA_ARRAY_CONSTRUCT(&darray, 0, PMIX_INFO);
        rc = PMIx_Info_list_convert(grant, &darray);
        PMIx_Info_list_release(grant);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(dirs);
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
        rc = PMIx_Info_list_convert(res, &darray);
        PMIx_Info_list_release(res);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(dirs);
            return rc;
        }
        PMIx_Info_list_add(dirs, PMIX_SESSION_RESOURCES, &darray, PMIX_DATA_ARRAY);
        PMIX_DATA_ARRAY_DESTRUCT(&darray);
    }
#if defined(PMIX_ALLOC_TIME_LIMIT)
    if (NULL != req->tlimit) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME_LIMIT, req->tlimit, PMIX_STRING);
    } else
#endif
    if (NULL != req->time) {
        PMIx_Info_list_add(dirs, PMIX_ALLOC_TIME, req->time, PMIX_STRING);
    }
    PMIx_Info_list_add(dirs, PMIX_ALLOC_ID, session->alloc_refid, PMIX_STRING);
    PMIx_Load_procid(&requestor, req->requestor.nspace, req->requestor.rank);
    PMIx_Info_list_add(dirs, PMIX_REQUESTOR, &requestor, PMIX_PROC);

    rc = PMIx_Info_list_convert(dirs, &cd->dirs);
    PMIx_Info_list_release(dirs);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }
    return PMIx_Session_control(session->session_id, (pmix_info_t *) cd->dirs.array,
                                cd->dirs.size, extend_cb, cd);
}

/* Apply an extension: on the controller if it runs the session, where it
 * is answered once the controller has applied it, else here and now. A
 * caddy describes it either way. Consumes cd */
static void apply_extension(dsched_ext_caddy_t *cd)
{
    pmix_status_t rc;

    if (dsched_globals.controller_connected && cd->session->on_rte) {
        rc = direct_extension(cd);
        if (PMIX_SUCCESS == rc) {
            DSCHED_ACTIVATE_SSN_STATE(cd->session, DSCHED_SSN_STATE_CHANGING);
            return;
        }
        pmix_output_verbose(1, dsched_globals.output,
                            "%s could not direct %s to %s %s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller),
                            cd->reduce ? "reduce" : "extend",
                            cd->session->alloc_refid, PMIx_Error_string(rc));
        undo_extension(cd);
        answer_extension(cd, rc);
        PMIX_RELEASE(cd);
        dsched_cycle_trigger(DSCHED_TRIGGER_FREED);
        return;
    }
    change_limit(cd->session, cd->req, cd->reduce);
    answer_extension(cd, PMIX_SUCCESS);
    PMIX_RELEASE(cd);
}

/* Apply an EXTEND the cycle granted: the proposal's blocks join the
 * session it names. If that session has ended, or is on its way out,
 * there is nothing to extend */
static bool grow(dsched_req_t *req, dsched_alloc_t *alloc)
{
    dsched_session_t *session = req->target;
    dsched_ext_caddy_t *cd;
    dsched_block_t *b;
    dsched_node_t *node;
    char **names = NULL, *list;
    int n, m;
    bool have;

    if (0 > session->index || session->returning) {
        dsched_reply(req, PMIX_ERR_NOT_FOUND, NULL);
        answer_followers(req, PMIX_ERR_NOT_FOUND, NULL);
        dsched_req_finished(req);
        dequeue(req);
        return true;
    }

    cd = PMIX_NEW(dsched_ext_caddy_t);
    PMIX_RETAIN(session);
    cd->session = session;
    PMIX_RETAIN(req);
    cd->req = req;
    for (n = 0; n < alloc->allocation.size; n++) {
        b = (dsched_block_t *) pmix_pointer_array_get_item(&alloc->allocation, n);
        if (NULL == b) {
            continue;
        }
        PMIX_RETAIN(b);
        pmix_pointer_array_add(&session->blocks, b);
        PMIX_RETAIN(b);
        pmix_pointer_array_add(&cd->blocks, b);
        node = b->node;
        for (m = 0, have = false; !have && m < cd->nodes.size; m++) {
            have = (node == pmix_pointer_array_get_item(&cd->nodes, m));
        }
        if (!have) {
            PMIX_RETAIN(node);
            pmix_pointer_array_add(&cd->nodes, node);
            PMIx_Argv_append_nosize(&names, node->name);
        }
        for (m = 0, have = false; !have && m < session->nodes.size; m++) {
            have = (node == pmix_pointer_array_get_item(&session->nodes, m));
        }
        if (!have) {
            PMIX_RETAIN(node);
            pmix_pointer_array_add(&session->nodes, node);
            PMIX_RETAIN(node);
            pmix_pointer_array_add(&cd->fresh, node);
        }
        hold(b, session);
    }
    list = PMIx_Argv_join(names, ',');
    PMIx_Argv_free(names);
    pmix_output_verbose(1, dsched_globals.output,
                        "%s extended %s for %s: %s",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid,
                        PMIX_NAME_PRINT(&req->requestor), (NULL == list) ? "" : list);
    free(list);

    apply_extension(cd);
    dequeue(req);
    return true;
}

/* The session a request names: by PMIX_ALLOC_ID, else by PMIX_SESSION_ID */
static dsched_session_t *named_session(const dsched_req_t *req)
{
    dsched_session_t *s;
    int n;

    for (n = 0; n < dsched_globals.sessions.size; n++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, n);
        if (NULL == s) {
            continue;
        }
        if (NULL != req->alloc_refid) {
            if (0 == strcmp(s->alloc_refid, req->alloc_refid)) {
                return s;
            }
        } else if (UINT32_MAX != req->sessionID && s->session_id == req->sessionID) {
            return s;
        }
    }
    return NULL;
}

/* Is req's requester root, or the user the session was granted to? */
static bool owns(const dsched_req_t *req, const dsched_session_t *session)
{
    return req->have_uid && (0 == req->uid || req->uid == session->uid);
}

void dsched_extend_request(dsched_req_t *req)
{
    dsched_session_t *session;
    dsched_ext_caddy_t *cd;
    dsched_req_t *first;
    pmix_status_t rc = PMIX_SUCCESS;
    bool resources;

    /* the allocation it names - or, naming none, the requester's own: the
     * session it runs in, which its controller says */
    session = named_session(req);
    if (NULL == req->alloc_refid && UINT32_MAX == req->sessionID) {
        rc = PMIX_ERR_BAD_PARAM;
    } else if (NULL == session || NULL != session->answering || session->returning) {
        rc = PMIX_ERR_NOT_FOUND;
    } else if (!owns(req, session)) {
        rc = PMIX_ERR_NO_PERMISSIONS;
    }
    resources = (0 < req->num_nodes || 0 < req->num_cpus || NULL != req->nodes_wanted ||
                 NULL != req->rbdef);
    if (PMIX_SUCCESS == rc && !resources && 0 > req->timelimit && 0 > req->timeset) {
        // an extension that extends nothing
        rc = PMIX_ERR_BAD_PARAM;
    }
    if (PMIX_SUCCESS != rc) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s refused a request from %s to extend %s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&req->requestor),
                            (NULL != req->alloc_refid) ? req->alloc_refid : "its session",
                            PMIx_Error_string(rc));
        req->status = rc;
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_REFUSED);
        return;
    }
    PMIX_RETAIN(session);
    req->target = session;

    if (req->notwaiting) {
        void *ack = PMIx_Info_list_start();

        PMIx_Info_list_add(ack, PMIX_ALLOC_ID, session->alloc_refid, PMIX_STRING);
        if (NULL != req->user_refid) {
            PMIx_Info_list_add(ack, PMIX_ALLOC_REQ_ID, req->user_refid, PMIX_STRING);
        }
        dsched_reply(req, PMIX_SUCCESS, ack);
    }

    if (!resources) {
        /* more time alone: nothing to schedule. Nothing sets a limit on how
         * much a session may have yet, so it is granted as asked */
        cd = PMIX_NEW(dsched_ext_caddy_t);
        PMIX_RETAIN(session);
        cd->session = session;
        cd->req = req;  // the caddy takes the reference we were created with
        apply_extension(cd);
        return;
    }

    /* A running session's growth comes before a new allocation: it waits
     * behind any earlier extension, and ahead of every NEW */
    PMIX_LIST_FOREACH(first, &dsched_globals.pending, dsched_req_t) {
        if (PMIX_ALLOC_EXTEND != first->directive) {
            break;
        }
    }
    if (&first->super == pmix_list_get_end(&dsched_globals.pending)) {
        pmix_list_append(&dsched_globals.pending, &req->super);
    } else {
        pmix_list_insert_pos(&dsched_globals.pending, &first->super, &req->super);
    }
    req->pending = true;
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_QUEUED);
}

/* Does a cancel name this pending request? By PMIX_ALLOC_ID: a NEW that
 * was told the id it will be granted under, or an EXTEND of the session
 * with that id. By PMIX_ALLOC_REQ_ID: a request of the same user's made
 * under it */
static bool cancel_names(const dsched_req_t *cancel, const dsched_req_t *p)
{
    if (PMIX_ALLOC_NEW != p->directive && PMIX_ALLOC_EXTEND != p->directive) {
        return false;
    }
    if (NULL != cancel->alloc_refid) {
        return (NULL != p->grant_id && 0 == strcmp(p->grant_id, cancel->alloc_refid)) ||
               (NULL != p->target && 0 == strcmp(p->target->alloc_refid, cancel->alloc_refid));
    }
    return NULL != p->user_refid && p->have_uid && p->uid == cancel->uid &&
           0 == strcmp(p->user_refid, cancel->user_refid);
}

pmix_status_t dsched_cancel_request(dsched_req_t *req, void **ilist)
{
    dsched_req_t *p, *next;
    dsched_session_t *s, *granted = NULL;
    int n, nmatch = 0;

    if (NULL == req->alloc_refid && NULL == req->user_refid) {
        return PMIX_ERR_BAD_PARAM;
    }
    if (!req->have_uid) {
        return PMIX_ERR_NO_PERMISSIONS;
    }
    PMIX_LIST_FOREACH(p, &dsched_globals.pending, dsched_req_t) {
        if (!cancel_names(req, p)) {
            continue;
        }
        // a request is its user's to cancel, or root's
        if (0 != req->uid && (!p->have_uid || p->uid != req->uid)) {
            return PMIX_ERR_NO_PERMISSIONS;
        }
        ++nmatch;
    }
    /* a req_id names one request: one the user made several under names
     * none of them - an allocation id cancels everything waiting under it */
    if (NULL == req->alloc_refid && 1 < nmatch) {
        return PMIX_ERR_BAD_PARAM;
    }
    if (0 < nmatch) {
        PMIX_LIST_FOREACH_SAFE(p, next, &dsched_globals.pending, dsched_req_t) {
            if (!cancel_names(req, p)) {
                continue;
            }
            pmix_output_verbose(1, dsched_globals.output,
                                "%s cancelled a request from %s, at the request of %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&p->requestor),
                                PMIX_NAME_PRINT(&req->requestor));
            DSCHED_ACTIVATE_REQ_STATE(p, DSCHED_REQ_STATE_CANCELLED);
            dsched_reply(p, PMIX_ERR_JOB_CANCELED, NULL);
            answer_followers(p, PMIX_ERR_JOB_CANCELED, NULL);
            dsched_req_finished(p);
            dequeue(p);
        }
        return PMIX_SUCCESS;
    }

    /* nothing waiting: granted already, perhaps - which is released, not
     * cancelled, and the answer says by what id */
    for (n = 0; n < dsched_globals.sessions.size; n++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, n);
        if (NULL == s) {
            continue;
        }
        if (NULL != req->alloc_refid) {
            if (0 != strcmp(s->alloc_refid, req->alloc_refid)) {
                continue;
            }
        } else if (NULL == s->user_refid || s->uid != req->uid ||
                   0 != strcmp(s->user_refid, req->user_refid)) {
            continue;
        }
        if (NULL != granted) {
            return PMIX_ERR_BAD_PARAM;
        }
        granted = s;
    }
    if (NULL == granted || !owns(req, granted)) {
        return PMIX_ERR_NOT_FOUND;
    }
    *ilist = PMIx_Info_list_start();
    PMIx_Info_list_add(*ilist, PMIX_ALLOC_ID, granted->alloc_refid, PMIX_STRING);
    return PMIX_ERR_EXISTS;
}

/* Apply a grant: the request gets the proposal's blocks. Returns false,
 * changing nothing, if one of them is no longer free - which a proposal
 * made from an up-to-date view cannot name. */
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
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_DECIDED);
    if (PMIX_ALLOC_EXTEND == req->directive) {
        return grow(req, alloc);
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
    DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_GRANTED);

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
            dsched_req_finished(req);
            PMIX_RELEASE(req);
        }
    } else {
        start_limit(session, req);
        DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_ACTIVE);
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_APPLIED);
        dsched_reply(req, PMIX_SUCCESS, dsched_grant_info(session, req));
        answer_followers(req, PMIX_SUCCESS, session);
        dsched_req_finished(req);
    }
    dequeue(req);
    return true;
}

/* Start a cycle for why, if the scheduler wants one for it (or force),
 * there is anything to decide, and no cycle is running - one wanted while
 * a cycle runs is started once it is done. */
static void start_cycle(uint32_t why, bool force)
{
    dsched_dsched_module_t *module;
    dsched_meta_t *mt;

    if (NULL == dsched_sched_globals.active) {
        return;
    }
    module = dsched_sched_globals.active->module;
    if (!force) {
        why &= module->triggers;
        if (0 == why) {
            return;
        }
    }
    if (dsched_globals.cycle_active) {
        dsched_globals.cycle_again |= why;
        return;
    }
    if (0 == pmix_list_get_size(&dsched_globals.pending)) {
        return;
    }
    mt = PMIX_NEW(dsched_meta_t);
    mt->id = dsched_globals.next_cycle_id++;
    if (0 == dsched_globals.next_cycle_id) {
        dsched_globals.next_cycle_id = 1;
    }
    mt->trigger = why;
    dsched_globals.cycle_active = true;
    DSCHED_ACTIVATE_CYCLE_STATE(mt, DSCHED_CYCLE_STATE_TRIGGERED);
    // the machine holds it from here
    PMIX_RELEASE(mt);
}

void dsched_cycle_trigger(uint32_t why)
{
    start_cycle(why, false);
}

/* REQUEST QUEUED: something new to decide */
static void req_queued(dsched_state_caddy_t *cd)
{
    DSCHED_HIDE_UNUSED_PARAMS(cd);
    dsched_cycle_trigger(DSCHED_TRIGGER_QUEUED);
}

/* CYCLE TRIGGERED: a cycle begins */
static void cycle_triggered(dsched_state_caddy_t *cd)
{
    DSCHED_ACTIVATE_CYCLE_STATE(cd->cycle, DSCHED_CYCLE_STATE_VIEW);
}

/* CYCLE VIEW: build what the scheduler reads - a snapshot of the pool, its
 * blocks and the queue - and hand the cycle to its first state */
static void cycle_view(dsched_state_caddy_t *cd)
{
    dsched_meta_t *mt = cd->cycle;
    dsched_node_t *node;
    dsched_block_t *b;
    dsched_req_t *req;
    int n, m, cnt, *poolidx;

    /* the pool, as the cycle sees it */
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

    DSCHED_ACTIVATE_CYCLE_STATE(mt, dsched_sched_globals.active->module->entry);
}

/* CYCLE PROPOSED: the scheduler has handed the cycle back */
static void cycle_proposed(dsched_state_caddy_t *cd)
{
    DSCHED_ACTIVATE_CYCLE_STATE(cd->cycle, DSCHED_CYCLE_STATE_COMMITTED);
}

/* CYCLE COMMITTED: check the proposal against the state as it is now, and
 * apply it */
static void cycle_committed(dsched_state_caddy_t *cd)
{
    dsched_meta_t *mt = cd->cycle;
    dsched_alloc_t *alloc = mt->alloc;
    dsched_req_t *req;

    /* the request may have left the queue while the scheduler ran - its
     * requester went away - and then there is nothing to apply */
    if (NULL != alloc && NULL != alloc->req && alloc->req->pending) {
        req = alloc->req;
        if (PMIX_SUCCESS == alloc->status) {
            if (grant(req, alloc)) {
                mt->decided = true;
            } else {
                mt->stale = true;
            }
        } else {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s refused a request from %s: %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&req->requestor),
                                PMIx_Error_string(alloc->status));
            DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_DECIDED);
            dsched_reply(req, alloc->status, NULL);
            answer_followers(req, alloc->status, NULL);
            dsched_req_finished(req);
            dequeue(req);
            mt->decided = true;
        }
    }
    DSCHED_ACTIVATE_CYCLE_STATE(mt, DSCHED_CYCLE_STATE_DONE);
}

/* CYCLE DONE: run another if the scheduler wants one for what this one
 * decided or for what happened while it ran - or if what it proposed no
 * longer applied */
static void cycle_done(dsched_state_caddy_t *cd)
{
    dsched_meta_t *mt = cd->cycle;
    uint32_t why = dsched_globals.cycle_again;

    dsched_globals.cycle_active = false;
    dsched_globals.cycle_again = 0;
    if (mt->decided) {
        why |= DSCHED_TRIGGER_DECIDED;
    }
    if (mt->stale) {
        start_cycle(why, true);
    } else if (0 != why) {
        start_cycle(why, false);
    }
}

/* Register the core's states. Called once, before a scheduler is
 * selected, so that none can replace them. */
pmix_status_t dsched_register_states(void)
{
    static const struct {
        dsched_machine_t machine;
        int state;
        const char *name;
        dsched_state_cbfunc_t cbfunc;
    } core[] = {
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, "RECEIVED", dsched_req_received},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_VALIDATED, "VALIDATED", dsched_req_validated},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_REFUSED, "REFUSED", dsched_req_refused},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_QUEUED, "QUEUED", req_queued},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_CANCELLED, "CANCELLED", dsched_state_mark},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_DECIDED, "DECIDED", dsched_state_mark},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_APPLIED, "APPLIED", dsched_state_mark},
        {DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_ANSWERED, "ANSWERED", dsched_state_mark},
        {DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_GRANTED, "GRANTED", dsched_state_mark},
        {DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_ACTIVE, "ACTIVE", dsched_state_mark},
        {DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_CHANGING, "CHANGING", dsched_state_mark},
        {DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_RETURNING, "RETURNING", dsched_state_mark},
        {DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_ENDED, "ENDED", dsched_state_mark},
        {DSCHED_MACHINE_CYCLE, DSCHED_CYCLE_STATE_TRIGGERED, "TRIGGERED", cycle_triggered},
        {DSCHED_MACHINE_CYCLE, DSCHED_CYCLE_STATE_VIEW, "VIEW", cycle_view},
        {DSCHED_MACHINE_CYCLE, DSCHED_CYCLE_STATE_PROPOSED, "PROPOSED", cycle_proposed},
        {DSCHED_MACHINE_CYCLE, DSCHED_CYCLE_STATE_COMMITTED, "COMMITTED", cycle_committed},
        {DSCHED_MACHINE_CYCLE, DSCHED_CYCLE_STATE_DONE, "DONE", cycle_done},
    };
    size_t n;
    pmix_status_t rc;

    for (n = 0; n < sizeof(core) / sizeof(core[0]); n++) {
        rc = dsched_state_add_core(core[n].machine, core[n].state, core[n].name, core[n].cbfunc,
                                   dsched_globals.evbase);
        if (PMIX_SUCCESS != rc) {
            return rc;
        }
    }
    return PMIX_SUCCESS;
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
    if (PMIX_SUCCESS == cd->status) {
        DSCHED_ACTIVATE_REQ_STATE(cd->req, DSCHED_REQ_STATE_APPLIED);
    }
    dsched_reply(cd->req, cd->status, NULL);
    dsched_req_finished(cd->req);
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
    DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_RETURNING);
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

static void release_nodes(dsched_session_t *session, char **names);
#if defined(PMIX_SESSION_REDUCE)
static pmix_status_t direct_reduction(dsched_session_t *session, dsched_req_t *req, char **names);
#endif

/* Is a release of some of a session's nodes one the controller running it
 * has not heard of - made other than through it - so that the controller
 * must be directed to carry it out? */
static bool needs_directing(dsched_session_t *session, dsched_req_t *req)
{
    return session->on_rte && !PMIx_Check_procid(&req->client, &dsched_globals.syscontroller);
}

/* May some of a session's nodes be released by req? Through the controller,
 * if it runs the session, which acts on our answer; any other way only if
 * the controller can be directed to release part of a session
 * (PMIX_SESSION_REDUCE) */
static pmix_status_t partial_release_permitted(dsched_session_t *session, dsched_req_t *req)
{
#if defined(PMIX_SESSION_RETURNED) && !defined(PMIX_SESSION_REDUCE)
    if (needs_directing(session, req)) {
        return PMIX_ERR_NOT_SUPPORTED;
    }
#else
    DSCHED_HIDE_UNUSED_PARAMS(session, req);
#endif
    return PMIX_SUCCESS;
}

/* A release of time: PMIX_ALLOC_TIME taken off the session's limit, or
 * PMIX_ALLOC_TIME_LIMIT set as it - and the nodes named with it, if any,
 * which must all be the session's. The controller running the session is
 * directed to apply it (PMIX_SESSION_REDUCE), and told of the nodes too if
 * the release did not come through it; with no controller, it is applied
 * here */
static pmix_status_t release_time(dsched_session_t *session, dsched_req_t *req)
{
    int m;

    for (m = 0; NULL != req->nodes_wanted && NULL != req->nodes_wanted[m]; m++) {
        if (0 > find_node(session, req->nodes_wanted[m])) {
            return PMIX_ERR_BAD_PARAM;
        }
    }
#if defined(PMIX_SESSION_REDUCE)
    if (dsched_globals.controller_connected && session->on_rte) {
        if (NULL != req->nodes_wanted && !needs_directing(session, req)) {
            /* the controller acts on our answer for the nodes */
            release_nodes(session, req->nodes_wanted);
            return direct_reduction(session, req, NULL);
        }
        return direct_reduction(session, req, req->nodes_wanted);
    }
#else
    if (session->on_rte) {
        // nothing can direct the controller to take time from a session
        return PMIX_ERR_NOT_SUPPORTED;
    }
#endif
    change_limit(session, req, true);
    if (NULL != req->nodes_wanted) {
        release_nodes(session, req->nodes_wanted);
    }
    return PMIX_SUCCESS;
}

#if defined(PMIX_SESSION_REDUCE)
/* Direct the controller to reduce a session it runs: by time, the nodes
 * named, or both. The nodes stay held until the controller reports them
 * returned. Answers req once the controller has applied it */
static pmix_status_t direct_reduction(dsched_session_t *session, dsched_req_t *req, char **names)
{
    dsched_ext_caddy_t *cd;
    pmix_status_t rc;
    int m;

    cd = PMIX_NEW(dsched_ext_caddy_t);
    cd->reduce = true;
    PMIX_RETAIN(session);
    cd->session = session;
    PMIX_RETAIN(req);
    cd->req = req;
    for (m = 0; NULL != names && NULL != names[m]; m++) {
        PMIx_Argv_append_nosize(&cd->release, names[m]);
    }
    rc = direct_extension(cd);
    if (PMIX_SUCCESS != rc) {
        PMIX_RELEASE(cd);
        return rc;
    }
    if (NULL != names) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s directed %s to release %d of the nodes of %s - held until it "
                            "gives them back",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&dsched_globals.syscontroller),
                            (int) PMIx_Argv_count(names), session->alloc_refid);
    }
    return PMIX_OPERATION_IN_PROGRESS;
}
#endif

/* Release the named nodes of a session, which the caller has checked are
 * its nodes and may be released. A session the controller runs gives them
 * back when the controller reports them returned (PMIX_SESSION_RETURNED),
 * after it has acted on our answer; any other is freed now */
static void release_nodes(dsched_session_t *session, char **names)
{
    int n, m, nleft;

#if defined(PMIX_SESSION_RETURNED)
    if (session->on_rte) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s released %d of the nodes of %s - held until %s gives them back",
                            PMIX_NAME_PRINT(&dsched_globals.myid), (int) PMIx_Argv_count(names),
                            session->alloc_refid, PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        return;
    }
#endif
    for (m = 0; NULL != names[m]; m++) {
        n = find_node(session, names[m]);
        if (0 <= n) {
            drop_node(session, n);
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
}

/* A release that names nodes and no allocation: each node is released from
 * the session holding it. Every node must be in one of our sessions, and
 * each of those must be the requester's to release - or nothing is */
static pmix_status_t release_by_name(dsched_req_t *req)
{
    pmix_pointer_array_t held;  // the sessions named, in step with...
    char ***names = NULL;       // ...the names of theirs to release
    dsched_session_t *s;
    pmix_status_t rc = PMIX_SUCCESS;
    int m, n, k, nheld = 0, cap;
    bool found;

    cap = dsched_globals.sessions.size;
    PMIX_CONSTRUCT(&held, pmix_pointer_array_t);
    pmix_pointer_array_init(&held, DSCHED_GLOBAL_ARRAY_BLOCK_SIZE, DSCHED_GLOBAL_ARRAY_MAX_SIZE,
                            DSCHED_GLOBAL_ARRAY_BLOCK_SIZE);
    if (0 < cap) {
        names = (char ***) calloc((size_t) cap, sizeof(char **));
        if (NULL == names) {
            PMIX_DESTRUCT(&held);
            return PMIX_ERR_NOMEM;
        }
    }

    for (m = 0; PMIX_SUCCESS == rc && NULL != req->nodes_wanted[m]; m++) {
        found = false;
        for (n = 0; n < cap; n++) {
            s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, n);
            if (NULL == s || 0 > find_node(s, req->nodes_wanted[m])) {
                continue;
            }
            found = true;
            for (k = 0; k < nheld && s != pmix_pointer_array_get_item(&held, k); k++) {
            }
            if (k == nheld) {
                pmix_pointer_array_set_item(&held, k, s);
                ++nheld;
            }
            PMIx_Argv_append_nosize(&names[k], req->nodes_wanted[m]);
        }
        if (!found) {
            // not a node any allocation of ours holds
            rc = PMIX_ERR_BAD_PARAM;
        }
    }
    for (k = 0; PMIX_SUCCESS == rc && k < nheld; k++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&held, k);
        if (!owns(req, s)) {
            rc = PMIX_ERR_NO_PERMISSIONS;
        } else if (NULL != s->answering) {
            // not instantiated yet - there is nothing to release
            rc = PMIX_ERR_NOT_FOUND;
        } else if (!s->returning) {
            rc = partial_release_permitted(s, req);
            /* the controller is directed one session at a time, and the
             * request answered once: a release around it is taken from
             * one session only */
            if (PMIX_SUCCESS == rc && needs_directing(s, req) && 1 < nheld) {
                rc = PMIX_ERR_NOT_SUPPORTED;
            }
        }
    }
    for (k = 0; PMIX_SUCCESS == rc && k < nheld; k++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&held, k);
        if (s->returning) {
            // one on its way back already is coming back whole
            continue;
        }
#if defined(PMIX_SESSION_REDUCE)
        if (needs_directing(s, req)) {
            rc = direct_reduction(s, req, names[k]);
            continue;
        }
#endif
        release_nodes(s, names[k]);
    }
    for (k = 0; k < nheld; k++) {
        PMIx_Argv_free(names[k]);
    }
    free(names);
    PMIX_DESTRUCT(&held);
    return rc;
}

/* Release an allocation, or some of its nodes: the request names it by
 * PMIX_ALLOC_ID or PMIX_SESSION_ID, and names the nodes to release with
 * PMIX_ALLOC_NODE_LIST, else all of them - or names only the nodes, which
 * are released from whichever allocations hold them. Only root and the
 * user who was granted an allocation may release it. A session the
 * controller runs is freed only when the controller gives it back;
 * PMIX_OPERATION_IN_PROGRESS means the request will be answered later. */
pmix_status_t dsched_release_allocation(dsched_req_t *req)
{
    dsched_session_t *session;
    pmix_status_t rc;
    int m;

    if (NULL == req->alloc_refid && UINT32_MAX == req->sessionID) {
        if (NULL == req->nodes_wanted || 0 <= req->timelimit || 0 <= req->timeset) {
            // time belongs to an allocation, and nothing names one
            return PMIX_ERR_BAD_PARAM;
        }
        return release_by_name(req);
    }
    session = named_session(req);
    if (NULL == session) {
        return PMIX_ERR_NOT_FOUND;
    }
    if (!owns(req, session)) {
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
    if (0 <= req->timelimit || 0 <= req->timeset) {
        // time, and the nodes named with it, but never the whole allocation
        return release_time(session, req);
    }
    if (session->on_rte && NULL == req->nodes_wanted) {
        return return_session(session, req);
    }
    if (NULL == req->nodes_wanted) {
        // all of a session nobody runs for us
        for (m = 0; m < session->nodes.size; m++) {
            drop_node(session, m);
        }
        pmix_output_verbose(1, dsched_globals.output, "%s released %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->alloc_refid);
        dsched_end_session(session);
        return PMIX_SUCCESS;
    }

    /* every node named must be in the allocation - check them all before
     * releasing any */
    for (m = 0; NULL != req->nodes_wanted[m]; m++) {
        if (0 > find_node(session, req->nodes_wanted[m])) {
            return PMIX_ERR_BAD_PARAM;
        }
    }
    rc = partial_release_permitted(session, req);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }
#if defined(PMIX_SESSION_REDUCE)
    if (needs_directing(session, req)) {
        return direct_reduction(session, req, req->nodes_wanted);
    }
#endif
    release_nodes(session, req->nodes_wanted);
    return rc;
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
                DSCHED_ACTIVATE_REQ_STATE(heir, DSCHED_REQ_STATE_QUEUED);
            }
            DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_CANCELLED);
            dsched_reply(req, PMIX_ERR_LOST_CONNECTION, NULL);
            dsched_req_finished(req);
            dequeue(req);
            dropped = true;
        }
    }
    if (dropped) {
        // the request that was holding up the queue may have gone
        dsched_cycle_trigger(DSCHED_TRIGGER_LEFT);
    }
}
