/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * Resource blocks: each node's inventory, the definitions blocks are cut
 * from, and the cutting.
 *
 * A node's inventory is its cores - each with the PUs of it the node offers
 * - and its devices: GPUs, NICs and block devices, as PMIx enumerates them
 * (pmix_hwloc_get_devices), each placed in the package and NUMA domain it
 * is local to. A block definition gives counts of device types. Cutting a
 * node into blocks of a definition picks units of the node for each block
 * until no further block can be made whole; what is left over stays idle,
 * since only whole blocks are allocated. By default a block never takes
 * units from more than one package.
 *
 * None of this touches dsched_globals except to read a node: the functions
 * here are pure, so that they can be tested without a running dsched.
 */

#ifndef DSCHED_BLOCKS_H
#define DSCHED_BLOCKS_H

#include "dsched_config.h"

#include "src/include/dsched_globals.h"

BEGIN_C_DECLS

/* Parse resource block definitions - "name:type=count[,type=count...]",
 * separated by ';' - into dsched_blockdef_t items appended to defs. spec is
 * the definitions themselves or, prefixed with "file://", a file holding
 * them, one per line, where '#' starts a comment. The types are the PMIx
 * device types a block can hold, lower-case: node, package, numa, core,
 * hwt, gpu (or coproc), network (or openfabrics, or nic), and block. On an
 * error, *error says what was wrong, for the caller to report and free. */
DSCHED_EXPORT pmix_status_t dsched_blockdefs_parse(const char *spec, pmix_list_t *defs,
                                                   char **error);

/* Check one definition's units, as a user's arrive (PMIx_Resource_block):
 * the same rules as for the site's. *error as above. */
DSCHED_EXPORT pmix_status_t dsched_blockdef_check(const pmix_resource_unit_t *units,
                                                  size_t nunits, char **error);

/* Find a definition by name in a list, optionally of one scope */
DSCHED_EXPORT dsched_blockdef_t *dsched_blockdef_find(pmix_list_t *defs, const char *name,
                                                      const char *scope);

/* Build a node's inventory from its topology and the PUs it offers. A node
 * with no topology gets none. Replaces any it had. */
DSCHED_EXPORT pmix_status_t dsched_inventory_build(dsched_node_t *node);

/* Cut a node into blocks of def - or, with def NULL, the one block that is
 * the whole node - and append them (dsched_block_t, each holding a
 * reference on the node and the definition) to out. With span, a block may
 * take units from more than one package. Returns the number made, or a
 * negative status. */
DSCHED_EXPORT int dsched_blocks_cut(dsched_node_t *node, dsched_blockdef_t *def, bool span,
                                    pmix_pointer_array_t *out);

/* How many blocks of def fit in block - packed as dsched_blocks_cut would
 * pack them, but within the block's units only. Used to translate a user's
 * blocks into the site's. */
DSCHED_EXPORT int dsched_blocks_fit(const dsched_block_t *block, const dsched_blockdef_t *def,
                                    bool span);

/* Is a block free - none of its units held, and, for the whole node, the
 * node not held either? */
DSCHED_EXPORT bool dsched_block_free(const dsched_block_t *block);

/* The name of a device type as a definition writes it */
DSCHED_EXPORT const char *dsched_blocks_type_name(pmix_device_type_t type);

END_C_DECLS

#endif
