/*
 * Copyright (c) 2004-2010 The Trustees of Indiana University and Indiana
 *                         University Research and Technology
 *                         Corporation.  All rights reserved.
 * Copyright (c) 2004-2005 The University of Tennessee and The University
 *                         of Tennessee Research Foundation.  All rights
 *                         reserved.
 * Copyright (c) 2004-2005 High Performance Computing Center Stuttgart,
 *                         University of Stuttgart.  All rights reserved.
 * Copyright (c) 2004-2005 The Regents of the University of California.
 *                         All rights reserved.
 * Copyright (c) 2007-2020 Cisco Systems, Inc.  All rights reserved
 * Copyright (c) 2012-2013 Los Alamos National Security, LLC.
 *                         All rights reserved
 * Copyright (c) 2014-2019 Intel, Inc.  All rights reserved.
 * Copyright (c) 2021-2026 Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#ifndef DSCHED_H
#define DSCHED_H

#include "dsched_config.h"

#include <pmix.h>

#include "src/class/pmix_list.h"
#include "src/class/pmix_pointer_array.h"
#include "src/util/pmix_cmd_line.h"

#include "src/event/event-internal.h"
#include "src/include/dsched_globals.h"
#include "src/runtime/dsched_state.h"

BEGIN_C_DECLS


extern dsched_globals_t dsched_globals;

extern int dsched_server_init(pmix_cli_result_t *results);
extern pmix_status_t dsched_nodes_init(void);
extern void dsched_nodes_controller_attached(void);
extern void dsched_controller_attached(const pmix_proc_t *controller);

/* The core's states (src/runtime/dsched_state.h): registered once, before
 * a scheduler is selected */
extern pmix_status_t dsched_register_states(void);
/* the request machine's states whose handlers are in session.c */
extern void dsched_req_received(dsched_state_caddy_t *cd);
extern void dsched_req_validated(dsched_state_caddy_t *cd);
extern void dsched_req_refused(dsched_state_caddy_t *cd);
/* A request is done with: its requester has had every answer it will get */
extern void dsched_req_finished(dsched_req_t *req);

/* scheduling - all on dsched_globals.evbase */
/* Something happened that may let a pending request be decided
 * (DSCHED_TRIGGER_*): start a cycle, if the scheduler wants one for it */
extern void dsched_cycle_trigger(uint32_t why);
extern pmix_status_t dsched_release_allocation(dsched_req_t *req);
/* Take a PMIX_ALLOC_EXTEND: queue it, or - for more time alone - apply it.
 * Answers req, now or later, and takes over the reference it came with */
extern void dsched_extend_request(dsched_req_t *req);
/* Cancel the pending requests a PMIX_ALLOC_REQ_CANCEL names. *ilist
 * receives what to answer it with, if anything */
extern pmix_status_t dsched_cancel_request(dsched_req_t *req, void **ilist);
extern void dsched_drop_requests(const pmix_proc_t *requestor);
extern void dsched_reply(dsched_req_t *req, pmix_status_t status, void *ilist);
/* the answer describing a session's grant, as an info list - req, if
 * given, adds what the request asked to be told */
extern void *dsched_grant_info(dsched_session_t *session, dsched_req_t *req);
extern void dsched_server_finalize(void);

extern pmix_status_t dsched_query_fn(pmix_proc_t *proct,
                                     pmix_query_t *queries, size_t nqueries,
                                     pmix_info_cbfunc_t cbfunc, void *cbdata);

extern pmix_status_t dsched_tool_connected_fn(pmix_info_t *info, size_t ninfo,
                                              pmix_tool_connection_cbfunc_t cbfunc, void *cbdata);

/* users' resource blocks, and the queries about blocks - blocks.c */
extern pmix_status_t dsched_resource_block_fn(const pmix_proc_t *requestor,
                                              pmix_resource_block_directive_t directive,
                                              const char *block,
                                              const pmix_resource_unit_t *units, size_t nunits,
                                              const pmix_info_t *info, size_t ninfo,
                                              pmix_op_cbfunc_t cbfunc, void *cbdata);
/* The key of the scope a requester's own block definitions are kept in:
 * sessionID, if it names one of our sessions, else the requester's
 * namespace */
typedef char dsched_scope_t[PMIX_MAX_NSLEN + 3];
extern void dsched_blocks_scope(uint32_t sessionID, const pmix_proc_t *requestor,
                                dsched_scope_t key);
/* The definitions made in a session go when it ends */
extern void dsched_blocks_drop_session(uint32_t sessionID);
/* A new allocation id */
extern char *dsched_new_alloc_id(void);
/* A session is over: what it holds is free, its users' blocks go */
extern void dsched_end_session(dsched_session_t *session);
/* The runtime running a session has given back these of its nodes */
extern void dsched_session_returned(dsched_session_t *session, char **nodes);
extern pmix_status_t dsched_blocks_query(const char *key, const pmix_query_t *q,
                                         const pmix_proc_t *requestor, void *results);

extern pmix_status_t dsched_alloc_fn(const pmix_proc_t *client,
                                     pmix_alloc_directive_t directive,
                                     const pmix_info_t data[], size_t ndata,
                                     pmix_info_cbfunc_t cbfunc, void *cbdata);

extern pmix_status_t dsched_session_ctrl_fn(const pmix_proc_t *requestor,
                                            uint32_t sessionID,
                                            const pmix_info_t directives[], size_t ndirs,
                                            pmix_info_cbfunc_t cbfunc, void *cbdata);

extern pmix_status_t dsched_job_ctrl_fn(const pmix_proc_t *requestor,
                                        const pmix_proc_t targets[], size_t ntargets,
                                        const pmix_info_t directives[], size_t ndirs,
                                        pmix_info_cbfunc_t cbfunc, void *cbdata);

END_C_DECLS

#endif /* DSCHED_H */
