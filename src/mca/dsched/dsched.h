/* -*- Mode: C; c-basic-offset:4 ; indent-tabs-mode:nil -*- */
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
 * Copyright (c) 2009-2020 Cisco Systems, Inc.  All rights reserved
 * Copyright (c) 2010-2011 Oak Ridge National Labs.  All rights reserved.
 * Copyright (c) 2011-2015 Los Alamos National Security, LLC. All rights
 *                         reserved.
 * Copyright (c) 2013-2020 Intel, Inc.  All rights reserved.
 * Copyright (c) 2014      NVIDIA Corporation.  All rights reserved.
 * Copyright (c) 2021-2026 Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */
/** @file:
 *
 * The DynaSched scheduler framework.
 *
 * A component is a scheduling algorithm. Several may be built, but one
 * is selected - the highest-priority that offers a module - and it alone
 * decides what is granted.
 *
 * A scheduler is a pipeline of states in the cycle machine
 * (src/runtime/dsched_state.h). The core starts a cycle on the events
 * the scheduler asked to be woken for, builds the cycle's view - a
 * snapshot of the pool and the pending requests - and enters the
 * scheduler's first state with it. The scheduler's states read the view
 * and propose; the last of them hands the cycle back by entering
 * DSCHED_CYCLE_STATE_PROPOSED, and the core checks the proposal and
 * applies it.
 */

#ifndef DSCHED_MCA_SCHED_H
#define DSCHED_MCA_SCHED_H

/*
 * includes
 */

#include "dsched_config.h"
#include "dsched_constants.h"
#include "dsched_types.h"

#include "src/mca/base/pmix_base.h"
#include "src/mca/mca.h"

#include "src/class/pmix_object.h"
#include "src/class/pmix_pointer_array.h"
#include "src/util/pmix_output.h"

#include "src/include/dsched_globals.h"
#include "src/runtime/dsched_state.h"

BEGIN_C_DECLS

/*
 * Framework Interfaces
 */
/**
 * Module initialization function.
 *
 * @retval DSCHED_SUCCESS The operation completed successfully
 * @retval DSCHED_ERROR   An unspecifed error occurred
 */
typedef int (*dsched_dsched_base_module_init_fn_t)(void);

/**
 * Module finalization function.
 *
 * @retval DSCHED_SUCCESS The operation completed successfully
 * @retval DSCHED_ERROR   An unspecifed error occurred
 */
typedef int (*dsched_dsched_base_module_finalize_fn_t)(void);

/*
 * Module Structure
 *
 * init() registers the scheduler's states (dsched_state_add), numbered
 * from DSCHED_STATE_COMPONENT_MIN, on whatever event base it likes: they
 * read only the cycle's view - the dsched_meta_t a state is entered with
 * - and touch no other DynaSched state. The cycle enters entry once its
 * view is built. The scheduler's answer is a dsched_alloc_t in the
 * cycle's alloc, retained, that grants one pending request some of the
 * pool's free blocks (status PMIX_SUCCESS) or refuses it (any other
 * status) - or no proposal at all. Its last state hands the cycle back by
 * entering DSCHED_CYCLE_STATE_PROPOSED.
 */
typedef struct {
    /** Initialization Function */
    dsched_dsched_base_module_init_fn_t init;
    /** Finalization Function */
    dsched_dsched_base_module_finalize_fn_t finalize;
    // the state a cycle enters once its view is built
    int entry;
    // what starts a cycle: DSCHED_TRIGGER_*
    uint32_t triggers;
} dsched_dsched_module_t;
DSCHED_EXPORT extern dsched_dsched_module_t dsched_sched;

// component definition
typedef pmix_mca_base_component_t dsched_dsched_base_component_t;

/*
 * Macro for use in components that are of type sched
 */
/* The dsched framework interface version. It is stated here and nowhere
 * else: components stamp it into their struct with
 * DSCHED_MCA_BASE_VERSION(dsched), and the framework's declaration reaches
 * the same three by pasting its name, so the two cannot drift apart.
 * Bump it on any change to the module interface that a component built
 * against the previous one would not survive. */
#define DSCHED_MCA_dsched_MAJOR_VERSION   5
#define DSCHED_MCA_dsched_MINOR_VERSION   0
#define DSCHED_MCA_dsched_RELEASE_VERSION 0

END_C_DECLS

#endif
