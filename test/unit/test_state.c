/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * The state machines' registry and activation (src/runtime/dsched_state.c):
 *
 *  - the core's states and a scheduler's are kept apart, and a state is
 *    registered once - so a scheduler cannot replace a core handler;
 *  - an activation runs the handler, then each observer in the order they
 *    were added, on the event base the state was registered on, and the
 *    object has entered the state when they run;
 *  - the object is held until they have run, though its creator lets it
 *    go at once;
 *  - a state nobody registered is not entered.
 */

#include "dsched_config.h"

#include <stdio.h>
#include <string.h>

#include "src/runtime/dsched_state.h"

#define TEST_COMPONENT_STATE (DSCHED_STATE_COMPONENT_MIN + 7)

static int failures = 0;
static char trace[256];
static int pending = 0;

#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            fprintf(stderr, "FAIL: " __VA_ARGS__); \
            fprintf(stderr, "\n");               \
            ++failures;                          \
        }                                        \
    } while (0)

static void note(const char *what)
{
    strncat(trace, what, sizeof(trace) - strlen(trace) - 1);
    strncat(trace, " ", sizeof(trace) - strlen(trace) - 1);
}

static void received(dsched_state_caddy_t *cd)
{
    CHECK(DSCHED_MACHINE_REQUEST == cd->machine, "RECEIVED ran for machine %d", cd->machine);
    CHECK(DSCHED_REQ_STATE_RECEIVED == cd->req->state,
          "request is in state %d while RECEIVED runs", cd->req->state);
    note("received");
    // move it on, as a handler does
    DSCHED_ACTIVATE_REQ_STATE(cd->req, DSCHED_REQ_STATE_VALIDATED);
    --pending;
}

static void validated(dsched_state_caddy_t *cd)
{
    CHECK(DSCHED_REQ_STATE_VALIDATED == cd->req->state,
          "request is in state %d while VALIDATED runs", cd->req->state);
    note("validated");
    --pending;
}

static void watch1(dsched_state_caddy_t *cd)
{
    DSCHED_HIDE_UNUSED_PARAMS(cd);
    note("watch1");
}

static void watch2(dsched_state_caddy_t *cd)
{
    DSCHED_HIDE_UNUSED_PARAMS(cd);
    note("watch2");
}

static void ended(dsched_state_caddy_t *cd)
{
    CHECK(NULL != cd->session && DSCHED_SSN_STATE_ENDED == cd->session->state,
          "session not in ENDED while it runs");
    note("ended");
    --pending;
}

static void component_state(dsched_state_caddy_t *cd)
{
    CHECK(NULL != cd->cycle && TEST_COMPONENT_STATE == cd->cycle->state,
          "cycle not in the component's state while it runs");
    note("component");
    --pending;
}

static void run(dsched_event_base_t *evbase)
{
    int spins;

    for (spins = 0; 0 < pending && spins < 1000; spins++) {
        dsched_event_loop(evbase, DSCHED_EVLOOP_NONBLOCK);
    }
    CHECK(0 == pending, "%d activations never ran", pending);
}

int main(void)
{
    dsched_event_base_t *evbase;
    dsched_req_t *req;
    dsched_session_t *session;
    dsched_meta_t *cycle;
    pmix_status_t rc;

    evbase = dsched_event_base_create();
    if (NULL == evbase) {
        fprintf(stderr, "FAIL: no event base\n");
        return 1;
    }
    dsched_state_init();

    /* registration */
    rc = dsched_state_add_core(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, "RECEIVED",
                               received, evbase);
    CHECK(PMIX_SUCCESS == rc, "core state not registered: %d", rc);
    rc = dsched_state_add_core(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_VALIDATED, "VALIDATED",
                               validated, evbase);
    CHECK(PMIX_SUCCESS == rc, "core state not registered: %d", rc);
    rc = dsched_state_add_core(DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_ENDED, "ENDED", ended,
                               evbase);
    CHECK(PMIX_SUCCESS == rc, "core session state not registered: %d", rc);
    rc = dsched_state_add_core(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, "AGAIN",
                               validated, evbase);
    CHECK(PMIX_ERR_EXISTS == rc, "a core state was registered twice: %d", rc);
    rc = dsched_state_add(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, "MINE", validated,
                          evbase);
    CHECK(PMIX_ERR_BAD_PARAM == rc, "a component took a core state: %d", rc);
    rc = dsched_state_add_core(DSCHED_MACHINE_CYCLE, TEST_COMPONENT_STATE, "CORE?",
                               component_state, evbase);
    CHECK(PMIX_ERR_BAD_PARAM == rc, "the core took a component's state: %d", rc);
    rc = dsched_state_add(DSCHED_MACHINE_CYCLE, TEST_COMPONENT_STATE, "MINE", component_state,
                          evbase);
    CHECK(PMIX_SUCCESS == rc, "component state not registered: %d", rc);
    rc = dsched_state_add(DSCHED_MACHINE_CYCLE, TEST_COMPONENT_STATE, "MINE AGAIN",
                          component_state, evbase);
    CHECK(PMIX_ERR_EXISTS == rc, "a component state was registered twice: %d", rc);
    rc = dsched_state_add(DSCHED_MACHINE_COUNT, TEST_COMPONENT_STATE, "NOWHERE", component_state,
                          evbase);
    CHECK(PMIX_ERR_BAD_PARAM == rc, "a state was registered on no machine: %d", rc);
    rc = dsched_state_observe(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_ANSWERED, watch1);
    CHECK(PMIX_ERR_NOT_FOUND == rc, "an unregistered state was observed: %d", rc);
    rc = dsched_state_observe(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, watch1);
    CHECK(PMIX_SUCCESS == rc, "observer not added: %d", rc);
    rc = dsched_state_observe(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_RECEIVED, watch2);
    CHECK(PMIX_SUCCESS == rc, "second observer not added: %d", rc);
    CHECK(dsched_state_registered(DSCHED_MACHINE_CYCLE, TEST_COMPONENT_STATE),
          "component state not found");
    CHECK(!dsched_state_registered(DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_ACTIVE),
          "unregistered state found");
    CHECK(0 == strcmp("VALIDATED",
                      dsched_state_name(DSCHED_MACHINE_REQUEST, DSCHED_REQ_STATE_VALIDATED)),
          "state name wrong");
    CHECK(0 == strcmp("UNKNOWN", dsched_state_name(DSCHED_MACHINE_SESSION, DSCHED_SSN_STATE_ACTIVE)),
          "unregistered state named");

    /* a request: handler, observers in order, then the state it moved to -
     * with the request let go of by its creator before any of it runs */
    req = PMIX_NEW(dsched_req_t);
    PMIX_RETAIN(req);  // to look at it afterwards
    trace[0] = '\0';
    pending = 2;  // RECEIVED, and the VALIDATED its handler activates
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_RECEIVED);
    PMIX_RELEASE(req);
    CHECK(1 < req->super.super.obj_reference_count, "activation did not hold the request");
    run(evbase);
    CHECK(0 == strcmp("received watch1 watch2 validated ", trace), "order was \"%s\"", trace);
    CHECK(1 == req->super.super.obj_reference_count,
          "the request is still held %d times", req->super.super.obj_reference_count - 1);
    CHECK(DSCHED_REQ_STATE_VALIDATED == req->state, "request ended in state %d", req->state);
    PMIX_RELEASE(req);

    /* a session, and a cycle in a component's state */
    session = PMIX_NEW(dsched_session_t);
    cycle = PMIX_NEW(dsched_meta_t);
    trace[0] = '\0';
    pending = 2;
    DSCHED_ACTIVATE_SSN_STATE(session, DSCHED_SSN_STATE_ENDED);
    DSCHED_ACTIVATE_CYCLE_STATE(cycle, TEST_COMPONENT_STATE);
    PMIX_RELEASE(session);
    PMIX_RELEASE(cycle);
    run(evbase);
    CHECK(0 == strcmp("ended component ", trace), "order was \"%s\"", trace);

    /* a state nobody registered is not entered */
    req = PMIX_NEW(dsched_req_t);
    trace[0] = '\0';
    DSCHED_ACTIVATE_REQ_STATE(req, DSCHED_REQ_STATE_ANSWERED);
    CHECK(1 == req->super.super.obj_reference_count, "an unregistered state held the request");
    dsched_event_loop(evbase, DSCHED_EVLOOP_NONBLOCK);
    CHECK('\0' == trace[0], "something ran: \"%s\"", trace);
    CHECK(0 == req->state, "request entered state %d", req->state);
    PMIX_RELEASE(req);

    dsched_state_finalize();
    dsched_event_base_free(evbase);
    if (0 == failures) {
        fprintf(stdout, "PASS: test_state\n");
    }
    return (0 == failures) ? 0 : 1;
}
