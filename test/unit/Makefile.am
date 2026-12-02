#
# Copyright (c) 2026      Nanook Consulting  All rights reserved.
# $COPYRIGHT$
#
# Additional copyrights may follow
#
# $HEADER$
#

include $(top_srcdir)/Makefile.dsched-rules

AM_CPPFLAGS = -DDSCHED_TEST_TOPOLOGIES="\"$(abs_srcdir)/topologies\""
AM_LDFLAGS = $(dsched_hwloc_LDFLAGS) $(dsched_libevent_LDFLAGS) $(dsched_pmix_LDFLAGS)
LDADD = \
    $(top_builddir)/src/libdsched.la \
    $(dsched_libevent_LIBS) \
    $(dsched_hwloc_LIBS) \
    $(dsched_pmix_LIBS)

check_PROGRAMS = test_blocks test_time test_state
TESTS = $(check_PROGRAMS)

test_blocks_SOURCES = test_blocks.c
test_time_SOURCES = test_time.c
test_state_SOURCES = test_state.c

EXTRA_DIST = \
    topologies/README.md \
    topologies/32em64t-2n8c2t-pci-normalio.xml
