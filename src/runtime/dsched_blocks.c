/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

#include "dsched_config.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/hwloc/pmix_hwloc.h"
#include "src/util/pmix_argv.h"
#include "src/util/pmix_printf.h"

#include "src/runtime/dsched_blocks.h"

/* ------------------------------------------------------------------ */
/* objects                                                             */
/* ------------------------------------------------------------------ */

static void bdcon(dsched_blockdef_t *p)
{
    p->name = NULL;
    p->units = NULL;
    p->nunits = 0;
    p->scope = NULL;
}
static void bddes(dsched_blockdef_t *p)
{
    free(p->name);
    if (NULL != p->units) {
        PMIx_Resource_unit_free(p->units, p->nunits);
    }
    free(p->scope);
}
PMIX_CLASS_INSTANCE(dsched_blockdef_t, pmix_list_item_t, bdcon, bddes);

static void blkcon(dsched_block_t *p)
{
    p->index = -1;
    p->def = NULL;
    p->node = NULL;
    p->package = -1;
    p->units = NULL;
    p->nunits = 0;
    p->ncpus = 0;
}
static void blkdes(dsched_block_t *p)
{
    if (NULL != p->def) {
        PMIX_RELEASE(p->def);
    }
    if (NULL != p->node) {
        PMIX_RELEASE(p->node);
    }
    free(p->units);
}
PMIX_CLASS_INSTANCE(dsched_block_t, pmix_object_t, blkcon, blkdes);

/* ------------------------------------------------------------------ */
/* device types                                                        */
/* ------------------------------------------------------------------ */

static const struct {
    const char *name;
    pmix_device_type_t type;
} type_names[] = {
    {"node", PMIX_DEVTYPE_NODE},       {"package", PMIX_DEVTYPE_PACKAGE},
    {"numa", PMIX_DEVTYPE_NUMA},       {"core", PMIX_DEVTYPE_CORE},
    {"hwt", PMIX_DEVTYPE_HWT},         {"gpu", PMIX_DEVTYPE_GPU},
    {"coproc", PMIX_DEVTYPE_COPROC},   {"network", PMIX_DEVTYPE_NETWORK},
    {"openfabrics", PMIX_DEVTYPE_OPENFABRICS},
    {"nic", PMIX_DEVTYPE_NETWORK},     {"block", PMIX_DEVTYPE_BLOCK},
    {NULL, 0}};

/* The type a unit of the inventory has. A coprocessor is a GPU that hwloc
 * learned of through a vendor backend, and an OpenFabrics device is one
 * view of a NIC - so, as PRRTE does when it maps by device, each pair is
 * one kind of resource. 0 for a type a block cannot hold. */
static pmix_device_type_t normalize(pmix_device_type_t type)
{
    switch (type) {
    case PMIX_DEVTYPE_COPROC:
    case PMIX_DEVTYPE_GPU:
        return PMIX_DEVTYPE_GPU;
    case PMIX_DEVTYPE_OPENFABRICS:
    case PMIX_DEVTYPE_NETWORK:
        return PMIX_DEVTYPE_NETWORK;
    case PMIX_DEVTYPE_NODE:
    case PMIX_DEVTYPE_PACKAGE:
    case PMIX_DEVTYPE_NUMA:
    case PMIX_DEVTYPE_CORE:
    case PMIX_DEVTYPE_HWT:
    case PMIX_DEVTYPE_BLOCK:
        return type;
    default:
        return 0;
    }
}

const char *dsched_blocks_type_name(pmix_device_type_t type)
{
    int n;

    for (n = 0; NULL != type_names[n].name; n++) {
        if (type_names[n].type == type) {
            return type_names[n].name;
        }
    }
    return "unknown";
}

/* ------------------------------------------------------------------ */
/* definitions                                                         */
/* ------------------------------------------------------------------ */

pmix_status_t dsched_blockdef_check(const pmix_resource_unit_t *units, size_t nunits,
                                    char **error)
{
    pmix_device_type_t seen[16], t;
    size_t n, m, nseen = 0;
    bool whole = false, cores = false, hwts = false;

    *error = NULL;
    if (0 == nunits || NULL == units) {
        *error = strdup("a block must hold something");
        return PMIX_ERR_BAD_PARAM;
    }
    for (n = 0; n < nunits; n++) {
        t = normalize(units[n].type);
        if (0 == t) {
            pmix_asprintf(error, "a block cannot hold resources of type %s - memory and DMA "
                                 "engines are not scheduled, and \"cpu\" is ambiguous: name "
                                 "cores (core) or hardware threads (hwt)",
                          PMIx_Device_type_string(units[n].type));
            return PMIX_ERR_NOT_SUPPORTED;
        }
        if (0 == units[n].count) {
            pmix_asprintf(error, "a block cannot hold no %s", dsched_blocks_type_name(t));
            return PMIX_ERR_BAD_PARAM;
        }
        for (m = 0; m < nseen; m++) {
            if (seen[m] == t) {
                pmix_asprintf(error, "%s is named twice", dsched_blocks_type_name(t));
                return PMIX_ERR_BAD_PARAM;
            }
        }
        if (nseen < sizeof(seen) / sizeof(seen[0])) {
            seen[nseen++] = t;
        }
        if (PMIX_DEVTYPE_NODE == t || PMIX_DEVTYPE_PACKAGE == t || PMIX_DEVTYPE_NUMA == t) {
            whole = true;
        } else if (PMIX_DEVTYPE_CORE == t) {
            cores = true;
        } else if (PMIX_DEVTYPE_HWT == t) {
            hwts = true;
        }
        if (PMIX_DEVTYPE_NODE == t && 1 != units[n].count) {
            *error = strdup("a block can hold one node, not several");
            return PMIX_ERR_NOT_SUPPORTED;
        }
    }
    if (whole && 1 < nunits) {
        *error = strdup("a block of whole nodes, packages or NUMA domains holds everything "
                        "in them, so it names nothing else");
        return PMIX_ERR_BAD_PARAM;
    }
    if (cores && hwts) {
        *error = strdup("a block counts cores or hardware threads, not both");
        return PMIX_ERR_BAD_PARAM;
    }
    return PMIX_SUCCESS;
}

dsched_blockdef_t *dsched_blockdef_find(pmix_list_t *defs, const char *name, const char *scope)
{
    dsched_blockdef_t *def;

    PMIX_LIST_FOREACH (def, defs, dsched_blockdef_t) {
        if (0 != strcmp(def->name, name)) {
            continue;
        }
        if ((NULL == scope && NULL == def->scope) ||
            (NULL != scope && NULL != def->scope && 0 == strcmp(scope, def->scope))) {
            return def;
        }
    }
    return NULL;
}

static bool good_block_name(const char *name)
{
    const char *p;

    if ('\0' == *name) {
        return false;
    }
    for (p = name; '\0' != *p; p++) {
        if (!isalnum((unsigned char) *p) && '_' != *p && '-' != *p && '.' != *p) {
            return false;
        }
    }
    return true;
}

/* trim leading and trailing white space in place */
static char *trim(char *s)
{
    char *e;

    while (isspace((unsigned char) *s)) {
        ++s;
    }
    e = s + strlen(s);
    while (e > s && isspace((unsigned char) e[-1])) {
        *--e = '\0';
    }
    return s;
}

/* one definition: "name:type=count[,type=count...]" */
static pmix_status_t parse_one(char *text, pmix_list_t *defs, char **error)
{
    dsched_blockdef_t *def;
    char *colon, *name, **items, *item, *eq, *end;
    unsigned long count;
    size_t n, nitems;
    int k;
    pmix_status_t rc;

    colon = strchr(text, ':');
    if (NULL == colon) {
        pmix_asprintf(error, "\"%s\" is not of the form name:type=count", text);
        return PMIX_ERR_BAD_PARAM;
    }
    *colon = '\0';
    name = trim(text);
    if (!good_block_name(name)) {
        pmix_asprintf(error, "\"%s\" is not a block name - letters, digits, '_', '-' and '.'",
                      name);
        return PMIX_ERR_BAD_PARAM;
    }
    if (NULL != dsched_blockdef_find(defs, name, NULL)) {
        pmix_asprintf(error, "block %s is defined twice", name);
        return PMIX_ERR_BAD_PARAM;
    }
    items = PMIx_Argv_split(colon + 1, ',');
    nitems = PMIx_Argv_count(items);
    def = PMIX_NEW(dsched_blockdef_t);
    def->name = strdup(name);
    def->units = PMIx_Resource_unit_create(0 < nitems ? nitems : 1);
    def->nunits = nitems;
    for (n = 0; n < nitems; n++) {
        item = trim(items[n]);
        eq = strchr(item, '=');
        if (NULL == eq) {
            pmix_asprintf(error, "block %s: \"%s\" is not of the form type=count", name, item);
            PMIx_Argv_free(items);
            PMIX_RELEASE(def);
            return PMIX_ERR_BAD_PARAM;
        }
        *eq = '\0';
        item = trim(item);
        for (k = 0; NULL != type_names[k].name; k++) {
            if (0 == strcasecmp(item, type_names[k].name)) {
                break;
            }
        }
        if (NULL == type_names[k].name) {
            pmix_asprintf(error, "block %s: \"%s\" is not a type a block can hold - node, "
                                 "package, numa, core, hwt, gpu, network or block",
                          name, item);
            PMIx_Argv_free(items);
            PMIX_RELEASE(def);
            return PMIX_ERR_BAD_PARAM;
        }
        errno = 0;
        count = strtoul(trim(eq + 1), &end, 10);
        if (0 != errno || '\0' != *end || '\0' == *trim(eq + 1) || 0 == count ||
            INT_MAX < count) {
            pmix_asprintf(error, "block %s: \"%s\" is not a count of %s", name,
                          trim(eq + 1), item);
            PMIx_Argv_free(items);
            PMIX_RELEASE(def);
            return PMIX_ERR_BAD_PARAM;
        }
        def->units[n].type = type_names[k].type;
        def->units[n].count = count;
    }
    PMIx_Argv_free(items);
    rc = dsched_blockdef_check(def->units, def->nunits, &eq);
    if (PMIX_SUCCESS != rc) {
        pmix_asprintf(error, "block %s: %s", name, eq);
        free(eq);
        PMIX_RELEASE(def);
        return rc;
    }
    pmix_list_append(defs, &def->super);
    return PMIX_SUCCESS;
}

/* the definitions a file holds, joined into one specification */
static char *read_spec_file(const char *path, char **error)
{
    FILE *fp;
    char line[4096], *hash, *t, **parts = NULL, *spec;

    fp = fopen(path, "r");
    if (NULL == fp) {
        pmix_asprintf(error, "the file %s could not be read: %s", path, strerror(errno));
        return NULL;
    }
    while (NULL != fgets(line, sizeof(line), fp)) {
        if (NULL != (hash = strchr(line, '#'))) {
            *hash = '\0';
        }
        t = trim(line);
        if ('\0' != *t) {
            PMIx_Argv_append_nosize(&parts, t);
        }
    }
    fclose(fp);
    spec = (NULL == parts) ? strdup("") : PMIx_Argv_join(parts, ';');
    PMIx_Argv_free(parts);
    return spec;
}

pmix_status_t dsched_blockdefs_parse(const char *spec, pmix_list_t *defs, char **error)
{
    char *text, **defns;
    size_t n;
    pmix_status_t rc = PMIX_SUCCESS;

    *error = NULL;
    if (NULL == spec) {
        *error = strdup("no resource blocks are defined");
        return PMIX_ERR_BAD_PARAM;
    }
    if (0 == strncmp(spec, "file://", 7)) {
        text = read_spec_file(spec + 7, error);
        if (NULL == text) {
            return PMIX_ERR_NOT_FOUND;
        }
    } else {
        text = strdup(spec);
    }
    defns = PMIx_Argv_split(text, ';');
    free(text);
    for (n = 0; NULL != defns && NULL != defns[n]; n++) {
        if ('\0' == *trim(defns[n])) {
            continue;
        }
        rc = parse_one(trim(defns[n]), defs, error);
        if (PMIX_SUCCESS != rc) {
            break;
        }
    }
    PMIx_Argv_free(defns);
    if (PMIX_SUCCESS == rc && NULL == dsched_blockdef_find(defs, "mau", NULL)) {
        *error = strdup("no block is named \"mau\" - the minimum allocatable unit must be "
                        "defined");
        rc = PMIX_ERR_BAD_PARAM;
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* inventory                                                           */
/* ------------------------------------------------------------------ */

/* the logical index of the one object of type that contains cpus, or -1
 * if none does - with no such objects at all, the node is one */
static int container_of(hwloc_topology_t topo, hwloc_obj_type_t type, hwloc_const_cpuset_t cpus)
{
    hwloc_obj_t obj;
    int n, nobjs;

    nobjs = hwloc_get_nbobjs_by_type(topo, type);
    if (0 >= nobjs) {
        return 0;
    }
    if (NULL == cpus || hwloc_bitmap_iszero(cpus)) {
        return -1;
    }
    for (n = 0; n < nobjs; n++) {
        obj = hwloc_get_obj_by_type(topo, type, n);
        if (NULL != obj && NULL != obj->cpuset && hwloc_bitmap_isincluded(cpus, obj->cpuset)) {
            return n;
        }
    }
    return -1;
}

static void inventory_free(dsched_node_t *node)
{
    int n;

    for (n = 0; NULL != node->units && n < node->nunits; n++) {
        if (NULL != node->units[n].cpus) {
            hwloc_bitmap_free(node->units[n].cpus);
        }
        free(node->units[n].name);
    }
    free(node->units);
    node->units = NULL;
    node->nunits = 0;
    node->nallocated = 0;
    node->npackages = 0;
    node->nnuma = 0;
}

pmix_status_t dsched_inventory_build(dsched_node_t *node)
{
    hwloc_topology_t topo;
    hwloc_const_cpuset_t avail;
    hwloc_obj_type_t ctype = HWLOC_OBJ_CORE;
    hwloc_obj_t obj;
    pmix_topology_t ptopo;
    pmix_hwloc_device_t *devs = NULL;
    size_t ndevs = 0, d;
    int ncores, n, k = 0, nobjs;
    dsched_unit_t *u;
    const char *name;
    pmix_status_t rc;

    inventory_free(node);
    if (NULL == node->topology || NULL == node->topology->topo) {
        return PMIX_SUCCESS;
    }
    topo = node->topology->topo;
    avail = (NULL != node->available) ? node->available : hwloc_topology_get_allowed_cpuset(topo);

    ncores = hwloc_get_nbobjs_by_type(topo, HWLOC_OBJ_CORE);
    if (0 >= ncores) {
        /* a topology that does not know its cores: each PU is one */
        ctype = HWLOC_OBJ_PU;
        ncores = hwloc_get_nbobjs_by_type(topo, HWLOC_OBJ_PU);
    }
    ptopo.source = "hwloc";
    ptopo.topology = topo;
    rc = pmix_hwloc_get_devices(&ptopo, node->name,
                                PMIX_DEVTYPE_GPU | PMIX_DEVTYPE_COPROC | PMIX_DEVTYPE_NETWORK |
                                    PMIX_DEVTYPE_OPENFABRICS | PMIX_DEVTYPE_BLOCK,
                                NULL, &devs, &ndevs);
    if (PMIX_SUCCESS != rc) {
        devs = NULL;
        ndevs = 0;
    }
    node->units = (dsched_unit_t *) calloc((size_t) (0 < ncores ? ncores : 0) + ndevs + 1,
                                           sizeof(dsched_unit_t));
    if (NULL == node->units) {
        pmix_hwloc_release_devices(devs, ndevs);
        return PMIX_ERR_NOMEM;
    }

    for (n = 0; n < ncores; n++) {
        obj = hwloc_get_obj_by_type(topo, ctype, n);
        if (NULL == obj || NULL == obj->cpuset) {
            continue;
        }
        u = &node->units[k];
        u->cpus = hwloc_bitmap_dup(obj->cpuset);
        if (NULL == u->cpus) {
            continue;
        }
        hwloc_bitmap_and(u->cpus, u->cpus, avail);
        if (hwloc_bitmap_iszero(u->cpus)) {
            /* a core the node does not offer is not in its inventory */
            hwloc_bitmap_free(u->cpus);
            u->cpus = NULL;
            continue;
        }
        u->type = PMIX_DEVTYPE_CORE;
        u->npus = hwloc_bitmap_weight(u->cpus);
        u->package = container_of(topo, HWLOC_OBJ_PACKAGE, obj->cpuset);
        u->numa = container_of(topo, HWLOC_OBJ_NUMANODE, obj->cpuset);
        ++k;
    }
    for (d = 0; d < ndevs; d++) {
        name = (NULL != devs[d].busid) ? devs[d].busid : devs[d].dev.osname;
        if (NULL == name || 0 == normalize(devs[d].dev.type)) {
            continue;
        }
        u = &node->units[k];
        u->type = normalize(devs[d].dev.type);
        u->name = strdup(name);
        if (NULL == u->name) {
            continue;
        }
        u->package = container_of(topo, HWLOC_OBJ_PACKAGE,
                                  (NULL == devs[d].locality) ? NULL : devs[d].locality->cpuset);
        u->numa = container_of(topo, HWLOC_OBJ_NUMANODE,
                               (NULL == devs[d].locality) ? NULL : devs[d].locality->cpuset);
        ++k;
    }
    pmix_hwloc_release_devices(devs, ndevs);
    node->nunits = k;
    nobjs = hwloc_get_nbobjs_by_type(topo, HWLOC_OBJ_PACKAGE);
    node->npackages = (0 < nobjs) ? nobjs : 1;
    nobjs = hwloc_get_nbobjs_by_type(topo, HWLOC_OBJ_NUMANODE);
    node->nnuma = (0 < nobjs) ? nobjs : 1;
    return PMIX_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* cutting                                                             */
/* ------------------------------------------------------------------ */

bool dsched_block_free(const dsched_block_t *block)
{
    const dsched_node_t *node = block->node;
    int n;

    if (NULL != node->session) {
        return false;
    }
    if (NULL == block->def) {
        return 0 == node->nallocated;
    }
    for (n = 0; n < block->nunits; n++) {
        if (NULL != node->units[block->units[n]].session) {
            return false;
        }
    }
    return true;
}

static dsched_block_t *new_block(dsched_node_t *node, dsched_blockdef_t *def, int package,
                                 const int *units, int nunits)
{
    dsched_block_t *b;
    int n;

    b = PMIX_NEW(dsched_block_t);
    if (NULL == b) {
        return NULL;
    }
    b->units = (int *) malloc((size_t) (0 < nunits ? nunits : 1) * sizeof(int));
    if (NULL == b->units) {
        PMIX_RELEASE(b);
        return NULL;
    }
    memcpy(b->units, units, (size_t) nunits * sizeof(int));
    b->nunits = nunits;
    for (n = 0; n < nunits; n++) {
        if (PMIX_DEVTYPE_CORE == node->units[units[n]].type) {
            ++b->ncpus;
        }
    }
    PMIX_RETAIN(node);
    b->node = node;
    if (NULL != def) {
        PMIX_RETAIN(def);
        b->def = def;
    }
    b->package = package;
    return b;
}

/* The whole-object kinds of definition - node, package, NUMA domain - and
 * how many of them one block takes */
static pmix_device_type_t whole_kind(const dsched_blockdef_t *def, size_t *count)
{
    pmix_device_type_t t = normalize(def->units[0].type);

    *count = def->units[0].count;
    if (PMIX_DEVTYPE_NODE == t || PMIX_DEVTYPE_PACKAGE == t || PMIX_DEVTYPE_NUMA == t) {
        return t;
    }
    return 0;
}

/* Is every unit of the node in group g (by package or NUMA domain) among
 * the given ones - and does the group hold a core? A package whose cores
 * the node does not offer still has its devices in the inventory, and
 * devices with no cpu to drive them are no block */
static bool group_whole(const dsched_node_t *node, pmix_device_type_t kind, int g,
                        const bool *have)
{
    int n, grp;
    bool core = false;

    for (n = 0; n < node->nunits; n++) {
        grp = (PMIX_DEVTYPE_PACKAGE == kind) ? node->units[n].package : node->units[n].numa;
        if (grp != g) {
            continue;
        }
        if (!have[n]) {
            return false;
        }
        if (PMIX_DEVTYPE_CORE == node->units[n].type) {
            core = true;
        }
    }
    return core;
}

/* Cut, from the units marked in have, blocks of def: appended to out when
 * it is given, else only counted. Returns how many, or a negative status */
static int cut_from(dsched_node_t *node, const bool *have, dsched_blockdef_t *def, bool span,
                    pmix_pointer_array_t *out)
{
    pmix_device_type_t kind;
    size_t count, d;
    bool *used = NULL;
    int *pick = NULL, npick, ngroups, g, n, k, made = 0, grp, pus, need, start;
    dsched_block_t *b;
    bool ok;

    if (0 == node->nunits) {
        return 0;
    }
    used = (bool *) calloc((size_t) node->nunits, sizeof(bool));
    pick = (int *) malloc((size_t) node->nunits * sizeof(int));
    if (NULL == used || NULL == pick) {
        free(used);
        free(pick);
        return PMIX_ERR_NOMEM;
    }

    kind = whole_kind(def, &count);
    if (PMIX_DEVTYPE_NODE == kind) {
        /* the node itself, if all of it is here */
        npick = 0;
        for (n = 0; n < node->nunits; n++) {
            if (!have[n]) {
                npick = -1;
                break;
            }
            pick[npick++] = n;
        }
        if (0 < npick) {
            made = 1;
            if (NULL != out) {
                b = new_block(node, def, -1, pick, npick);
                if (NULL != b) {
                    /* a block that is a whole node counts its slots, as
                     * the node does */
                    b->ncpus = node->slots;
                }
                if (NULL == b || 0 > pmix_pointer_array_add(out, b)) {
                    made = PMIX_ERR_NOMEM;
                }
                if (NULL != b && 0 > made) {
                    PMIX_RELEASE(b);
                }
            }
        }
        free(used);
        free(pick);
        return made;
    }
    if (0 != kind) {
        /* count whole packages or NUMA domains at a time */
        ngroups = (PMIX_DEVTYPE_PACKAGE == kind) ? node->npackages : node->nnuma;
        for (start = 0; start + (int) count <= ngroups; start += (int) count) {
            ok = true;
            for (g = start; ok && g < start + (int) count; g++) {
                ok = group_whole(node, kind, g, have);
            }
            if (!ok) {
                continue;
            }
            npick = 0;
            for (n = 0; n < node->nunits; n++) {
                grp = (PMIX_DEVTYPE_PACKAGE == kind) ? node->units[n].package : node->units[n].numa;
                if (have[n] && grp >= start && grp < start + (int) count) {
                    pick[npick++] = n;
                }
            }
            ++made;
            if (NULL != out) {
                b = new_block(node, def, (PMIX_DEVTYPE_PACKAGE == kind && 1 == count) ? start : -1,
                              pick, npick);
                if (NULL == b || 0 > pmix_pointer_array_add(out, b)) {
                    if (NULL != b) {
                        PMIX_RELEASE(b);
                    }
                    made = PMIX_ERR_NOMEM;
                    break;
                }
            }
        }
        free(used);
        free(pick);
        return made;
    }

    /* counts of cores or hardware threads and devices: packed within each
     * package, or - when blocks may span packages - across the node */
    ngroups = span ? 1 : node->npackages;
    for (g = 0; g < ngroups; g++) {
        for (;;) {
            npick = 0;
            ok = true;
            for (d = 0; ok && d < def->nunits; d++) {
                pmix_device_type_t t = normalize(def->units[d].type);

                need = (int) def->units[d].count;
                pus = 0;
                for (n = 0, k = 0; n < node->nunits && (PMIX_DEVTYPE_HWT == t ? pus < need : k < need);
                     n++) {
                    if (!have[n] || used[n] || (!span && node->units[n].package != g)) {
                        continue;
                    }
                    if (PMIX_DEVTYPE_HWT == t) {
                        if (PMIX_DEVTYPE_CORE != node->units[n].type) {
                            continue;
                        }
                        pus += node->units[n].npus;
                    } else if (node->units[n].type != t) {
                        continue;
                    }
                    used[n] = true;
                    pick[npick++] = n;
                    ++k;
                }
                ok = (PMIX_DEVTYPE_HWT == t) ? (pus >= need) : (k == need);
            }
            if (!ok) {
                /* give back what this attempt took - the rest of the group
                 * stays idle */
                for (n = 0; n < npick; n++) {
                    used[pick[n]] = false;
                }
                break;
            }
            ++made;
            if (NULL != out) {
                b = new_block(node, def, span ? -1 : g, pick, npick);
                if (NULL == b || 0 > pmix_pointer_array_add(out, b)) {
                    if (NULL != b) {
                        PMIX_RELEASE(b);
                    }
                    made = PMIX_ERR_NOMEM;
                    g = ngroups;
                    break;
                }
            }
        }
    }
    free(used);
    free(pick);
    return made;
}

int dsched_blocks_cut(dsched_node_t *node, dsched_blockdef_t *def, bool span,
                      pmix_pointer_array_t *out)
{
    dsched_block_t *b;
    bool *have;
    int *all, n, made;

    if (NULL == def) {
        /* the whole node - which exists whether or not we know what it
         * holds, and counts as many cpus as it has slots */
        all = (int *) malloc((size_t) (0 < node->nunits ? node->nunits : 1) * sizeof(int));
        if (NULL == all) {
            return PMIX_ERR_NOMEM;
        }
        for (n = 0; n < node->nunits; n++) {
            all[n] = n;
        }
        b = new_block(node, NULL, -1, all, node->nunits);
        free(all);
        if (NULL == b) {
            return PMIX_ERR_NOMEM;
        }
        b->ncpus = node->slots;
        if (0 > pmix_pointer_array_add(out, b)) {
            PMIX_RELEASE(b);
            return PMIX_ERR_NOMEM;
        }
        return 1;
    }
    have = (bool *) malloc((size_t) (0 < node->nunits ? node->nunits : 1) * sizeof(bool));
    if (NULL == have) {
        return PMIX_ERR_NOMEM;
    }
    for (n = 0; n < node->nunits; n++) {
        have[n] = true;
    }
    made = cut_from(node, have, def, span, out);
    free(have);
    return made;
}

int dsched_blocks_fit(const dsched_block_t *block, const dsched_blockdef_t *def, bool span)
{
    dsched_node_t *node = block->node;
    bool *have;
    int n, fit;

    if (0 == node->nunits) {
        /* nothing is known of what it holds: it holds a node, and no more */
        return (NULL == block->def && PMIX_DEVTYPE_NODE == normalize(def->units[0].type)) ? 1 : 0;
    }
    have = (bool *) calloc((size_t) node->nunits, sizeof(bool));
    if (NULL == have) {
        return 0;
    }
    for (n = 0; n < block->nunits; n++) {
        have[block->units[n]] = true;
    }
    fit = cut_from(node, have, (dsched_blockdef_t *) def, span, NULL);
    free(have);
    return (0 < fit) ? fit : 0;
}
