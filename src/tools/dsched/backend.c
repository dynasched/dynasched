/*
 * Copyright (c) 2004-2010 The Trustees of Indiana University and Indiana
 *                         University Research and Technology
 *                         Corporation.  All rights reserved.
 * Copyright (c) 2004-2011 The University of Tennessee and The University
 *                         of Tennessee Research Foundation.  All rights
 *                         reserved.
 * Copyright (c) 2004-2005 High Performance Computing Center Stuttgart,
 *                         University of Stuttgart.  All rights reserved.
 * Copyright (c) 2004-2005 The Regents of the University of California.
 *                         All rights reserved.
 * Copyright (c) 2006-2013 Los Alamos National Security, LLC.
 *                         All rights reserved.
 * Copyright (c) 2009-2020 Cisco Systems, Inc.  All rights reserved
 * Copyright (c) 2011      Oak Ridge National Labs.  All rights reserved.
 * Copyright (c) 2013-2020 Intel, Inc.  All rights reserved.
 * Copyright (c) 2014-2017 Mellanox Technologies, Inc.
 *                         All rights reserved.
 * Copyright (c) 2014-2019 Research Organization for Information Science
 *                         and Technology (RIST).  All rights reserved.
 * Copyright (c) 2020      IBM Corporation.  All rights reserved.
 * Copyright (c) 2021-2026 Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 *
 */

#include "dsched_config.h"

#ifdef HAVE_UNISTD_H
#    include <unistd.h>
#endif
#include <fcntl.h>

#include "src/util/pmix_argv.h"
#include "src/util/pmix_name_fns.h"
#include "src/util/pmix_os_dirpath.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_show_help.h"
#include "src/threads/pmix_threads.h"

#include "src/include/dsched_globals.h"
#include "src/tools/dsched/dsched.h"

static void _toolconn(int sd, short args, void *cbdata)
{
    dsched_shift_caddy_t *cd = (dsched_shift_caddy_t *) cbdata;
    pmix_proclist_t *tl;
    size_t n;
    pmix_status_t xrc;
    bool uid_given = false;
    bool gid_given = false;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s PROCESSING TOOL CONNECTION",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    /* check for directives */
    if (NULL != cd->info) {
        for (n = 0; n < cd->ninfo; n++) {
            if (PMIX_CHECK_KEY(&cd->info[n], PMIX_EVENT_SILENT_TERMINATION)) {
                cd->flag = PMIX_INFO_TRUE(&cd->info[n]);

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_VERSION_INFO)) {
                /* we ignore this for now */

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_USERID)) {
                xrc = PMIx_Value_get_number(&cd->info[n].value, &cd->uid, PMIX_UINT32);
                if (PMIX_SUCCESS != xrc) {
                    if (NULL != cd->toolcbfunc) {
                        cd->toolcbfunc(xrc, NULL, cd->cbdata);
                    }
                    PMIX_RELEASE(cd);
                    return;
                }
                uid_given = true;

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_GRPID)) {
                xrc = PMIx_Value_get_number(&cd->info[n].value, &cd->gid, PMIX_UINT32);
                if (PMIX_SUCCESS != xrc) {
                    if (NULL != cd->toolcbfunc) {
                        cd->toolcbfunc(xrc, NULL, cd->cbdata);
                    }
                    PMIX_RELEASE(cd);
                    return;
                }
                gid_given = true;

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_NSPACE)) {
                if (PMIX_STRING != cd->info[n].value.type ||
                    NULL == cd->info[n].value.data.string) {
                    if (NULL != cd->toolcbfunc) {
                        cd->toolcbfunc(PMIX_ERR_BAD_PARAM, NULL, cd->cbdata);
                    }
                    PMIX_RELEASE(cd);
                    return;
                }
                PMIx_Load_nspace(cd->target.nspace, cd->info[n].value.data.string);

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_RANK)) {
                xrc = PMIx_Value_get_number(&cd->info[n].value, &cd->target.rank, PMIX_PROC_RANK);
                if (PMIX_SUCCESS != xrc) {
                    if (NULL != cd->toolcbfunc) {
                        cd->toolcbfunc(xrc, NULL, cd->cbdata);
                    }
                    PMIX_RELEASE(cd);
                    return;
                }

            /* The hostname and command line are informational, so one that
             * is not a string is skipped rather than refused. A PMIX_STRING
             * can also arrive carrying NULL, and a key can appear twice;
             * keep the first usable value. */
            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_HOSTNAME)) {
                if (PMIX_STRING == cd->info[n].value.type &&
                    NULL != cd->info[n].value.data.string && NULL == cd->hostname) {
                    cd->hostname = strdup(cd->info[n].value.data.string);
                }

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_CMD_LINE)) {
                if (PMIX_STRING == cd->info[n].value.type &&
                    NULL != cd->info[n].value.data.string && NULL == cd->cmdline) {
                    cd->cmdline = strdup(cd->info[n].value.data.string);
                }

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_LAUNCHER)) {
                cd->launcher = PMIX_INFO_TRUE(&cd->info[n]);

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_SERVER_SYS_CONTROLLER)) {
                cd->scheduler = PMIX_INFO_TRUE(&cd->info[n]);

            } else if (PMIX_CHECK_KEY(&cd->info[n], PMIX_PROC_PID)) {
                xrc = PMIx_Value_get_number(&cd->info[n].value, &cd->pid, PMIX_PID);
                if (PMIX_SUCCESS != xrc) {
                    if (NULL != cd->toolcbfunc) {
                        cd->toolcbfunc(xrc, NULL, cd->cbdata);
                    }
                    PMIX_RELEASE(cd);
                    return;
                }
            }
        }
    }

    /* PMIx names the user and group it established for every tool
     * connection, so a tool arriving without them did not come through
     * PMIx's checks as expected. The caddy starts with uid and gid 0, so
     * accepting it would treat the tool as root - refuse it instead. */
    if (!uid_given || !gid_given) {
        pmix_output_verbose(2, dsched_globals.pmix_output,
                            "%s refusing a tool connection that names no %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            uid_given ? "group" : "user");
        if (NULL != cd->toolcbfunc) {
            cd->toolcbfunc(PMIX_ERR_NO_PERMISSIONS, NULL, cd->cbdata);
        }
        PMIX_RELEASE(cd);
        return;
    }

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s %s CONNECTION FROM UID %d GID %d NSPACE %s",
                        PMIX_NAME_PRINT(&dsched_globals.myid),
                        cd->launcher ? "LAUNCHER" : (cd->scheduler ? "SYSTEM CONTROLLER" : "TOOL"),
                        cd->uid, cd->gid, cd->target.nspace);

    if (cd->scheduler) {
        /* mark that the system controller has attached to us */
        dsched_globals.controller_connected = true;
        PMIx_Load_procid(&dsched_globals.syscontroller,
                         cd->target.nspace, cd->target.rank);
        /* it cannot be made our PMIx server yet, as the PMIx library
         * has not finished recording it - that is done once the
         * connection is answered, below */
    }

    /* if the tool doesn't already have a self-assigned name, then
     * there isn't much we can do about it */
    if (PMIx_Nspace_invalid(cd->target.nspace) || PMIX_RANK_INVALID == cd->target.rank) {
        if (NULL != cd->toolcbfunc) {
            cd->toolcbfunc(PMIX_ERR_BAD_PARAM, &cd->target, cd->cbdata);
        }
        PMIX_RELEASE(cd);
        return;
    }

    /* Do NOT register the tool's namespace with PMIx. A tool that named
     * itself sets its own job-level values, and PMIx takes a namespace
     * the host registers while deciding on the tool to be a job of the
     * host's, refusing the tool with PMIX_ERR_EXISTS. Registering it
     * later would be worse: a full registration takes the name back,
     * closing the tool's connections. So the tool is simply recorded -
     * the lost-connection handler takes it off the list again, including
     * when PMIx sends that event for a tool we accepted that never
     * finished connecting. */
    tl = PMIX_NEW(pmix_proclist_t);
    PMIx_Load_procid(&tl->proc, cd->target.nspace, cd->target.rank);
    pmix_list_append(&dsched_globals.tools, &tl->super);

    if (NULL != cd->toolcbfunc) {
        cd->toolcbfunc(PMIX_SUCCESS, &cd->target, cd->cbdata);
    }

    /* a system controller that attached to us becomes our server, so
     * that we can ask it for its nodes */
    if (cd->scheduler) {
        dsched_controller_attached(&cd->target);
    }
    PMIX_RELEASE(cd);
}

pmix_status_t dsched_tool_connected_fn(pmix_info_t *info, size_t ninfo,
                                       pmix_tool_connection_cbfunc_t cbfunc,
                                       void *cbdata)
{
    dsched_shift_caddy_t *cd;

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s TOOL CONNECTION REQUEST RECVD",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    /* need to threadshift this request */
    cd = PMIX_NEW(dsched_shift_caddy_t);
    cd->info = info;
    cd->ninfo = ninfo;
    cd->toolcbfunc = cbfunc;
    cd->cbdata = cbdata;
    cd->target.rank = 0; // set default for tool

    dsched_event_set(dsched_globals.evbase, &(cd->ev), -1, DSCHED_EV_WRITE, _toolconn, cd);
    PMIX_POST_OBJECT(cd);
    dsched_event_active(&(cd->ev), DSCHED_EV_WRITE, 1);

    return PMIX_SUCCESS;
}
