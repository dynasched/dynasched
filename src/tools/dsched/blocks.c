/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * Users' resource blocks, and the queries about blocks.
 *
 * A user defines, extends, shrinks or deletes a block of its own with
 * PMIx_Resource_block(); a controller passes the call on to us, naming the
 * requester (PMIX_REQUESTOR) and the session it runs in (PMIX_SESSION_ID).
 * A block's name is unique within the session of whoever defined it, so the
 * definitions are kept by scope: that session, if it is one of ours, or -
 * for a requester in none - the requester's own namespace. A session, not
 * an allocation: a session outlives any one allocation operation on it, and
 * its blocks are wanted for every request made from it. A scope's
 * definitions go when its session ends. The site's blocks cannot be
 * redefined.
 *
 * Everything here runs on dsched_globals.evbase, but for the upcall, which
 * only captures its arguments and shifts.
 */

#include "dsched_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_output.h"

#include "src/runtime/dsched_blocks.h"
#include "src/tools/dsched/dsched.h"

typedef struct {
    pmix_object_t super;
    dsched_event_t ev;
    pmix_proc_t requestor;
    pmix_resource_block_directive_t directive;
    char *block;
    pmix_resource_unit_t *units;
    size_t nunits;
    const pmix_info_t *info;
    size_t ninfo;
    pmix_op_cbfunc_t cbfunc;
    void *cbdata;
} dsched_rb_caddy_t;

static void rbcon(dsched_rb_caddy_t *p)
{
    p->block = NULL;
    p->units = NULL;
    p->nunits = 0;
    p->info = NULL;
    p->ninfo = 0;
    p->cbfunc = NULL;
    p->cbdata = NULL;
}
static void rbdes(dsched_rb_caddy_t *p)
{
    free(p->block);
    if (NULL != p->units) {
        PMIx_Resource_unit_free(p->units, p->nunits);
    }
}
static PMIX_CLASS_INSTANCE(dsched_rb_caddy_t, pmix_object_t, rbcon, rbdes);

/* A scope's key: "s:" and the session's id, or "n:" and the namespace -
 * the prefix keeps a namespace from ever reading as a session */
void dsched_blocks_scope(uint32_t sessionID, const pmix_proc_t *requestor,
                         dsched_scope_t key)
{
    dsched_session_t *session;
    int k;

    for (k = 0; UINT32_MAX != sessionID && k < dsched_globals.sessions.size; k++) {
        session = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, k);
        if (NULL != session && sessionID == session->session_id) {
            snprintf(key, sizeof(dsched_scope_t), "s:%u", sessionID);
            return;
        }
    }
    snprintf(key, sizeof(dsched_scope_t), "n:%s", requestor->nspace);
}

/* The scope a requester's definitions belong to: the session a request
 * names, if it is one of ours, else the requester's namespace. *who is the
 * requester - the one a controller names, or else the caller */
static void scope_of(const pmix_proc_t *requestor, const pmix_info_t *info, size_t ninfo,
                     pmix_proc_t *who, dsched_scope_t key)
{
    uint32_t sessionID = UINT32_MAX;
    size_t n;

    PMIx_Load_procid(who, requestor->nspace, requestor->rank);
    for (n = 0; NULL != info && n < ninfo; n++) {
        if (PMIX_CHECK_KEY(&info[n], PMIX_REQUESTOR) && PMIX_PROC == info[n].value.type &&
            NULL != info[n].value.data.proc) {
            PMIx_Load_procid(who, info[n].value.data.proc->nspace, info[n].value.data.proc->rank);
        } else if (PMIX_CHECK_KEY(&info[n], PMIX_SESSION_ID) &&
                   PMIX_SUCCESS != PMIx_Value_get_number(&info[n].value, &sessionID,
                                                         PMIX_UINT32)) {
            sessionID = UINT32_MAX;
        }
    }
    dsched_blocks_scope(sessionID, who, key);
}

/* add (sign 1) or take away (sign -1) units of a definition */
static pmix_status_t adjust(dsched_blockdef_t *def, const pmix_resource_unit_t *units,
                            size_t nunits, int sign)
{
    pmix_resource_unit_t *nu;
    size_t n, m, k, nn;
    char *error = NULL;
    pmix_status_t rc;

    nu = PMIx_Resource_unit_create(def->nunits + nunits);
    if (NULL == nu) {
        return PMIX_ERR_NOMEM;
    }
    memcpy(nu, def->units, def->nunits * sizeof(pmix_resource_unit_t));
    nn = def->nunits;
    for (n = 0; n < nunits; n++) {
        for (m = 0; m < nn && nu[m].type != units[n].type; m++) {
        }
        if (0 < sign) {
            if (m == nn) {
                nu[nn++] = units[n];
            } else {
                nu[m].count += units[n].count;
            }
        } else if (m == nn || nu[m].count < units[n].count) {
            PMIx_Resource_unit_free(nu, def->nunits + nunits);
            return PMIX_ERR_BAD_PARAM;
        } else {
            nu[m].count -= units[n].count;
        }
    }
    /* a type taken away entirely is gone */
    for (m = 0, k = 0; m < nn; m++) {
        if (0 < nu[m].count) {
            nu[k++] = nu[m];
        }
    }
    rc = dsched_blockdef_check(nu, k, &error);
    free(error);
    if (PMIX_SUCCESS != rc) {
        PMIx_Resource_unit_free(nu, def->nunits + nunits);
        return rc;
    }
    PMIx_Resource_unit_free(def->units, def->nunits);
    def->units = nu;
    def->nunits = k;
    return PMIX_SUCCESS;
}

static void resource_block(int sd, short args, void *cbdata)
{
    dsched_rb_caddy_t *cd = (dsched_rb_caddy_t *) cbdata;
    dsched_blockdef_t *def;
    pmix_proc_t who;
    dsched_scope_t scope;
    char *error = NULL;
    pmix_status_t rc;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    scope_of(&cd->requestor, cd->info, cd->ninfo, &who, scope);
    def = dsched_blockdef_find(&dsched_globals.userdefs, cd->block, scope);

    switch (cd->directive) {
    case PMIX_RESOURCE_BLOCK_DEFINE:
        if (NULL != dsched_blockdef_find(&dsched_globals.blockdefs, cd->block, NULL) ||
            NULL != def) {
            rc = PMIX_ERR_EXISTS;
            break;
        }
        rc = dsched_blockdef_check(cd->units, cd->nunits, &error);
        if (PMIX_SUCCESS != rc) {
            break;
        }
        def = PMIX_NEW(dsched_blockdef_t);
        def->name = strdup(cd->block);
        def->scope = strdup(scope);
        def->units = cd->units;
        def->nunits = cd->nunits;
        cd->units = NULL;
        cd->nunits = 0;
        pmix_list_append(&dsched_globals.userdefs, &def->super);
        break;
    case PMIX_RESOURCE_BLOCK_EXTEND:
    case PMIX_RESOURCE_BLOCK_REMOVE:
        rc = (NULL == def) ? PMIX_ERR_NOT_FOUND
                           : adjust(def, cd->units, cd->nunits,
                                    (PMIX_RESOURCE_BLOCK_EXTEND == cd->directive) ? 1 : -1);
        break;
    case PMIX_RESOURCE_BLOCK_DELETE:
        if (NULL == def) {
            rc = PMIX_ERR_NOT_FOUND;
            break;
        }
        /* a request waiting for blocks of it keeps its own reference */
        pmix_list_remove_item(&dsched_globals.userdefs, &def->super);
        PMIX_RELEASE(def);
        rc = PMIX_SUCCESS;
        break;
    default:
        rc = PMIX_ERR_NOT_SUPPORTED;
        break;
    }
    pmix_output_verbose(1, dsched_globals.output, "%s resource block %s %s for %s in %s: %s%s%s",
                        PMIX_NAME_PRINT(&dsched_globals.myid),
                        PMIx_Resource_block_directive_string(cd->directive), cd->block,
                        PMIX_NAME_PRINT(&who), scope, PMIx_Error_string(rc),
                        (NULL == error) ? "" : " - ", (NULL == error) ? "" : error);
    free(error);
    if (NULL != cd->cbfunc) {
        cd->cbfunc(rc, cd->cbdata);
    }
    PMIX_RELEASE(cd);
}

pmix_status_t dsched_resource_block_fn(const pmix_proc_t *requestor,
                                       pmix_resource_block_directive_t directive,
                                       const char *block, const pmix_resource_unit_t *units,
                                       size_t nunits, const pmix_info_t *info, size_t ninfo,
                                       pmix_op_cbfunc_t cbfunc, void *cbdata)
{
    dsched_rb_caddy_t *cd;

    if (NULL == requestor || NULL == block || (0 < nunits && NULL == units)) {
        return PMIX_ERR_BAD_PARAM;
    }
    cd = PMIX_NEW(dsched_rb_caddy_t);
    if (NULL == cd) {
        return PMIX_ERR_NOMEM;
    }
    PMIx_Load_procid(&cd->requestor, requestor->nspace, requestor->rank);
    cd->directive = directive;
    cd->block = strdup(block);
    if (0 < nunits) {
        cd->units = PMIx_Resource_unit_create(nunits);
        if (NULL != cd->units) {
            memcpy(cd->units, units, nunits * sizeof(pmix_resource_unit_t));
            cd->nunits = nunits;
        }
    }
    if (NULL == cd->block || (0 < nunits && NULL == cd->units)) {
        PMIX_RELEASE(cd);
        return PMIX_ERR_NOMEM;
    }
    /* PMIx keeps the directives until we answer */
    cd->info = info;
    cd->ninfo = ninfo;
    cd->cbfunc = cbfunc;
    cd->cbdata = cbdata;
    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, resource_block);
    return PMIX_SUCCESS;
}

void dsched_blocks_drop_session(uint32_t sessionID)
{
    dsched_blockdef_t *def, *next;
    dsched_scope_t scope;

    snprintf(scope, sizeof(scope), "s:%u", sessionID);
    PMIX_LIST_FOREACH_SAFE (def, next, &dsched_globals.userdefs, dsched_blockdef_t) {
        if (NULL != def->scope && 0 == strcmp(def->scope, scope)) {
            pmix_list_remove_item(&dsched_globals.userdefs, &def->super);
            PMIX_RELEASE(def);
        }
    }
}

/* a definition's units, as the queries return them */
static pmix_status_t add_units(void *results, const char *key, const dsched_blockdef_t *def)
{
    pmix_data_array_t darray;
    pmix_status_t rc;

    PMIX_DATA_ARRAY_CONSTRUCT(&darray, def->nunits, PMIX_RESOURCE_UNIT);
    memcpy(darray.array, def->units, def->nunits * sizeof(pmix_resource_unit_t));
    rc = PMIx_Info_list_add(results, key, &darray, PMIX_DATA_ARRAY);
    PMIX_DATA_ARRAY_DESTRUCT(&darray);
    return rc;
}

pmix_status_t dsched_blocks_query(const char *key, const pmix_query_t *q,
                                  const pmix_proc_t *requestor, void *results)
{
    dsched_blockdef_t *def;
    pmix_proc_t who;
    dsched_scope_t scope;
    const char *name = NULL;
    char **names = NULL;
    pmix_data_array_t darray;
    pmix_status_t rc;
    size_t n;

    scope_of(requestor, q->qualifiers, q->nqual, &who, scope);
    if (0 == strcmp(key, PMIX_QUERY_MIN_ALLOC_UNIT)) {
        def = dsched_blockdef_find(&dsched_globals.blockdefs, "mau", NULL);
        return (NULL == def) ? PMIX_ERR_NOT_FOUND : add_units(results, key, def);
    }
    if (0 == strcmp(key, PMIX_QUERY_RES_BLOCK_DEF)) {
        for (n = 0; NULL != q->qualifiers && n < q->nqual; n++) {
            if (PMIX_CHECK_KEY(&q->qualifiers[n], PMIX_ALLOC_RES_BLOCK) &&
                PMIX_STRING == q->qualifiers[n].value.type) {
                name = q->qualifiers[n].value.data.string;
            }
        }
        if (NULL == name) {
            return PMIX_ERR_BAD_PARAM;
        }
        def = dsched_blockdef_find(&dsched_globals.blockdefs, name, NULL);
        if (NULL == def) {
            def = dsched_blockdef_find(&dsched_globals.userdefs, name, scope);
        }
        return (NULL == def) ? PMIX_ERR_NOT_FOUND : add_units(results, key, def);
    }
    /* PMIX_QUERY_RES_BLOCKS: the site's, and the requester's own */
    PMIX_LIST_FOREACH (def, &dsched_globals.blockdefs, dsched_blockdef_t) {
        PMIx_Argv_append_nosize(&names, def->name);
    }
    PMIX_LIST_FOREACH (def, &dsched_globals.userdefs, dsched_blockdef_t) {
        if (0 == strcmp(def->scope, scope)) {
            PMIx_Argv_append_nosize(&names, def->name);
        }
    }
    n = PMIx_Argv_count(names);
    PMIX_DATA_ARRAY_CONSTRUCT(&darray, n, PMIX_STRING);
    for (size_t k = 0; k < n; k++) {
        ((char **) darray.array)[k] = strdup(names[k]);
    }
    PMIx_Argv_free(names);
    rc = PMIx_Info_list_add(results, key, &darray, PMIX_DATA_ARRAY);
    PMIX_DATA_ARRAY_DESTRUCT(&darray);
    return rc;
}
