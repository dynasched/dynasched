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
 * Copyright (c) 2021-2026 Nanook Consulting  All rights reserved.
 * Copyright (c) 2023      Triad National Security, LLC. All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 *
 */

#include "dsched_config.h"
#include "src/include/dsched_types.h"

#ifdef HAVE_UNISTD_H
#    include <unistd.h>
#endif
#ifdef HAVE_SYS_TYPES_H
#    include <sys/types.h>
#endif
#include <fcntl.h>
#ifdef HAVE_NETINET_IN_H
#    include <netinet/in.h>
#endif
#ifdef HAVE_ARPA_INET_H
#    include <arpa/inet.h>
#endif
#ifdef HAVE_NETDB_H
#    include <netdb.h>
#endif
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "src/class/pmix_hotel.h"
#include "src/class/pmix_list.h"
#include "src/util/pmix_argv.h"
#include "src/util/pmix_os_dirpath.h"
#include "src/util/pmix_os_path.h"
#include "src/util/pmix_output.h"
#include "src/util/pmix_printf.h"
#include "src/util/pmix_environ.h"
#include "src/util/pmix_show_help.h"

#include "src/include/dsched_constants.h"
#include "src/include/dsched_globals.h"
#include "src/include/dsched_stdint.h"
#include "src/threads/pmix_threads.h"
#include "src/util/dsched_cmd_line.h"
#include "src/util/dsched_error.h"
#include "src/util/dsched_session_dir.h"

#include "src/runtime/dsched_progress_threads.h"
#include "src/tools/dsched/dsched.h"

static pmix_status_t client_finalized(const pmix_proc_t *proc, void *server_object,
                                      pmix_op_cbfunc_t cbfunc, void *cbdata);

static pmix_server_module_t dsched_server = {
    .client_finalized = client_finalized,
    .query = dsched_query_fn,
    .tool_connected2 = dsched_tool_connected_fn,
    .allocate = dsched_alloc_fn,
    .job_control = dsched_job_ctrl_fn,
    .session_control = dsched_session_ctrl_fn,
    .resource_block = dsched_resource_block_fn
};

typedef struct {
    char *function;
    char **attrs;
} dsched_regattr_input_t;

/* The attributes dsched acts on, by the PMIx function that carries them
 * here: what a tool is told when it asks which attributes a function
 * supports (PMIX_QUERY_ATTRIBUTE_SUPPORT). An attribute is listed only
 * once dsched does something with it - one accepted and ignored, or
 * refused, is not. Keep each list in step with the code that reads it. */

/* answered in queries.c; PMIX_HOSTNAME and PMIX_NODEID qualify the
 * topology queries */
static char *dsched_query_attrs[] = {"PMIX_QUERY_ALLOCATION",
                                     "PMIX_QUERY_MIN_ALLOC_UNIT",
#if defined(PMIX_QUERY_DEFAULT_ALLOC_TIME)
                                     "PMIX_QUERY_DEFAULT_ALLOC_TIME",
#endif
                                     "PMIX_QUERY_RES_BLOCKS",
                                     "PMIX_QUERY_RES_BLOCK_DEF",
                                     "PMIX_HWLOC_XML_V1",
                                     "PMIX_HWLOC_XML_V2",
                                     "PMIX_HOSTNAME",
                                     "PMIX_NODEID",
                                     NULL};

/* read in session.c. Those naming specific cpus or memory are refused,
 * and those accepted but not acted on yet are not claimed.
 * PMIX_ORIGIN_USERID and PMIX_ORIGIN_GRPID are believed only from a
 * relay dsched trusts */
static char *dsched_alloc_attrs[] = {"PMIX_ALLOC_REQ_ID",
                                     "PMIX_ALLOC_ID",
                                     "PMIX_SESSION_ID",
                                     "PMIX_ALLOC_NUM_NODES",
                                     "PMIX_ALLOC_NODE_LIST",
                                     "PMIX_ALLOC_EXCLUDE",
                                     "PMIX_ALLOC_NUM_CPUS",
                                     "PMIX_ALLOC_RES_BLOCK",
                                     "PMIX_ALLOC_NUM_BLOCKS",
                                     "PMIX_ALLOC_TIME",
#if defined(PMIX_ALLOC_TIME_LIMIT)
                                     "PMIX_ALLOC_TIME_LIMIT",
#endif
                                     "PMIX_ALLOC_NOT_WAITING",
                                     "PMIX_SESSION_APP",
                                     "PMIX_SESSION_JOB",
#if defined(PMIX_ALLOC_INHERITANCE)
                                     "PMIX_ALLOC_INHERITANCE",
#endif
#if defined(PMIX_ALLOC_UID)
                                     "PMIX_ALLOC_UID",
                                     "PMIX_ALLOC_GID",
#endif
                                     "PMIX_REQUESTOR",
                                     "PMIX_ORIGIN_USERID",
                                     "PMIX_ORIGIN_GRPID",
                                     NULL};

static dsched_regattr_input_t dsched_attributes[] = {
    {.function = "PMIx_Query_info", .attrs = dsched_query_attrs},
    {.function = "PMIx_Query_info_nb", .attrs = dsched_query_attrs},
    {.function = "PMIx_Job_control", .attrs = (char *[]){"PMIX_JOB_CTRL_TERMINATE", NULL}},
    {.function = "PMIx_Job_control_nb", .attrs = (char *[]){"PMIX_JOB_CTRL_TERMINATE", NULL}},
    {.function = "PMIx_Log", .attrs = (char *[]){"NONE", NULL}},
    {.function = "PMIx_Log_nb", .attrs = (char *[]){"NONE", NULL}},
    {.function = "PMIx_Register_event_handler", .attrs = (char *[]){"NONE", NULL}},
    {.function = "PMIx_Deregister_event_handler", .attrs = (char *[]){"N/A", NULL}},
    {.function = "PMIx_Notify_event", .attrs = (char *[]){"NONE", NULL}},
    {.function = "PMIx_Allocation_request", .attrs = dsched_alloc_attrs},
    {.function = "PMIx_Allocation_request_nb", .attrs = dsched_alloc_attrs},
    {.function = "PMIx_Resource_block",
     .attrs = (char *[]){"PMIX_REQUESTOR",
                         "PMIX_ALLOC_ID",
                         NULL}},
    /* only the two reports a system controller makes on a session it
     * ran: that it is complete, and that it gave resources back. No
     * other session control is supported yet */
    {.function = "PMIx_Session_control",
     .attrs = (char *[]){"PMIX_SESSION_COMPLETE",
                         "PMIX_JOB_INFO_ARRAY",
#if defined(PMIX_SESSION_RETURNED)
                         "PMIX_SESSION_RETURNED",
                         "PMIX_SESSION_RESOURCES",
#endif
                         NULL}},
    {.function = ""},
};


/* take a departed tool off the list of attached tools, whether it
 * finalized or lost its connection - runs on dsched_globals.evbase,
 * which owns that list */
static void _lost_tool(int sd, short args, void *cbdata)
{
    dsched_shift_caddy_t *cd = (dsched_shift_caddy_t *) cbdata;
    pmix_proclist_t *tl;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s tool %s has departed",
                        PMIX_NAME_PRINT(&dsched_globals.myid),
                        PMIX_NAME_PRINT(&cd->target));

    /* its requests still waiting for an answer cannot be given one */
    dsched_drop_requests(&cd->target);

    /* the system controller has gone. The pool stays as it is: a
     * controller that attaches again does not replace it */
    if (dsched_globals.controller_connected &&
        PMIx_Check_procid(&cd->target, &dsched_globals.syscontroller)) {
        dsched_globals.controller_connected = false;
        pmix_output_verbose(1, dsched_globals.output,
                            "%s system controller %s has gone",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&cd->target));
    }

    /* scan the list of attached tools to see if this one is there */
    PMIX_LIST_FOREACH(tl, &dsched_globals.tools, pmix_proclist_t)
    {
        if (PMIx_Check_procid(&tl->proc, &cd->target)) {
            /* take this tool off the list */
            pmix_list_remove_item(&dsched_globals.tools, &tl->super);
            /* release it */
            PMIX_RELEASE(tl);
            break;
        }
    }
    PMIX_RELEASE(cd);
}

/* provide a callback function for lost connections to allow us
 * to cleanup after any tools once they depart. PMIx calls this on
 * its own progress thread, so the cleanup is shifted to
 * dsched_globals.evbase rather than done here. */
static void lost_connection_hdlr(size_t evhdlr_registration_id, pmix_status_t status,
                                 const pmix_proc_t *source, pmix_info_t info[], size_t ninfo,
                                 pmix_info_t *results, size_t nresults,
                                 pmix_event_notification_cbfunc_fn_t cbfunc, void *cbdata)
{
    dsched_shift_caddy_t *cd;
    DSCHED_HIDE_UNUSED_PARAMS(evhdlr_registration_id, status,
                              info, ninfo, results, nresults);

    if (NULL != source) {
        cd = PMIX_NEW(dsched_shift_caddy_t);
        PMIx_Load_procid(&cd->target, source->nspace, source->rank);
        DSCHED_THREADSHIFT(cd, dsched_globals.evbase, _lost_tool);
    }

    /* we _always_ have to execute the evhandler callback or
     * else the event progress engine will hang */
    if (NULL != cbfunc) {
        cbfunc(PMIX_EVENT_ACTION_COMPLETE, NULL, 0, NULL, NULL, cbdata);
    }
}

/* A tool that finalizes is never reported as a lost connection: PMIx
 * marks the peer finalized before its connection drops, so this upcall
 * is the only notice that it has gone. Like the lost-connection handler,
 * it runs on PMIx's progress thread, so the cleanup is shifted to
 * dsched_globals.evbase. Nothing further is owed to PMIx once the work
 * is posted, so the operation is reported as already complete and the
 * callback is not used. */
static pmix_status_t client_finalized(const pmix_proc_t *proc, void *server_object,
                                      pmix_op_cbfunc_t cbfunc, void *cbdata)
{
    dsched_shift_caddy_t *cd;
    DSCHED_HIDE_UNUSED_PARAMS(server_object, cbfunc, cbdata);

    if (NULL != proc) {
        cd = PMIX_NEW(dsched_shift_caddy_t);
        PMIx_Load_procid(&cd->target, proc->nspace, proc->rank);
        DSCHED_THREADSHIFT(cd, dsched_globals.evbase, _lost_tool);
    }
    return PMIX_OPERATION_SUCCEEDED;
}

static void regcbfunc(pmix_status_t status, size_t ref, void *cbdata)
{
    pmix_lock_t *lock = (pmix_lock_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(ref);

    PMIX_ACQUIRE_OBJECT(lock);
    lock->status = status;
    PMIX_WAKEUP_THREAD(lock);
}

/*
 * Initialize global variables used w/in the server.
 */
/* Read a pid, as the whole of str: digits only, and greater than zero */
static bool parse_pid(const char *str, pid_t *pid)
{
    char *end = NULL;
    long val;

    if (NULL == str || !isdigit((unsigned char) str[0])) {
        return false;
    }
    errno = 0;
    val = strtol(str, &end, 10);
    if (0 != errno || NULL == end || '\0' != *end || 0 >= val || (long) (pid_t) val != val) {
        return false;
    }
    *pid = (pid_t) val;
    return true;
}

/* Read a pid from the first line of a file. */
static bool read_pid_file(const char *path, pid_t *pid, const char **reason)
{
    char buf[64], *nl;
    FILE *fp;

    fp = fopen(path, "r");
    if (NULL == fp) {
        *reason = "the file could not be opened";
        return false;
    }
    if (NULL == fgets(buf, sizeof(buf), fp)) {
        fclose(fp);
        *reason = "the file is empty";
        return false;
    }
    fclose(fp);
    if (NULL != (nl = strchr(buf, '\n'))) {
        *nl = '\0';
    }
    if (!parse_pid(buf, pid)) {
        *reason = "the file does not hold a pid";
        return false;
    }
    return true;
}

/* Turn the --controller argument into the PMIx directive that names that
 * controller - the syntax is the one the "controller" help topic gives.
 * Returns false, having explained why, if the argument cannot be used. */
static bool controller_directive(const char *arg, void *ilist)
{
    const char *reason = "it does not begin with a recognized prefix";
    pid_t pid;
    bool flag = true;
    pmix_status_t rc = PMIX_SUCCESS;

    if (0 == strncmp(arg, "pid:", 4)) {
        if (0 == strncmp(arg + 4, "file:", 5)) {
            if (!read_pid_file(arg + 9, &pid, &reason)) {
                goto bad;
            }
        } else if (!parse_pid(arg + 4, &pid)) {
            reason = "the pid is not a positive number";
            goto bad;
        }
        rc = PMIx_Info_list_add(ilist, PMIX_SERVER_PIDINFO, &pid, PMIX_PID);
    } else if (0 == strncmp(arg, "file:", 5) && '\0' != arg[5]) {
        rc = PMIx_Info_list_add(ilist, PMIX_TOOL_ATTACHMENT_FILE, arg + 5, PMIX_STRING);
    } else if (0 == strncmp(arg, "uri:", 4) && '\0' != arg[4]) {
        rc = PMIx_Info_list_add(ilist, PMIX_SERVER_URI, arg + 4, PMIX_STRING);
    } else if (0 == strncmp(arg, "ns:", 3) && '\0' != arg[3]) {
        rc = PMIx_Info_list_add(ilist, PMIX_SERVER_NSPACE, arg + 3, PMIX_STRING);
    } else if (0 == strcmp(arg, "system")) {
        rc = PMIx_Info_list_add(ilist, PMIX_CONNECT_TO_SYSTEM, &flag, PMIX_BOOL);
    } else if (0 == strcmp(arg, "system-first")) {
        rc = PMIx_Info_list_add(ilist, PMIX_CONNECT_SYSTEM_FIRST, &flag, PMIX_BOOL);
    } else {
        goto bad;
    }
    if (PMIX_SUCCESS != rc) {
        reason = PMIx_Error_string(rc);
        goto bad;
    }
    return true;

bad:
    pmix_show_help("help-dsched.txt", "bad-controller", true, arg, reason);
    return false;
}

int dsched_server_init(pmix_cli_result_t *results)
{
    void *ilist;
    pmix_data_array_t darray;
    pmix_info_t *info;
    size_t n, ninfo;
    char *tmp;
    pmix_status_t rc;
    pmix_lock_t lock;
    pmix_cli_item_t *opt;

    if (dsched_globals.server_initialized) {
        return PMIX_SUCCESS;
    }

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s server:dsched: initialize",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    ilist = PMIx_Info_list_start();

    /* tell the server that we are the scheduler */
    rc = PMIx_Info_list_add(ilist, PMIX_SERVER_SCHEDULER,
                            NULL, PMIX_BOOL);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    /* tell the server our name so we agree on our identifier */
    rc = PMIx_Info_list_add(ilist, PMIX_TOOL_NSPACE,
                            dsched_globals.myid.nspace, PMIX_STRING);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }
    rc = PMIx_Info_list_add(ilist, PMIX_TOOL_RANK,
                            &dsched_globals.myid.rank, PMIX_PROC_RANK);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    /* tell the server our hostname so we agree on it */
    rc = PMIx_Info_list_add(ilist, PMIX_HOSTNAME,
                            dsched_globals.hostname, PMIX_STRING);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    // check for aliases
    if (NULL != dsched_globals.aliases) {
        tmp = PMIx_Argv_join(dsched_globals.aliases, ',');
        rc = PMIx_Info_list_add(ilist, PMIX_HOSTNAME_ALIASES,
                                tmp, PMIX_STRING);
        free(tmp);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(ilist);
            return rc;
        }
    }

    /* tell the server what we are doing with FQDN */
    rc = PMIx_Info_list_add(ilist, PMIX_HOSTNAME_KEEP_FQDN,
                            &dsched_globals.keep_fqdn_hostnames, PMIX_BOOL);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    /* give the server our event base to use for signal trapping */
    rc = PMIx_Info_list_add(ilist, PMIX_EXTERNAL_AUX_EVENT_BASE,
                            dsched_globals.evbase, PMIX_POINTER);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    /* tell the server our temp directory */
    rc = PMIx_Info_list_add(ilist, PMIX_SERVER_TMPDIR,
                            dsched_globals.tmpdir,
                            PMIX_STRING);
    if (PMIX_SUCCESS != rc) {
        PMIx_Info_list_release(ilist);
        return rc;
    }

    /* if requested, tell the server library to output our PMIx URI */
    if (NULL != dsched_globals.report_uri) {
        rc = PMIx_Info_list_add(ilist, PMIX_TCP_REPORT_URI,
                                dsched_globals.report_uri, PMIX_STRING);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(ilist);
            return rc;
        }
    }

    if (NULL != dsched_globals.progress_thread_cpus) {
        rc = PMIx_Info_list_add(ilist, PMIX_BIND_PROGRESS_THREAD,
                           dsched_globals.progress_thread_cpus, PMIX_STRING);
        rc = PMIx_Info_list_add(ilist, PMIX_BIND_REQUIRED,
                           &dsched_globals.bind_progress_thread_reqd, PMIX_BOOL);
    }

    opt = pmix_cmd_line_get_param(results, DSCHED_CLI_CONTROLLER_URI);
    if (NULL != opt && NULL != opt->values && NULL != opt->values[0]) {
        /* connect to the controller we were told of. A controller named
         * explicitly is required, so the connection is not optional: if
         * it cannot be reached, PMIx says so and we do not start */
        if (!controller_directive(opt->values[0], ilist)) {
            PMIx_Info_list_release(ilist);
            return DSCHED_ERR_SILENT;
        }
    } else {
        /* if the system controller is present, connect to it */
        rc = PMIx_Info_list_add(ilist, PMIX_CONNECT_TO_SYS_CONTROLLER,
                                NULL, PMIX_BOOL);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(ilist);
            return rc;
        }

        /* don't require the connection else we will abort
         * if the system controller isn't found */
        rc = PMIx_Info_list_add(ilist, PMIX_TOOL_CONNECT_OPTIONAL,
                                NULL, PMIX_BOOL);
        if (PMIX_SUCCESS != rc) {
            PMIx_Info_list_release(ilist);
            return rc;
        }
    }

    /* convert to an info array */
    rc = PMIx_Info_list_convert(ilist, &darray);
    if (PMIX_SUCCESS != rc) {
        PMIX_INFO_LIST_RELEASE(ilist);
        return rc;
    }
    PMIx_Info_list_release(ilist);
    info = (pmix_info_t*)darray.array;
    ninfo = darray.size;

    /* initialize as a tool */
    rc = PMIx_tool_init(&dsched_globals.myid, info, ninfo);
    if (PMIX_SUCCESS != rc) {
        /* pmix will provide a nice show_help output here */
        PMIx_Info_free(info, ninfo);
        return rc;
    }
    PMIx_Info_free(info, ninfo);
    /* from here on there is a tool library to finalize, whatever fails
     * next - and not before, or finalize asks PMIx to tear down a library
     * that never came up, which it reports as an error */
    dsched_globals.server_initialized = true;

    /* if we attached to a system controller, record which: it is the
     * server we are connected to, and the nodes we allocate are the
     * nodes it holds */
    if (PMIx_tool_is_connected()) {
        pmix_proc_t *servers = NULL;
        size_t nservers = 0;

        if (PMIX_SUCCESS == PMIx_tool_get_servers(&servers, &nservers) && 0 < nservers) {
            PMIx_Load_procid(&dsched_globals.syscontroller, servers[0].nspace, servers[0].rank);
            dsched_globals.controller_connected = true;
            pmix_output_verbose(1, dsched_globals.output,
                                "%s attached to system controller %s",
                                PMIX_NAME_PRINT(&dsched_globals.myid),
                                PMIX_NAME_PRINT(&dsched_globals.syscontroller));
        }
        if (NULL != servers) {
            PMIx_Proc_free(servers, nservers);
        }
    }

    /* register our attributes */
    for (n = 0; 0 != strlen(dsched_attributes[n].function); n++) {
        rc = PMIx_Register_attributes(dsched_attributes[n].function, dsched_attributes[n].attrs);
        if (PMIX_SUCCESS != rc) {
            return rc;
        }
    }

    /* register the "lost-connection" event handler */
    PMIX_CONSTRUCT_LOCK(&lock);
    rc = PMIX_ERR_LOST_CONNECTION;
    PMIx_Register_event_handler(&rc, 1, NULL, 0, lost_connection_hdlr, regcbfunc, &lock);
    PMIX_WAIT_THREAD(&lock);
    rc = lock.status;
    PMIX_DESTRUCT_LOCK(&lock);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }

    /* build the pool of nodes we allocate from - before our server
     * module is registered, since once it is, our own query for the
     * controller's nodes would be answered by that module rather than
     * sent to the controller (see nodes.c) */
    rc = dsched_nodes_init();
    if (PMIX_SUCCESS != rc) {
        return rc;
    }

    /* register our server function module */
    rc = PMIx_tool_set_server_module(&dsched_server);
    if (PMIX_SUCCESS != rc) {
        return rc;
    }

    return PMIX_SUCCESS;
}

/* A system controller that attaches to us after startup connects as a
 * tool, so it is not yet our server - and only our server can be asked
 * for its nodes. PMIx_tool_set_server() makes it ours over the same
 * connection, but it blocks, and nothing may wait on PMIx from
 * dsched_globals.evbase - so it runs on a thread of its own. It may
 * wait there: PMIx has not finished recording the controller when the
 * connection upcall answers, and PMIX_WAIT_FOR_CONNECTION has it retry
 * until it has. */
#define DSCHED_ATTACH_THREAD "dsched-attach"
static dsched_event_base_t *attach_evbase = NULL;

/* back on dsched_globals.evbase, with the outcome */
static void _controller_set(int sd, short args, void *cbdata)
{
    dsched_shift_caddy_t *cd = (dsched_shift_caddy_t *) cbdata;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    if (PMIX_SUCCESS != cd->status) {
        pmix_show_help("help-dsched.txt", "controller-nodes-late", true,
                       PMIX_NAME_PRINT(&cd->target), PMIx_Error_string(cd->status));
    } else if (dsched_globals.controller_connected &&
               PMIx_Check_procid(&cd->target, &dsched_globals.syscontroller)) {
        /* still the controller we were asked to attach to */
        pmix_output_verbose(1, dsched_globals.output,
                            "%s attached to system controller %s",
                            PMIX_NAME_PRINT(&dsched_globals.myid),
                            PMIX_NAME_PRINT(&cd->target));
        dsched_nodes_controller_attached();
    }
    PMIX_RELEASE(cd);
}

/* on the attach thread: make the controller our server */
static void _set_server(int sd, short args, void *cbdata)
{
    dsched_shift_caddy_t *cd = (dsched_shift_caddy_t *) cbdata;
    pmix_info_t info[2];
    bool wait = true;
    int timeout = 10;
    DSCHED_HIDE_UNUSED_PARAMS(sd, args);

    PMIX_ACQUIRE_OBJECT(cd);

    PMIx_Info_load(&info[0], PMIX_WAIT_FOR_CONNECTION, &wait, PMIX_BOOL);
    PMIx_Info_load(&info[1], PMIX_TIMEOUT, &timeout, PMIX_INT);
    cd->status = PMIx_tool_set_server(&cd->target, info, 2);
    PMIx_Info_destruct(&info[0]);
    PMIx_Info_destruct(&info[1]);

    DSCHED_THREADSHIFT(cd, dsched_globals.evbase, _controller_set);
}

/* A system controller has attached to us. Runs on dsched_globals.evbase */
void dsched_controller_attached(const pmix_proc_t *controller)
{
    dsched_shift_caddy_t *cd;

    if (NULL == attach_evbase) {
        attach_evbase = dsched_progress_thread_init(DSCHED_ATTACH_THREAD);
        if (NULL == attach_evbase) {
            pmix_show_help("help-dsched.txt", "controller-nodes-late", true,
                           PMIX_NAME_PRINT(controller), "no thread could be started to attach to it");
            return;
        }
    }
    cd = PMIX_NEW(dsched_shift_caddy_t);
    PMIx_Load_procid(&cd->target, controller->nspace, controller->rank);
    DSCHED_THREADSHIFT(cd, attach_evbase, _set_server);
}

void dsched_server_finalize(void)
{
    pmix_status_t rc;

    if (!dsched_globals.server_initialized) {
        return;
    }

    pmix_output_verbose(2, dsched_globals.pmix_output,
                        "%s Finalizing PMIX server",
                        PMIX_NAME_PRINT(&dsched_globals.myid));

    /* an attach in progress finishes, or times out, before PMIx goes */
    if (NULL != attach_evbase) {
        dsched_progress_thread_finalize(DSCHED_ATTACH_THREAD);
        attach_evbase = NULL;
    }

    rc = PMIx_tool_finalize();
    if (PMIX_SUCCESS != rc) {
        PMIX_ERROR_LOG(rc);
    }
}
