/* -*- Mode: C; c-basic-offset:4 ; indent-tabs-mode:nil -*- */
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
 * Copyright (c) 2010-2020 Cisco Systems, Inc.  All rights reserved
 * Copyright (c) 2012-2015 Los Alamos National Security, Inc.  All rights
 *                         reserved.
 * Copyright (c) 2019      Intel, Inc.  All rights reserved.
 * Copyright (c) 2021-2026 Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#include "dsched_config.h"
#include "dsched_constants.h"

#include <string.h>

#include "src/mca/dsched/base/base.h"
#include "src/runtime/dsched_state.h"

/* Select the one scheduler a DynaSched runs: the highest-priority
 * component that offers a module. Several may be built and installed - the
 * platform holds many algorithms - but only one decides; dsched_sched can
 * name it. */
pmix_status_t dsched_dsched_base_select(void)
{
    pmix_mca_base_component_list_item_t *cli = NULL;
    pmix_mca_base_component_t *component = NULL, *best_component = NULL;
    pmix_mca_base_module_t *module = NULL;
    dsched_dsched_module_t *best = NULL;
    dsched_sched_base_active_module_t *active;
    int rc, priority, best_pri = -1;

    if (dsched_sched_globals.selected) {
        /* ensure we don't do this twice */
        return PMIX_SUCCESS;
    }
    dsched_sched_globals.selected = true;

    /* Query all available components and ask if they have a module */
    PMIX_LIST_FOREACH (cli, &dsched_dsched_base_framework.framework_components,
                       pmix_mca_base_component_list_item_t) {
        component = (pmix_mca_base_component_t *) cli->cli_component;

        pmix_output_verbose(5, dsched_dsched_base_framework.framework_output,
                            "dsched:sched:select: checking available component %s",
                            component->pmix_mca_component_name);

        /* If there's no query function, skip it */
        if (NULL == component->pmix_mca_query_component) {
            pmix_output_verbose(
                5, dsched_dsched_base_framework.framework_output,
                "dsched:sched:select: Skipping component [%s]. It does not implement a query function",
                component->pmix_mca_component_name);
            continue;
        }

        /* Query the component */
        pmix_output_verbose(5, dsched_dsched_base_framework.framework_output,
                            "dsched:sched:select: Querying component [%s]",
                            component->pmix_mca_component_name);
        rc = component->pmix_mca_query_component(&module, &priority);

        /* If no module was returned, then skip component */
        if (PMIX_SUCCESS != rc || NULL == module) {
            pmix_output_verbose(
                5, dsched_dsched_base_framework.framework_output,
                "dsched:sched:select: Skipping component [%s]. Query failed to return a module",
                component->pmix_mca_component_name);
            continue;
        }
        if (priority > best_pri) {
            best_pri = priority;
            best = (dsched_dsched_module_t *) module;
            best_component = component;
        }
    }

    if (NULL == best) {
        pmix_output(0, "dsched: no scheduler component is available");
        return PMIX_ERR_NOT_FOUND;
    }
    /* only the one that decides is started - and it must have given the
     * cycle somewhere to go once its view is built, and asked for
     * something to start a cycle */
    if (NULL != best->init && PMIX_SUCCESS != best->init()) {
        pmix_output(0, "dsched: scheduler component %s failed to start",
                    best_component->pmix_mca_component_name);
        return PMIX_ERROR;
    }
    if (DSCHED_STATE_COMPONENT_MIN > best->entry ||
        !dsched_state_registered(DSCHED_MACHINE_CYCLE, best->entry) ||
        0 == best->triggers) {
        pmix_output(0, "dsched: scheduler component %s registered no first state, "
                       "or nothing to start a cycle",
                    best_component->pmix_mca_component_name);
        if (NULL != best->finalize) {
            best->finalize();
        }
        return PMIX_ERROR;
    }
    active = PMIX_NEW(dsched_sched_base_active_module_t);
    active->pri = best_pri;
    active->module = best;
    active->component = (dsched_dsched_base_component_t *) best_component;
    dsched_sched_globals.active = active;
    pmix_output_verbose(5, dsched_dsched_base_framework.framework_output,
                        "dsched:sched:select: selected %s",
                        best_component->pmix_mca_component_name);

    return PMIX_SUCCESS;
}
