/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#include "dsched_config.h"

#include <stdlib.h>
#include <string.h>

#include "src/class/pmix_list.h"
#include "src/util/pmix_output.h"

#include "src/runtime/dsched_state.h"

/* One registered state */
typedef struct dsched_state_s {
    pmix_list_item_t super;
    int state;
    char *name;
    dsched_state_cbfunc_t cbfunc;
    dsched_event_base_t *evbase;
    // dsched_state_observer_t, in the order they were added
    pmix_list_t observers;
} dsched_state_t;

static void stcon(dsched_state_t *p)
{
    p->name = NULL;
    p->cbfunc = NULL;
    p->evbase = NULL;
    PMIX_CONSTRUCT(&p->observers, pmix_list_t);
}
static void stdes(dsched_state_t *p)
{
    free(p->name);
    PMIX_LIST_DESTRUCT(&p->observers);
}
static PMIX_CLASS_INSTANCE(dsched_state_t, pmix_list_item_t, stcon, stdes);

typedef struct {
    pmix_list_item_t super;
    dsched_state_cbfunc_t cbfunc;
} dsched_state_observer_t;
static PMIX_CLASS_INSTANCE(dsched_state_observer_t, pmix_list_item_t, NULL, NULL);

static void sccon(dsched_state_caddy_t *p)
{
    memset(&p->ev, 0, sizeof(p->ev));
    p->machine = DSCHED_MACHINE_REQUEST;
    p->state = 0;
    p->when = 0;
    p->req = NULL;
    p->session = NULL;
    p->cycle = NULL;
    p->entry = NULL;
}
static void scdes(dsched_state_caddy_t *p)
{
    if (NULL != p->req) {
        PMIX_RELEASE(p->req);
    }
    if (NULL != p->session) {
        PMIX_RELEASE(p->session);
    }
    if (NULL != p->cycle) {
        PMIX_RELEASE(p->cycle);
    }
}
PMIX_CLASS_INSTANCE(dsched_state_caddy_t, pmix_object_t, sccon, scdes);

static pmix_list_t machines[DSCHED_MACHINE_COUNT];
static bool initialized = false;
static const char *machine_names[DSCHED_MACHINE_COUNT] = {"REQUEST", "SESSION", "CYCLE"};

void dsched_state_init(void)
{
    int m;

    if (initialized) {
        return;
    }
    for (m = 0; m < DSCHED_MACHINE_COUNT; m++) {
        PMIX_CONSTRUCT(&machines[m], pmix_list_t);
    }
    if (0 < dsched_globals.state_verbose && 0 > dsched_globals.state_output) {
        dsched_globals.state_output = pmix_output_open(NULL);
        pmix_output_set_verbosity(dsched_globals.state_output, dsched_globals.state_verbose);
    }
    initialized = true;
}

void dsched_state_finalize(void)
{
    int m;

    if (!initialized) {
        return;
    }
    for (m = 0; m < DSCHED_MACHINE_COUNT; m++) {
        PMIX_LIST_DESTRUCT(&machines[m]);
    }
    initialized = false;
}

static dsched_state_t *lookup(dsched_machine_t machine, int state)
{
    dsched_state_t *s;

    if (!initialized || 0 > (int) machine || DSCHED_MACHINE_COUNT <= machine) {
        return NULL;
    }
    PMIX_LIST_FOREACH (s, &machines[machine], dsched_state_t) {
        if (s->state == state) {
            return s;
        }
    }
    return NULL;
}

static pmix_status_t add(dsched_machine_t machine, int state, const char *name,
                         dsched_state_cbfunc_t cbfunc, dsched_event_base_t *evbase)
{
    dsched_state_t *s;

    if (!initialized || 0 > (int) machine || DSCHED_MACHINE_COUNT <= machine ||
        NULL == cbfunc || NULL == evbase) {
        return PMIX_ERR_BAD_PARAM;
    }
    if (NULL != lookup(machine, state)) {
        return PMIX_ERR_EXISTS;
    }
    s = PMIX_NEW(dsched_state_t);
    s->state = state;
    s->name = strdup((NULL == name) ? "UNNAMED" : name);
    s->cbfunc = cbfunc;
    s->evbase = evbase;
    pmix_list_append(&machines[machine], &s->super);
    return PMIX_SUCCESS;
}

pmix_status_t dsched_state_add_core(dsched_machine_t machine, int state, const char *name,
                                    dsched_state_cbfunc_t cbfunc, dsched_event_base_t *evbase)
{
    if (0 >= state || DSCHED_STATE_COMPONENT_MIN <= state) {
        return PMIX_ERR_BAD_PARAM;
    }
    return add(machine, state, name, cbfunc, evbase);
}

pmix_status_t dsched_state_add(dsched_machine_t machine, int state, const char *name,
                               dsched_state_cbfunc_t cbfunc, dsched_event_base_t *evbase)
{
    if (DSCHED_STATE_COMPONENT_MIN > state) {
        return PMIX_ERR_BAD_PARAM;
    }
    return add(machine, state, name, cbfunc, evbase);
}

pmix_status_t dsched_state_observe(dsched_machine_t machine, int state,
                                   dsched_state_cbfunc_t observer)
{
    dsched_state_t *s = lookup(machine, state);
    dsched_state_observer_t *o;

    if (NULL == s) {
        return PMIX_ERR_NOT_FOUND;
    }
    if (NULL == observer) {
        return PMIX_ERR_BAD_PARAM;
    }
    o = PMIX_NEW(dsched_state_observer_t);
    o->cbfunc = observer;
    pmix_list_append(&s->observers, &o->super);
    return PMIX_SUCCESS;
}

bool dsched_state_registered(dsched_machine_t machine, int state)
{
    return (NULL != lookup(machine, state));
}

const char *dsched_state_name(dsched_machine_t machine, int state)
{
    dsched_state_t *s = lookup(machine, state);

    return (NULL == s) ? "UNKNOWN" : s->name;
}

void dsched_state_mark(dsched_state_caddy_t *cd)
{
    DSCHED_HIDE_UNUSED_PARAMS(cd);
}

/* the object, as the log names it */
static void describe(dsched_machine_t machine, void *obj, char *buf, size_t len)
{
    dsched_req_t *req;
    dsched_session_t *session;
    dsched_meta_t *cycle;

    switch (machine) {
    case DSCHED_MACHINE_REQUEST:
        req = (dsched_req_t *) obj;
        snprintf(buf, len, "%s from %s%s%s", PMIx_Alloc_directive_string(req->directive),
                 PMIX_NAME_PRINT(&req->requestor), (NULL == req->user_refid) ? "" : " ",
                 (NULL == req->user_refid) ? "" : req->user_refid);
        break;
    case DSCHED_MACHINE_SESSION:
        session = (dsched_session_t *) obj;
        snprintf(buf, len, "%u (%s)", session->session_id,
                 (NULL == session->alloc_refid) ? "" : session->alloc_refid);
        break;
    default:
        cycle = (dsched_meta_t *) obj;
        snprintf(buf, len, "%u", cycle->id);
        break;
    }
}

/* Run a state's handler, then its observers, on its event base */
static void dispatch(int sd, short args, void *cbdata)
{
    dsched_state_caddy_t *cd = (dsched_state_caddy_t *) cbdata;
    dsched_state_observer_t *o;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    switch (cd->machine) {
    case DSCHED_MACHINE_REQUEST:
        cd->req->state = cd->state;
        break;
    case DSCHED_MACHINE_SESSION:
        cd->session->state = cd->state;
        break;
    default:
        cd->cycle->state = cd->state;
        break;
    }
    cd->entry->cbfunc(cd);
    PMIX_LIST_FOREACH (o, &cd->entry->observers, dsched_state_observer_t) {
        o->cbfunc(cd);
    }
    PMIX_RELEASE(cd);
}

void dsched_state_activate(dsched_machine_t machine, void *obj, int state)
{
    dsched_state_t *s = lookup(machine, state);
    dsched_state_caddy_t *cd;
    char what[PMIX_MAX_NSLEN + 128];

    if (NULL == obj) {
        pmix_output(0, "%s activating %s state %d with no object",
                    PMIX_NAME_PRINT(&dsched_globals.myid),
                    (0 <= (int) machine && DSCHED_MACHINE_COUNT > machine) ? machine_names[machine]
                                                                           : "UNKNOWN",
                    state);
        return;
    }
    if (NULL == s) {
        pmix_output(0, "%s %s state %d has no handler - not entered",
                    PMIX_NAME_PRINT(&dsched_globals.myid),
                    (0 <= (int) machine && DSCHED_MACHINE_COUNT > machine) ? machine_names[machine]
                                                                           : "UNKNOWN",
                    state);
        return;
    }

    cd = PMIX_NEW(dsched_state_caddy_t);
    cd->machine = machine;
    cd->state = state;
    cd->entry = s;
    time(&cd->when);
    switch (machine) {
    case DSCHED_MACHINE_REQUEST:
        cd->req = (dsched_req_t *) obj;
        PMIX_RETAIN(cd->req);
        break;
    case DSCHED_MACHINE_SESSION:
        cd->session = (dsched_session_t *) obj;
        PMIX_RETAIN(cd->session);
        break;
    default:
        cd->cycle = (dsched_meta_t *) obj;
        PMIX_RETAIN(cd->cycle);
        break;
    }

    if (0 <= dsched_globals.state_output) {
        describe(machine, obj, what, sizeof(what));
        pmix_output_verbose(1, dsched_globals.state_output,
                            "%s STATE %s %s %s AT %ld",
                            PMIX_NAME_PRINT(&dsched_globals.myid), machine_names[machine],
                            what, s->name, (long) cd->when);
    }
    DSCHED_THREADSHIFT(cd, s->evbase, dispatch);
}
