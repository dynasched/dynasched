/*
 * Copyright (c) 2022-2026 Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#include "dsched_config.h"
#include <limits.h>
#include <math.h>
#include <time.h>

#include "src/mca/preg/preg.h"

#include "src/event/event-internal.h"
#include "src/runtime/dsched_blocks.h"
#include "src/runtime/dsched_state.h"
#include "src/tools/dsched/dsched.h"
#include "src/util/dsched_time.h"

#include <unistd.h>

/* A directive dsched accepts but does not act on yet: say so, so that a
 * requester looking at our output knows it was not ignored by mistake */
static void not_acted_on(const pmix_info_t *info)
{
    pmix_output_verbose(1, dsched_globals.output,
                        "%s request directive %s is accepted but not acted on yet",
                        PMIX_NAME_PRINT(&dsched_globals.myid), info->key);
}

/* May the process that handed us a request speak for whoever it names as
 * the requester? Root and our own user may, and so may our system
 * controller, which passes on its users' requests */
static bool relay_trusted(const dsched_req_t *req)
{
    if (req->have_uid && (0 == req->uid || (uint32_t) geteuid() == req->uid)) {
        return true;
    }
    return dsched_globals.controller_connected &&
           PMIx_Check_procid(&req->client, &dsched_globals.syscontroller);
}

/* The definition a request's PMIX_ALLOC_RES_BLOCK names: the site's, or
 * one of the requester's own - in the session it runs in (the
 * PMIX_SESSION_ID its controller adds), else in its namespace */
static dsched_blockdef_t *find_def(dsched_req_t *req)
{
    dsched_blockdef_t *def;
    dsched_scope_t scope;

    def = dsched_blockdef_find(&dsched_globals.blockdefs, req->rblock, NULL);
    if (NULL == def) {
        dsched_blocks_scope(req->sessionID, &req->requestor, scope);
        def = dsched_blockdef_find(&dsched_globals.userdefs, req->rblock, scope);
    }
    return def;
}

/* A request that repeats one already made - the same user, and the same
 * PMIX_ALLOC_REQ_ID - is that request: a retry, say, by a requester that
 * could not tell whether it was heard. It is never granted twice. If the
 * first was granted, the repeat is given its answer now; if it is still
 * waiting - for a cycle, or for the controller to instantiate its grant -
 * the repeat waits with it and is answered as it is. True if req was
 * taken care of so. */
static bool repeated(dsched_req_t *req)
{
    dsched_session_t *session;
    dsched_req_t *first;
    dsched_req_item_t *item;
    int n;

    if (PMIX_ALLOC_NEW != req->directive || NULL == req->user_refid || !req->have_uid) {
        return false;
    }
    for (n = 0; n < dsched_globals.sessions.size; n++) {
        session = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, n);
        if (NULL != session && NULL != session->user_refid && session->uid == req->uid &&
            0 == strcmp(session->user_refid, req->user_refid)) {
            if (NULL != session->answering) {
                pmix_output_verbose(1, dsched_globals.output,
                                    "%s request %s from %s repeats one being instantiated (%s)",
                                    PMIX_NAME_PRINT(&dsched_globals.myid), req->user_refid,
                                    PMIX_NAME_PRINT(&req->requestor), session->alloc_refid);
                item = PMIX_NEW(dsched_req_item_t);
                item->req = req;  // the item takes the reference we were created with
                pmix_list_append(&session->answering->followers, &item->super);
                return true;
            }
            pmix_output_verbose(1, dsched_globals.output,
                                "%s request %s from %s repeats one already granted (%s)",
                                PMIX_NAME_PRINT(&dsched_globals.myid), req->user_refid,
                                PMIX_NAME_PRINT(&req->requestor), session->alloc_refid);
            dsched_reply(req, PMIX_SUCCESS, dsched_grant_info(session, req));
            dsched_req_finished(req);
            PMIX_RELEASE(req);
            return true;
        }
    }
    PMIX_LIST_FOREACH (first, &dsched_globals.pending, dsched_req_t) {
        if (PMIX_ALLOC_NEW == first->directive && NULL != first->user_refid &&
            first->have_uid && first->uid == req->uid &&
            0 == strcmp(first->user_refid, req->user_refid)) {
            pmix_output_verbose(1, dsched_globals.output,
                                "%s request %s from %s repeats one still waiting",
                                PMIX_NAME_PRINT(&dsched_globals.myid), req->user_refid,
                                PMIX_NAME_PRINT(&req->requestor));
            item = PMIX_NEW(dsched_req_item_t);
            item->req = req;  // the item takes the reference we were created with
            pmix_list_append(&first->followers, &item->super);
            return true;
        }
    }
    return false;
}

/* A directive that names a string is copied only if it carries one: any
 * other type, or a string with no value, is refused as an error in the
 * request, recording the first error in *rcerr. A key given twice keeps
 * its last value. */
static void take_string(const pmix_info_t *info, char **dest, pmix_status_t *rcerr)
{
    if (PMIX_STRING != info->value.type || NULL == info->value.data.string) {
        pmix_output_verbose(2, dsched_globals.pmix_output,
                            "%s scheduler:dsched: directive %s does not carry a string",
                            PMIX_NAME_PRINT(&dsched_globals.myid), info->key);
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = PMIX_ERR_BAD_PARAM;
        }
        return;
    }
    free(*dest);
    *dest = strdup(info->value.data.string);
}

/* A job a NEW brings to run in its allocation: PMIX_SESSION_APP, an
 * array of pmix_app_t, and PMIX_SESSION_JOB, an array of pmix_info_t.
 * Each is copied as given, for the requester's array is PMIx's only
 * until the request is answered - which a request that does not wait is
 * at once - and passed on unread when the grant is instantiated. A value
 * of any other form, or an empty array of apps, is refused as an error
 * in the request, recording the first error in *rcerr. A key given twice
 * keeps its last value. */
static void take_job(const pmix_info_t *info, pmix_data_type_t type, pmix_info_t **dest,
                     pmix_status_t *rcerr)
{
    const pmix_data_array_t *darray = info->value.data.darray;
    pmix_status_t rc;

    if (PMIX_DATA_ARRAY != info->value.type || NULL == darray || type != darray->type ||
        (PMIX_APP == type && (0 == darray->size || NULL == darray->array))) {
        pmix_output_verbose(2, dsched_globals.pmix_output,
                            "%s scheduler:dsched: directive %s does not carry an array of %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), info->key,
                            PMIx_Data_type_string(type));
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = PMIX_ERR_BAD_PARAM;
        }
        return;
    }
    if (NULL != *dest) {
        PMIx_Info_free(*dest, 1);
    }
    *dest = PMIx_Info_create(1);
    if (NULL == *dest) {
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = PMIX_ERR_NOMEM;
        }
        return;
    }
    rc = PMIx_Info_xfer(*dest, info);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_free(*dest, 1);
        *dest = NULL;
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = rc;
        }
    }
}

/* A flag a directive carries: a boolean - or no value at all, or a
 * "true"/"false" string, which PMIx reads as one. Anything else is
 * refused as an error in the request, recording the first error in
 * *rcerr, and reads as false. */
static bool take_bool(const pmix_info_t *info, pmix_status_t *rcerr)
{
    pmix_boolean_t b = PMIx_Value_true(&info->value);

    if (PMIX_NON_BOOL == b) {
        pmix_output_verbose(2, dsched_globals.pmix_output,
                            "%s scheduler:dsched: directive %s does not carry a boolean",
                            PMIX_NAME_PRINT(&dsched_globals.myid), info->key);
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = PMIX_ERR_BAD_PARAM;
        }
        return false;
    }
    return (PMIX_BOOL_TRUE == b);
}

/* A list of hosts a directive carries: a string, or a PMIx regex, which
 * is a string too. Anything else is refused as take_string refuses it. */
static void take_hosts(const pmix_info_t *info, char **dest, pmix_status_t *rcerr)
{
    if (PMIX_REGEX == info->value.type && NULL != info->value.data.string) {
        free(*dest);
        *dest = strdup(info->value.data.string);
        return;
    }
    take_string(info, dest, rcerr);
}

#ifdef PMIX_ALLOC_UID
/* A number a directive must carry, as a uint32.  Only the
 * PMIX_ALLOC_UID/GID directives use it, and a PMIx that does not
 * define them leaves it unused. */
static void take_uint32(const pmix_info_t *info, uint32_t *dest, bool *given,
                        pmix_status_t *rcerr)
{
    if (PMIX_SUCCESS != PMIx_Value_get_number(&info->value, dest, PMIX_UINT32)) {
        if (PMIX_SUCCESS == *rcerr) {
            *rcerr = PMIX_ERR_BAD_PARAM;
        }
        return;
    }
    *given = true;
}
#endif

/* RECEIVED: read a request, and check it asks for something that can be
 * had. It goes on VALIDATED, or REFUSED; either way the reference it was
 * created with goes with it. */
void dsched_req_received(dsched_state_caddy_t *cd)
{
    dsched_req_t *req = cd->req;
    size_t n;
    uint64_t u64;
    pmix_status_t rc, rcerr = PMIX_SUCCESS;
    bool have_ouid = false, unplaceable = false, asks = false;
    uint32_t ouid = 0, ogid = 0;

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s scheduler:dsched: init request",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    // process the incoming directives
    for (n=0; n < req->ndata; n++) {
        if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_REQ_ID)) {
            take_string(&req->data[n], &req->user_refid, &rcerr);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_ID)) {
            take_string(&req->data[n], &req->alloc_refid, &rcerr);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_ID)) {
            rc = PMIx_Value_get_number(&req->data[n].value, &req->sessionID, PMIX_UINT32);
            if (PMIX_SUCCESS != rc) {
                PMIX_ERROR_LOG(rc);
                // track the first error
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = rc;
                }
            }
            // continue processing as we may need some of the info
            // when reporting back the error

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NUM_NODES)) {
            rc = PMIx_Value_get_number(&req->data[n].value, &u64, PMIX_UINT64);
            if (PMIX_SUCCESS != rc) {
                PMIX_ERROR_LOG(rc);
                // track the first error
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = rc;
                }
                // continue processing as we may need some of the info
                // when reporting back the error
                continue;
            }
            if (INT_MAX < u64) {
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
                continue;
            }
            req->num_nodes = (int)u64;
            if (0 < u64) {
                asks = true;
            }

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NODE_LIST)) {
            take_hosts(&req->data[n], &req->nlist, &rcerr);
            asks = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_EXCLUDE)) {
            take_hosts(&req->data[n], &req->exclude, &rcerr);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NUM_CPUS)) {
            rc = PMIx_Value_get_number(&req->data[n].value, &u64, PMIX_UINT64);
            if (PMIX_SUCCESS != rc) {
                PMIX_ERROR_LOG(rc);
                // track the first error
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = rc;
                }
                // continue processing as we may need some of the info
                // when reporting back the error
                continue;
            }
            if (INT_MAX < u64) {
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
                continue;
            }
            req->num_cpus = (int)u64;
            if (0 < u64) {
                asks = true;
            }

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NUM_CPU_LIST)) {
            take_string(&req->data[n], &req->ncpulist, &rcerr);
            unplaceable = true;
            asks = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_CPU_LIST)) {
            take_string(&req->data[n], &req->cpulist, &rcerr);
            unplaceable = true;
            asks = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_RES_BLOCK)) {
            take_string(&req->data[n], &req->rblock, &rcerr);
            asks = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NUM_BLOCKS)) {
            rc = PMIx_Value_get_number(&req->data[n].value, &req->nblocks, PMIX_UINT64);
            if (PMIX_SUCCESS != rc || 0 == req->nblocks) {
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            }
            asks = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_REQUESTOR)) {
            /* whom a controller passes the request on for */
            if (PMIX_PROC != req->data[n].value.type || NULL == req->data[n].value.data.proc) {
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            } else {
                PMIx_Load_procid(&req->requestor, req->data[n].value.data.proc->nspace,
                                 req->data[n].value.data.proc->rank);
            }

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ORIGIN_USERID)) {
            if (PMIX_SUCCESS == PMIx_Value_get_number(&req->data[n].value, &ouid, PMIX_UINT32)) {
                have_ouid = true;
            }

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ORIGIN_GRPID)) {
            (void) PMIx_Value_get_number(&req->data[n].value, &ogid, PMIX_UINT32);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_MEM_SIZE)) {
            rc = PMIx_Value_get_number(&req->data[n].value, &req->memsize, PMIX_FLOAT);
            if (PMIX_SUCCESS != rc) {
                PMIX_ERROR_LOG(rc);
                // track the first error
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = rc;
                }
                // continue processing as we may need some of the info
                // when reporting back the error
            } else if (!isfinite(req->memsize) || 0.0f > req->memsize) {
                /* a size in Mbytes */
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            } else if (0.0f < req->memsize) {
                asks = true;
            }
            unplaceable = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_TIME)) {
            /* passed on to the runtime, which enforces it - so a time it
             * would read otherwise, or not at all, is refused here */
            take_string(&req->data[n], &req->time, &rcerr);
            if (NULL != req->time) {
                req->timelimit = dsched_parse_time(req->time);
                if (0 > req->timelimit && PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            }

#if defined(PMIX_ALLOC_TIME_LIMIT)
        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_TIME_LIMIT)) {
            /* the limit an existing allocation is to have from now on */
            take_string(&req->data[n], &req->tlimit, &rcerr);
            if (NULL != req->tlimit) {
                req->timeset = dsched_parse_time(req->tlimit);
                if (0 > req->timeset && PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            }
#endif

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_QUEUE)) {
            take_string(&req->data[n], &req->queue, &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_PREEMPTIBLE)) {
            req->preemptible = take_bool(&req->data[n], &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_LEND)) {
            take_string(&req->data[n], &req->lend, &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_IMAGE)) {
            take_string(&req->data[n], &req->image, &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_WAIT_ALL_NODES)) {
            req->waitall = take_bool(&req->data[n], &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_SHARE)) {
            req->share = take_bool(&req->data[n], &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NOSHELL)) {
            req->noshell = take_bool(&req->data[n], &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_DEPENDENCY)) {
            take_string(&req->data[n], &req->dependency, &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_BEGIN)) {
            take_string(&req->data[n], &req->begintime, &rcerr);
            not_acted_on(&req->data[n]);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_APP)) {
            take_job(&req->data[n], PMIX_APP, &req->job_apps, &rcerr);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_JOB)) {
            take_job(&req->data[n], PMIX_INFO, &req->job_info, &rcerr);

#if defined(PMIX_ALLOC_INHERITANCE)
        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_INHERITANCE)) {
            /* the runtime applies it, at the end of the session it makes
             * from the grant; read here only to be sure it is a value the
             * runtime can take */
            if (PMIX_SUCCESS != PMIx_Value_get_number(&req->data[n].value, &req->inherit,
                                                      PMIX_ALLOC_INHERIT) ||
                PMIX_ALLOC_INHERIT_NONE > req->inherit ||
                PMIX_ALLOC_INHERIT_CHILD_DEFAULT < req->inherit) {
                if (PMIX_SUCCESS == rcerr) {
                    rcerr = PMIX_ERR_BAD_PARAM;
                }
            } else {
                req->have_inherit = true;
            }
#endif

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_NOT_WAITING)) {
            /* checked as the boolean it is; its presence is what is acted on */
            (void) take_bool(&req->data[n], &rcerr);
            req->notwaiting = true;

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_USERID)) {
            /* PMIx stamps the requester's user and group on every request
             * it passes up, replacing any the requester supplied */
            if (PMIX_SUCCESS == PMIx_Value_get_number(&req->data[n].value, &req->uid,
                                                      PMIX_UINT32)) {
                req->have_uid = true;
            }

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_GRPID)) {
            (void) PMIx_Value_get_number(&req->data[n].value, &req->gid, PMIX_UINT32);

#ifdef PMIX_ALLOC_UID
        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_UID)) {
            take_uint32(&req->data[n], &req->alloc_uid, &req->have_alloc_uid, &rcerr);

        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_ALLOC_GID)) {
            take_uint32(&req->data[n], &req->alloc_gid, &req->have_alloc_gid, &rcerr);
#endif
        }
    }

    /* the hosts the request names, as names: a list, or a PMIx regex */
    if (PMIX_SUCCESS == rcerr && NULL != req->nlist &&
        PMIX_SUCCESS != pmix_preg.parse_nodes(req->nlist, &req->nodes_wanted)) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }
    if (PMIX_SUCCESS == rcerr && NULL != req->exclude &&
        PMIX_SUCCESS != pmix_preg.parse_nodes(req->exclude, &req->nodes_excluded)) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }
    if (PMIX_SUCCESS == rcerr && (0 > req->num_nodes || 0 > req->num_cpus)) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }
    /* a new allocation asks for some resource */
    if (PMIX_SUCCESS == rcerr && PMIX_ALLOC_NEW == req->directive && !asks) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }

    /* more or less time, or a given limit - not both; and a new allocation
     * has no limit yet to set */
    if (PMIX_SUCCESS == rcerr && NULL != req->tlimit &&
        (NULL != req->time || PMIX_ALLOC_NEW == req->directive)) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }

    /* a job comes with a new allocation, to run in it - and its job info
     * only with its apps */
    if (PMIX_SUCCESS == rcerr && (NULL != req->job_apps || NULL != req->job_info) &&
        (PMIX_ALLOC_NEW != req->directive || NULL == req->job_apps)) {
        rcerr = PMIX_ERR_BAD_PARAM;
    }

    /* a new allocation that names no limit is given the site's, if there
     * is one, as though the requester had named it - so the scheduler
     * sees it, and the runtime enforces it, like any other. One that
     * brings a job is not: it lasts as long as its job */
    if (PMIX_SUCCESS == rcerr && PMIX_ALLOC_NEW == req->directive && NULL == req->time &&
        NULL == req->job_apps && NULL != dsched_globals.default_time) {
        req->time = strdup(dsched_globals.default_time);
        if (NULL == req->time) {
            rcerr = PMIX_ERR_NOMEM;
        } else {
            req->timelimit = dsched_globals.default_timelimit;
        }
    }

    /* the requester, as its controller says, if we may believe it - else
     * whoever handed us the request */
    if (have_ouid && relay_trusted(req)) {
        req->uid = ouid;
        req->gid = ogid;
        req->have_uid = true;
    }

    /* resources we cannot place yet are refused, not silently ignored */
    if (PMIX_SUCCESS == rcerr && unplaceable) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s refusing a request from %s: it names specific cpus or memory, "
                            "which are not scheduled yet",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&req->requestor));
        rcerr = PMIX_ERR_NOT_SUPPORTED;
    }

    /* blocks: how many of which definition. A request for blocks says
     * what it wants in blocks, not also in nodes or cpus */
    if (PMIX_SUCCESS == rcerr &&
        (PMIX_ALLOC_NEW == req->directive || PMIX_ALLOC_EXTEND == req->directive)) {
        if (NULL != req->rblock) {
            if (0 < req->num_nodes || 0 < req->num_cpus) {
                rcerr = PMIX_ERR_BAD_PARAM;
            } else {
                if (0 == req->nblocks) {
                    req->nblocks = 1;
                }
                req->rbdef = find_def(req);
                if (NULL == req->rbdef) {
                    pmix_output_verbose(1, dsched_globals.output,
                                        "%s request from %s names resource block %s, which "
                                        "is not defined",
                                        PMIX_NAME_PRINT(&dsched_globals.myid),
                                        PMIX_NAME_PRINT(&req->requestor), req->rblock);
                    rcerr = PMIX_ERR_NOT_FOUND;
                } else {
                    PMIX_RETAIN(req->rbdef);
                }
            }
        }
    }

    if (PMIX_SUCCESS != rcerr) {
        // inform them of the error, regardless of waiting or not
        req->status = rcerr;
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_REFUSED);
        return;
    }
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_VALIDATED);
}

/* REFUSED: tell the requester why, and the request is done with - the
 * reference it was created with goes */
void dsched_req_refused(dsched_state_caddy_t *cd)
{
    dsched_req_t *req = cd->req;

    dsched_reply(req, req->status, NULL);
    dsched_req_finished(req);
    PMIX_RELEASE(req);
}

/* VALIDATED: act on a request. One to be scheduled joins the queue, in
 * the core's order, and goes on QUEUED; one that can be carried out now -
 * a release, a cancel - is, and is answered. */
void dsched_req_validated(dsched_state_caddy_t *cd)
{
    dsched_req_t *req = cd->req;
    pmix_status_t rc;

    switch (req->directive) {
    case PMIX_ALLOC_NEW:
        if (repeated(req)) {
            return;
        }
        /* queue it - the queue holds the reference we were created
         * with - and if they are waiting, answer when it is decided */
        pmix_list_append(&dsched_globals.pending, &req->super);
        req->pending = true;
        if (req->notwaiting) {
            /* need to reply to requestor so they don't hang. That is the
             * one reply the request gets, so it says what the allocation
             * will be called - the grant reaches the runtime by the
             * controller's instantiating it, not by this answer */
            void *ack = PMIx_Info_list_start();

            req->grant_id = dsched_new_alloc_id();
            PMIx_Info_list_add(ack, PMIX_ALLOC_ID, req->grant_id, PMIX_STRING);
            if (NULL != req->user_refid) {
                PMIx_Info_list_add(ack, PMIX_ALLOC_REQ_ID, req->user_refid, PMIX_STRING);
            }
            dsched_reply(req, PMIX_SUCCESS, ack);
        }
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_QUEUED);
        return;

    case PMIX_ALLOC_RELEASE:
        rc = dsched_release_allocation(req);
        if (PMIX_OPERATION_IN_PROGRESS != rc) {
            if (PMIX_SUCCESS == rc) {
                DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_APPLIED);
            }
            dsched_reply(req, rc, NULL);
            dsched_req_finished(req);
        }
        PMIX_RELEASE(req);
        if (PMIX_SUCCESS == rc) {
            // the freed nodes may meet the request at the head of the queue
            dsched_cycle_trigger(DSCHED_TRIGGER_FREED);
        }
        return;

    case PMIX_ALLOC_EXTEND:
        dsched_extend_request(req);
        return;

    case PMIX_ALLOC_REQ_CANCEL: {
        void *ilist = NULL;

        rc = dsched_cancel_request(req, &ilist);
        if (PMIX_SUCCESS == rc) {
            DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_APPLIED);
        }
        dsched_reply(req, rc, ilist);
        dsched_req_finished(req);
        PMIX_RELEASE(req);
        if (PMIX_SUCCESS == rc) {
            // what was waiting behind it may be decided now
            dsched_cycle_trigger(DSCHED_TRIGGER_LEFT);
        }
        return;
    }

    default:
        // reacquiring, lending: not supported yet
        req->status = PMIX_ERR_NOT_SUPPORTED;
        DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_REFUSED);
        return;
    }
}


pmix_status_t dsched_alloc_fn(const pmix_proc_t *client,
                              pmix_alloc_directive_t directive,
                              const pmix_info_t data[], size_t ndata,
                              pmix_info_cbfunc_t cbfunc, void *cbdata)
{
    dsched_req_t *req;

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s allocate upcalled on behalf of proc %s with %" PRIsize_t " infos",
                        PMIX_NAME_PRINT(&dsched_globals.myid), PMIX_NAME_PRINT(client), ndata);

    req = PMIX_NEW(dsched_req_t);
    PMIx_Load_procid(&req->requestor, client->nspace, client->rank);
    PMIx_Load_procid(&req->client, client->nspace, client->rank);
    req->directive = directive;
    req->data = (pmix_info_t *) data;
    req->ndata = ndata;
    req->cbfunc = cbfunc;
    req->cbdata = cbdata;
    time(&req->received);
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_RECEIVED);
    // the machine has it now, with the reference it was created with
    return PMIX_SUCCESS;
}

/* The controller reports a session it ran is over, and everything it held
 * recovered: it is free. Each job that ran in it is reported with its
 * result. */
static pmix_status_t session_complete(dsched_req_t *req)
{
    dsched_session_t *session = NULL, *s;
    pmix_data_array_t *darray;
    pmix_info_t *jinfo;
    const char *nspace;
    pmix_status_t jstatus;
    size_t n, m;
    int k;

    for (k = 0; NULL == session && k < dsched_globals.sessions.size; k++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, k);
        if (NULL != s && s->on_rte && s->session_id == req->sessionID) {
            session = s;
        }
    }
    if (NULL == session) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s %s reports session %u complete, which it does not run for us",
                            PMIX_NAME_PRINT(&dsched_globals.myid), PMIX_NAME_PRINT(&req->requestor),
                            req->sessionID);
        return PMIX_ERR_NOT_FOUND;
    }
    for (n = 0; n < req->ndata; n++) {
        if (!PMIX_CHECK_KEY(&req->data[n], PMIX_JOB_INFO_ARRAY) ||
            PMIX_DATA_ARRAY != req->data[n].value.type ||
            NULL == (darray = req->data[n].value.data.darray) || PMIX_INFO != darray->type) {
            continue;
        }
        jinfo = (pmix_info_t *) darray->array;
        nspace = NULL;
        jstatus = PMIX_SUCCESS;
        for (m = 0; m < darray->size; m++) {
            if (PMIX_CHECK_KEY(&jinfo[m], PMIX_NSPACE) && PMIX_STRING == jinfo[m].value.type) {
                nspace = jinfo[m].value.data.string;
            } else if (PMIX_CHECK_KEY(&jinfo[m], PMIX_JOB_TERM_STATUS) &&
                       PMIX_STATUS == jinfo[m].value.type) {
                jstatus = jinfo[m].value.data.status;
            }
        }
        pmix_output_verbose(2, dsched_globals.output,
                            "%s session %u ran job %s: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), session->session_id,
                            (NULL == nspace) ? "(unnamed)" : nspace, PMIx_Error_string(jstatus));
    }
    pmix_output_verbose(1, dsched_globals.output,
                        "%s session %u (%s) is complete - its resources are free",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->session_id,
                        session->alloc_refid);
    dsched_end_session(session);
    return PMIX_SUCCESS;
}

#if defined(PMIX_SESSION_RETURNED)
/* The controller reports some of a session it runs has come back - the
 * nodes its PMIX_SESSION_RESOURCES names - while the session goes on */
static pmix_status_t session_returned(dsched_req_t *req)
{
    dsched_session_t *session = NULL, *s;
    pmix_data_array_t *darray;
    pmix_info_t *res;
    char **nodes = NULL;
    size_t n, m;
    int k;

    for (k = 0; NULL == session && k < dsched_globals.sessions.size; k++) {
        s = (dsched_session_t *) pmix_pointer_array_get_item(&dsched_globals.sessions, k);
        if (NULL != s && s->on_rte && s->session_id == req->sessionID) {
            session = s;
        }
    }
    if (NULL == session) {
        return PMIX_ERR_NOT_FOUND;
    }
    for (n = 0; n < req->ndata; n++) {
        if (!PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_RESOURCES)) {
            continue;
        }
        if (PMIX_DATA_ARRAY != req->data[n].value.type ||
            NULL == (darray = req->data[n].value.data.darray) || PMIX_INFO != darray->type) {
            return PMIX_ERR_BAD_PARAM;
        }
        res = (pmix_info_t *) darray->array;
        for (m = 0; m < darray->size; m++) {
            if (!PMIX_CHECK_KEY(&res[m], PMIX_ALLOC_NODE_LIST)) {
                continue;
            }
            if (PMIX_STRING != res[m].value.type || NULL == res[m].value.data.string ||
                PMIX_SUCCESS != pmix_preg.parse_nodes(res[m].value.data.string, &nodes)) {
                PMIx_Argv_free(nodes);
                return PMIX_ERR_BAD_PARAM;
            }
        }
    }
    if (NULL == nodes) {
        // it says nothing came back
        return PMIX_ERR_BAD_PARAM;
    }
    pmix_output_verbose(1, dsched_globals.output,
                        "%s session %u (%s) gave back %d of its nodes - they are free",
                        PMIX_NAME_PRINT(&dsched_globals.myid), session->session_id,
                        session->alloc_refid, (int) PMIx_Argv_count(nodes));
    dsched_session_returned(session, nodes);
    PMIx_Argv_free(nodes);
    return PMIX_SUCCESS;
}
#endif

static void session_control(int fd, short args, void *cbdata)
{
    dsched_req_t *req = (dsched_req_t*)cbdata;
    pmix_status_t rc = PMIX_ERR_NOT_SUPPORTED;
    bool complete = false, returned = false;
    size_t n;
    DSCHED_HIDE_UNUSED_PARAMS(fd, args);

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s scheduler:dsched: session control",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    for (n = 0; n < req->ndata; n++) {
        if (PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_COMPLETE)) {
            complete = (PMIX_BOOL_TRUE == PMIx_Value_true(&req->data[n].value));
#if defined(PMIX_SESSION_RETURNED)
        } else if (PMIX_CHECK_KEY(&req->data[n], PMIX_SESSION_RETURNED)) {
            returned = (PMIX_BOOL_TRUE == PMIx_Value_true(&req->data[n].value));
#endif
        }
    }
    /* Only the runtime that ran a session can say it is over. Nothing
     * else is supported yet - say so, rather than leave the requestor
     * waiting for a reply */
    if (complete || returned) {
        if (!dsched_globals.controller_connected ||
            !PMIx_Check_procid(&req->requestor, &dsched_globals.syscontroller)) {
            rc = PMIX_ERR_NO_PERMISSIONS;
        } else if (complete) {
            rc = session_complete(req);
#if defined(PMIX_SESSION_RETURNED)
        } else {
            rc = session_returned(req);
#endif
        }
    }
    if (PMIX_SUCCESS != rc) {
        pmix_output_verbose(1, dsched_globals.output,
                            "%s session control from %s on session %u: %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid), PMIX_NAME_PRINT(&req->requestor),
                            req->sessionID, PMIx_Error_string(rc));
    }
    if (NULL != req->cbfunc) {
        req->cbfunc(rc, NULL, 0, req->cbdata, NULL, NULL);
    }
    PMIX_RELEASE(req);
    if (PMIX_SUCCESS == rc) {
        // the freed blocks may meet the request at the head of the queue
        dsched_cycle_trigger(DSCHED_TRIGGER_FREED);
    }
}

pmix_status_t dsched_session_ctrl_fn(const pmix_proc_t *requestor,
                                     uint32_t sessionID,
                                     const pmix_info_t directives[], size_t ndirs,
                                     pmix_info_cbfunc_t cbfunc, void *cbdata)
{
    dsched_req_t *req;


    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s session ctrl upcalled on behalf of proc %s with %" PRIsize_t " directives",
                        PMIX_NAME_PRINT(&dsched_globals.myid), PMIX_NAME_PRINT(requestor), ndirs);

    req = PMIX_NEW(dsched_req_t);
    PMIx_Load_procid(&req->requestor, requestor->nspace, requestor->rank);
    req->sessionID = sessionID;
    req->data = (pmix_info_t *) directives;
    req->ndata = ndirs;
    req->cbfunc = cbfunc;
    req->cbdata = cbdata;
    DSCHED_THREADSHIFT(req, dsched_globals.evbase, session_control);
    return PMIX_SUCCESS;
}
