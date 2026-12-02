/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/** @file
 *
 * DynaSched's state machines.
 *
 * Everything dsched does with a request, a session or a scheduling cycle
 * is a step through one of three machines:
 *
 *  - a request, from arrival to its answer;
 *  - a session (an allocation), from grant to end;
 *  - a cycle, one pass of the scheduler, from what started it to what it
 *    committed.
 *
 * A step is a state, and a state is an integer. Each state has one
 * handler, which runs on the event base it was registered on, and a
 * state is entered by activating it on an object: the object is retained
 * and posted to that event base, where the handler runs and, after it,
 * any observers of the state. A handler moves its object on by activating
 * its next state.
 *
 * The core's states - below DSCHED_STATE_COMPONENT_MIN - are fixed: the
 * core registers their handlers at startup, before a scheduler is
 * selected, and nobody may replace them. That is what makes intake,
 * commit and answer the same whichever scheduler runs. The selected
 * scheduler adds the states of its own pipeline to the cycle machine,
 * numbered from DSCHED_STATE_COMPONENT_MIN: as many as it needs, on
 * whatever event base it likes, since they touch only the cycle's view.
 *
 * An observer watches a state without changing what it does: it runs
 * straight after the handler, on the same event base, sees the object
 * the handler saw, and must not activate states itself. dmetric and the
 * lifecycle record are what observers are for.
 *
 * Every activation is logged on the dsched_state_verbose output, with the
 * object and the time: a trace of everything dsched did, and why.
 *
 * Handlers are registered only while dsched starts, before anything is
 * activated, so the registry is read without a lock - activating a state
 * from another thread, as the PMIx upcalls do to start a request, is
 * safe.
 */

#ifndef DSCHED_STATE_H
#define DSCHED_STATE_H

#include "src/include/dsched_config.h"

#include <time.h>

#include "src/class/pmix_object.h"
#include "src/event/event-internal.h"
#include "src/include/dsched_globals.h"

BEGIN_C_DECLS

/* the machines */
typedef enum {
    DSCHED_MACHINE_REQUEST = 0,
    DSCHED_MACHINE_SESSION,
    DSCHED_MACHINE_CYCLE,
    DSCHED_MACHINE_COUNT
} dsched_machine_t;

/* A scheduler's states are numbered from here */
#define DSCHED_STATE_COMPONENT_MIN 1000

/* A request, from arrival to its answer:
 *
 *   RECEIVED -> VALIDATED -> QUEUED ... DECIDED -> APPLIED -> ANSWERED
 *          \-> REFUSED -> ANSWERED        QUEUED -> CANCELLED -> ANSWERED
 *
 * A request that is not queued - a release, a cancel, more time for a
 * session - goes from VALIDATED to APPLIED once it has been carried out. */
#define DSCHED_REQ_STATE_RECEIVED   1   // handed to us; not yet read
#define DSCHED_REQ_STATE_VALIDATED  2   // read, and asks for what can be had
#define DSCHED_REQ_STATE_REFUSED    3   // could not be read, or asks the impossible
#define DSCHED_REQ_STATE_QUEUED     4   // waiting for a cycle to decide it
#define DSCHED_REQ_STATE_CANCELLED  5   // taken off the queue undecided
#define DSCHED_REQ_STATE_DECIDED    6   // a cycle committed a grant or refusal of it
#define DSCHED_REQ_STATE_APPLIED    7   // carried out
#define DSCHED_REQ_STATE_ANSWERED   8   // its requester has had every answer it gets

/* A session, from grant to end:
 *
 *   GRANTED -> ACTIVE <-> CHANGING
 *                 \-> RETURNING -> ENDED
 *
 * A session can end from any state. */
#define DSCHED_SSN_STATE_GRANTED    1   // resources held for it
#define DSCHED_SSN_STATE_ACTIVE     2   // the runtime has it, or there is no runtime
#define DSCHED_SSN_STATE_CHANGING   3   // the runtime is extending or reducing it
#define DSCHED_SSN_STATE_RETURNING  4   // released; waiting for the runtime to give it back
#define DSCHED_SSN_STATE_ENDED      5   // over, and what it held is free

/* A cycle, one pass of the scheduler:
 *
 *   TRIGGERED -> VIEW -> [the scheduler's states] -> PROPOSED -> COMMITTED -> DONE
 */
#define DSCHED_CYCLE_STATE_TRIGGERED 1  // something it asked to be woken for happened
#define DSCHED_CYCLE_STATE_VIEW      2  // the core builds the view the scheduler reads
#define DSCHED_CYCLE_STATE_PROPOSED  3  // the scheduler has handed back its proposal
#define DSCHED_CYCLE_STATE_COMMITTED 4  // the core checks and applies what was proposed
#define DSCHED_CYCLE_STATE_DONE      5  // run again, or wait

/* What may start a cycle. A scheduler names those it wants in its
 * module's triggers (dsched.h); the core starts a cycle on nothing else. */
#define DSCHED_TRIGGER_QUEUED   0x01    // a request joined the queue
#define DSCHED_TRIGGER_FREED    0x02    // resources came free
#define DSCHED_TRIGGER_LEFT     0x04    // requests left the queue undecided
#define DSCHED_TRIGGER_DECIDED  0x08    // the last cycle decided something
#define DSCHED_TRIGGER_EVENTS \
    (DSCHED_TRIGGER_QUEUED | DSCHED_TRIGGER_FREED | DSCHED_TRIGGER_LEFT | DSCHED_TRIGGER_DECIDED)

/* One activation of a state on an object, as its handler and observers
 * see it. Exactly one of req, session and cycle is set, as the machine
 * says, and it is retained until the observers have run. Handlers and
 * observers must not release the caddy. */
struct dsched_state_s;
typedef struct dsched_state_caddy_s {
    pmix_object_t super;
    dsched_event_t ev;
    dsched_machine_t machine;
    int state;
    // when it was activated
    time_t when;
    dsched_req_t *req;
    dsched_session_t *session;
    dsched_meta_t *cycle;
    // the state's registration
    struct dsched_state_s *entry;
} dsched_state_caddy_t;
DSCHED_EXPORT PMIX_CLASS_DECLARATION(dsched_state_caddy_t);

typedef void (*dsched_state_cbfunc_t)(dsched_state_caddy_t *cd);

/* Set up and tear down the registry */
DSCHED_EXPORT void dsched_state_init(void);
DSCHED_EXPORT void dsched_state_finalize(void);

/* Register the handler of one of the core's states, to run on evbase.
 * Only the core calls this. Returns PMIX_ERR_BAD_PARAM for a state
 * outside the core's range or a machine that does not exist, and
 * PMIX_ERR_EXISTS for one already registered. */
DSCHED_EXPORT pmix_status_t dsched_state_add_core(dsched_machine_t machine, int state,
                                                  const char *name, dsched_state_cbfunc_t cbfunc,
                                                  dsched_event_base_t *evbase);

/* Register the handler of one of a scheduler's own states, to run on
 * evbase. The state must be at or above DSCHED_STATE_COMPONENT_MIN, and
 * not already registered; the errors are as above. */
DSCHED_EXPORT pmix_status_t dsched_state_add(dsched_machine_t machine, int state,
                                             const char *name, dsched_state_cbfunc_t cbfunc,
                                             dsched_event_base_t *evbase);

/* Watch a registered state: observer runs after its handler, every time,
 * in the order observers were added. PMIX_ERR_NOT_FOUND if the state is
 * not registered. */
DSCHED_EXPORT pmix_status_t dsched_state_observe(dsched_machine_t machine, int state,
                                                 dsched_state_cbfunc_t observer);

/* Enter state on obj - a dsched_req_t, dsched_session_t or dsched_meta_t,
 * as the machine says. obj is retained until the state's handler and
 * observers have run; the caller keeps its own reference. A state nobody
 * registered is reported and not entered. */
DSCHED_EXPORT void dsched_state_activate(dsched_machine_t machine, void *obj, int state);

#define DSCHED_ACTIVATE_REQ_STATE(r, s) \
    dsched_state_activate(DSCHED_MACHINE_REQUEST, (r), (s))
#define DSCHED_ACTIVATE_SSN_STATE(x, s) \
    dsched_state_activate(DSCHED_MACHINE_SESSION, (x), (s))
#define DSCHED_ACTIVATE_CYCLE_STATE(c, s) \
    dsched_state_activate(DSCHED_MACHINE_CYCLE, (c), (s))

/* Whether a state is registered */
DSCHED_EXPORT bool dsched_state_registered(dsched_machine_t machine, int state);

/* The name a state was registered with, or "UNKNOWN" */
DSCHED_EXPORT const char *dsched_state_name(dsched_machine_t machine, int state);

/* A handler that does nothing: for a state that, for now, only marks a
 * step for observers and the log */
DSCHED_EXPORT void dsched_state_mark(dsched_state_caddy_t *cd);

END_C_DECLS

#endif /* DSCHED_STATE_H */
