/*
 * Copyright (c) 2026      Nanook Consulting  All rights reserved.
 * $COPYRIGHT$
 *
 * Additional copyrights may follow
 *
 * $HEADER$
 */

/*
 * Resource blocks: reading the site's definitions, working out a node's
 * inventory from its topology, cutting the node into blocks, and fitting a
 * user's blocks into the site's.
 *
 * The node is topologies/32em64t-2n8c2t-pci-normalio.xml: two packages of
 * eight two-thread cores (PUs P#0-7 and P#16-23 in the first package, P#8-15
 * and P#24-31 in the second), with PCI devices hung off the packages.
 */

#include "dsched_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pmix_tool.h>

#include "src/class/pmix_list.h"
#include "src/class/pmix_pointer_array.h"
#include "src/util/pmix_printf.h"

#include "src/include/dsched_globals.h"
#include "src/runtime/dsched_blocks.h"

static int failures = 0;

#define CHECK(label, cond)                                    \
    do {                                                      \
        if (!(cond)) {                                        \
            fprintf(stderr, "FAIL [%s]: %s\n", label, #cond); \
            failures++;                                       \
        } else {                                              \
            fprintf(stdout, "  ok    : %s\n", label);         \
        }                                                     \
    } while (0)

static pmix_status_t parse(const char *spec, pmix_list_t *defs)
{
    char *error = NULL;
    pmix_status_t rc;

    PMIX_CONSTRUCT(defs, pmix_list_t);
    rc = dsched_blockdefs_parse(spec, defs, &error);
    if (NULL != error) {
        fprintf(stdout, "        (%s)\n", error);
        free(error);
    }
    return rc;
}

static void test_parse(void)
{
    pmix_list_t defs;
    dsched_blockdef_t *def;
    char path[] = "/tmp/dsched-test-blocks-XXXXXX";
    FILE *fp;
    int fd;

    fprintf(stdout, "\n-- definitions --\n");
    CHECK("the default parses", PMIX_SUCCESS == parse("mau:node=1", &defs) &&
                                    1 == pmix_list_get_size(&defs));
    def = dsched_blockdef_find(&defs, "mau", NULL);
    CHECK("the default is one node", NULL != def && 1 == def->nunits &&
                                         PMIX_DEVTYPE_NODE == def->units[0].type &&
                                         1 == def->units[0].count);
    PMIX_LIST_DESTRUCT(&defs);

    CHECK("several, with spaces", PMIX_SUCCESS == parse(" mau : node=1 ; gpu4: core=16, gpu=1 ",
                                                        &defs) &&
                                      2 == pmix_list_get_size(&defs));
    def = dsched_blockdef_find(&defs, "gpu4", NULL);
    CHECK("a block of cores and a gpu", NULL != def && 2 == def->nunits &&
                                            PMIX_DEVTYPE_CORE == def->units[0].type &&
                                            16 == def->units[0].count &&
                                            PMIX_DEVTYPE_GPU == def->units[1].type);
    PMIX_LIST_DESTRUCT(&defs);

    /* from a file, with comments and blank lines */
    fd = mkstemp(path);
    fp = (0 <= fd) ? fdopen(fd, "w") : NULL;
    if (NULL != fp) {
        fprintf(fp, "# the site's blocks\n\nmau:package=1   # half a node\nduo:core=2\n");
        fclose(fp);
        {
            char spec[64];

            snprintf(spec, sizeof(spec), "file://%s", path);
            CHECK("from a file", PMIX_SUCCESS == parse(spec, &defs) &&
                                     2 == pmix_list_get_size(&defs) &&
                                     NULL != dsched_blockdef_find(&defs, "duo", NULL));
            PMIX_LIST_DESTRUCT(&defs);
        }
        unlink(path);
    }
    CHECK("a missing file is refused",
          PMIX_SUCCESS != parse("file:///nonexistent/dsched-blocks", &defs));
    PMIX_LIST_DESTRUCT(&defs);

    CHECK("the mau must be defined", PMIX_SUCCESS != parse("four:core=4", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("an unknown type is refused", PMIX_SUCCESS != parse("mau:node=1;x:widgets=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("cpu is refused as ambiguous", PMIX_SUCCESS != parse("mau:node=1;x:cpu=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("memory is refused - it is not scheduled",
          PMIX_SUCCESS != parse("mau:node=1;x:memory=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("a name defined twice is refused", PMIX_SUCCESS != parse("mau:node=1;mau:core=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("two nodes in a block are refused", PMIX_SUCCESS != parse("mau:node=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("cores and threads together are refused",
          PMIX_SUCCESS != parse("mau:node=1;x:core=2,hwt=4", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("a package with more besides is refused",
          PMIX_SUCCESS != parse("mau:node=1;x:package=1,gpu=1", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("a count of zero is refused", PMIX_SUCCESS != parse("mau:node=1;x:core=0", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("a count that is not a number is refused",
          PMIX_SUCCESS != parse("mau:node=1;x:core=two", &defs));
    PMIX_LIST_DESTRUCT(&defs);
    CHECK("a bad name is refused", PMIX_SUCCESS != parse("mau:node=1;a b:core=2", &defs));
    PMIX_LIST_DESTRUCT(&defs);
}

static dsched_node_t *make_node(const char *xmlfile, const char *available)
{
    dsched_node_t *node;
    dsched_topology_t *t;
    char path[1024];

    node = PMIX_NEW(dsched_node_t);
    node->name = strdup("unit-test-node");
    node->slots = 32;
    t = PMIX_NEW(dsched_topology_t);
    t->index = 0;
    snprintf(path, sizeof(path), "%s/%s", DSCHED_TEST_TOPOLOGIES, xmlfile);
    if (0 != hwloc_topology_init(&t->topo) || 0 != hwloc_topology_set_xml(t->topo, path) ||
        0 != hwloc_topology_set_io_types_filter(t->topo, HWLOC_TYPE_FILTER_KEEP_IMPORTANT) ||
        0 != hwloc_topology_set_flags(t->topo, HWLOC_TOPOLOGY_FLAG_INCLUDE_DISALLOWED |
                                                   HWLOC_TOPOLOGY_FLAG_IMPORT_SUPPORT) ||
        0 != hwloc_topology_load(t->topo)) {
        fprintf(stderr, "could not load %s\n", path);
        PMIX_RELEASE(t);
        PMIX_RELEASE(node);
        return NULL;
    }
    node->topology = t;
    if (NULL != available) {
        node->available = hwloc_bitmap_alloc();
        hwloc_bitmap_list_sscanf(node->available, available);
    }
    if (PMIX_SUCCESS != dsched_inventory_build(node)) {
        PMIX_RELEASE(node);
        return NULL;
    }
    return node;
}

static int count_type(const dsched_node_t *node, pmix_device_type_t type, int package)
{
    int n, k = 0;

    for (n = 0; n < node->nunits; n++) {
        if (type == node->units[n].type && (0 > package || package == node->units[n].package)) {
            ++k;
        }
    }
    return k;
}

static void release_blocks(pmix_pointer_array_t *a)
{
    int n;
    void *b;

    for (n = 0; n < a->size; n++) {
        if (NULL != (b = pmix_pointer_array_get_item(a, n))) {
            PMIX_RELEASE(b);
        }
    }
    PMIX_DESTRUCT(a);
}

/* how many blocks a definition cuts the node into */
static int cut(dsched_node_t *node, const char *spec, bool span)
{
    pmix_list_t defs;
    pmix_pointer_array_t out;
    dsched_blockdef_t *def;
    char *full;
    int made = -1;

    pmix_asprintf(&full, "mau:node=1;x:%s", spec);
    if (PMIX_SUCCESS == parse(full, &defs)) {
        def = dsched_blockdef_find(&defs, "x", NULL);
        PMIX_CONSTRUCT(&out, pmix_pointer_array_t);
        pmix_pointer_array_init(&out, 8, INT32_MAX, 8);
        made = dsched_blocks_cut(node, def, span, &out);
        release_blocks(&out);
    }
    PMIX_LIST_DESTRUCT(&defs);
    free(full);
    return made;
}

static void test_inventory_and_cutting(void)
{
    dsched_node_t *node;
    int ngpu, n;
    bool pus2 = true;

    fprintf(stdout, "\n-- inventory --\n");
    node = make_node("32em64t-2n8c2t-pci-normalio.xml", NULL);
    CHECK("the node loads", NULL != node);
    if (NULL == node) {
        return;
    }
    CHECK("two packages", 2 == node->npackages);
    CHECK("sixteen cores, eight in each package",
          16 == count_type(node, PMIX_DEVTYPE_CORE, -1) &&
              8 == count_type(node, PMIX_DEVTYPE_CORE, 0) &&
              8 == count_type(node, PMIX_DEVTYPE_CORE, 1));
    for (n = 0; n < node->nunits; n++) {
        if (PMIX_DEVTYPE_CORE == node->units[n].type && 2 != node->units[n].npus) {
            pus2 = false;
        }
    }
    CHECK("each core offers its two threads", pus2);
    ngpu = count_type(node, PMIX_DEVTYPE_GPU, -1);
    fprintf(stdout, "        (%d GPUs, %d NICs, %d block devices)\n", ngpu,
            count_type(node, PMIX_DEVTYPE_NETWORK, -1), count_type(node, PMIX_DEVTYPE_BLOCK, -1));
    CHECK("the 3D controller is a GPU, named by its bus id",
          1 <= ngpu);
    CHECK("the disk is a block device", 1 <= count_type(node, PMIX_DEVTYPE_BLOCK, -1));

    fprintf(stdout, "\n-- cutting --\n");
    CHECK("whole node: one", 1 == cut(node, "node=1", false));
    CHECK("packages: two", 2 == cut(node, "package=1", false));
    CHECK("two packages at a time: one", 1 == cut(node, "package=2", false));
    CHECK("four cores: two in each package", 4 == cut(node, "core=4", false));
    CHECK("three cores: two in each package, two cores of each idle",
          4 == cut(node, "core=3", false));
    CHECK("three cores across packages: five", 5 == cut(node, "core=3", true));
    CHECK("four threads: two cores each", 8 == cut(node, "hwt=4", false));
    CHECK("nine cores fit no package", 0 == cut(node, "core=9", false));
    CHECK("nine cores across packages: one", 1 == cut(node, "core=9", true));
    CHECK("a GPU and four cores: as many as there are GPUs in a package with them",
          0 < cut(node, "gpu=1,core=4", false) && ngpu >= cut(node, "gpu=1,core=4", false));
    PMIX_RELEASE(node);

    /* a node confined to part of itself - as a job holding only some of a
     * node's cpus sees it: PUs 0-7 are one thread of each of the first
     * package's cores */
    fprintf(stdout, "\n-- a node offering part of itself --\n");
    node = make_node("32em64t-2n8c2t-pci-normalio.xml", "0-7");
    CHECK("the confined node loads", NULL != node);
    if (NULL == node) {
        return;
    }
    CHECK("only the first package's cores, one thread each",
          8 == count_type(node, PMIX_DEVTYPE_CORE, 0) &&
              0 == count_type(node, PMIX_DEVTYPE_CORE, 1));
    CHECK("four threads take four cores now", 2 == cut(node, "hwt=4", false));
    CHECK("a package with nothing in it is no block", 1 == cut(node, "package=1", false));
    PMIX_RELEASE(node);
}

static void test_fit_and_free(void)
{
    dsched_node_t *node;
    pmix_list_t defs, user;
    pmix_pointer_array_t out;
    dsched_block_t *whole, *b;
    dsched_session_t *s;
    dsched_blockdef_t *pkg;
    char *error = NULL;
    int n;

    fprintf(stdout, "\n-- fitting a user's blocks --\n");
    node = make_node("32em64t-2n8c2t-pci-normalio.xml", NULL);
    if (NULL == node) {
        failures++;
        return;
    }
    PMIX_CONSTRUCT(&out, pmix_pointer_array_t);
    pmix_pointer_array_init(&out, 8, INT32_MAX, 8);
    (void) dsched_blocks_cut(node, NULL, false, &out);
    whole = (dsched_block_t *) pmix_pointer_array_get_item(&out, 0);
    CHECK("the whole node counts its slots", NULL != whole && 32 == whole->ncpus);

    PMIX_CONSTRUCT(&user, pmix_list_t);
    (void) dsched_blockdefs_parse("mau:node=1;two:core=2;nine:core=9;half:package=1", &user,
                                  &error);
    free(error);
    CHECK("two cores: eight to a node",
          8 == dsched_blocks_fit(whole, dsched_blockdef_find(&user, "two", NULL), false));
    CHECK("nine cores: none, without spanning",
          0 == dsched_blocks_fit(whole, dsched_blockdef_find(&user, "nine", NULL), false));
    CHECK("nine cores: one, spanning",
          1 == dsched_blocks_fit(whole, dsched_blockdef_find(&user, "nine", NULL), true));
    CHECK("a package: two to a node",
          2 == dsched_blocks_fit(whole, dsched_blockdef_find(&user, "half", NULL), false));

    /* a package block fits one package, and no node */
    PMIX_CONSTRUCT(&defs, pmix_list_t);
    (void) dsched_blockdefs_parse("mau:package=1", &defs, &error);
    free(error);
    pkg = dsched_blockdef_find(&defs, "mau", NULL);
    (void) dsched_blocks_cut(node, pkg, false, &out);
    b = (dsched_block_t *) pmix_pointer_array_get_item(&out, 1);
    CHECK("a package block holds its package", NULL != b && 0 == b->package && 8 == b->ncpus);
    CHECK("a package block fits four two-core blocks",
          4 == dsched_blocks_fit(b, dsched_blockdef_find(&user, "two", NULL), false));
    CHECK("a package block fits no node",
          0 == dsched_blocks_fit(b, dsched_blockdef_find(&user, "mau", NULL), false));

    fprintf(stdout, "\n-- free --\n");
    CHECK("all free to start", dsched_block_free(whole) && dsched_block_free(b));
    s = PMIX_NEW(dsched_session_t);
    for (n = 0; n < b->nunits; n++) {
        node->units[b->units[n]].session = s;
        node->nallocated++;
    }
    CHECK("a held package is not free", !dsched_block_free(b));
    CHECK("nor is the node it is in", !dsched_block_free(whole));
    b = (dsched_block_t *) pmix_pointer_array_get_item(&out, 2);
    CHECK("the other package is", NULL != b && 1 == b->package && dsched_block_free(b));
    node->session = s;
    CHECK("a node held whole frees nothing in it", NULL != b && !dsched_block_free(b));
    node->session = NULL;
    PMIX_RELEASE(s);

    release_blocks(&out);
    PMIX_LIST_DESTRUCT(&user);
    PMIX_LIST_DESTRUCT(&defs);
    PMIX_RELEASE(node);
}

int main(void)
{
    pmix_proc_t me;
    pmix_info_t info;
    pmix_status_t rc;

    PMIX_INFO_LOAD(&info, PMIX_TOOL_DO_NOT_CONNECT, NULL, PMIX_BOOL);
    rc = PMIx_tool_init(&me, &info, 1);
    PMIX_INFO_DESTRUCT(&info);
    if (PMIX_SUCCESS != rc) {
        fprintf(stderr, "PMIx_tool_init failed: %s\n", PMIx_Error_string(rc));
        return 1;
    }
    test_parse();
    test_inventory_and_cutting();
    test_fit_and_free();
    PMIx_tool_finalize();
    fprintf(stdout, "\n%s: %d failure%s\n", (0 == failures) ? "PASSED" : "FAILED", failures,
            (1 == failures) ? "" : "s");
    return (0 == failures) ? 0 : 1;
}
