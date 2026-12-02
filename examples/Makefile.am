#
# Copyright (c) 2026      Nanook Consulting  All rights reserved.
# $COPYRIGHT$
#
# Additional copyrights may follow
#
# $HEADER$
#

# Example programs the manual walks through. They are built by
# "make check", so that the code the manual shows always compiles, and
# are not installed. They use PMIx's public API only, as an application
# or tool would, and so link against PMIx alone.

AM_LDFLAGS = $(dsched_pmix_LDFLAGS)
LDADD = $(dsched_pmix_LIBS)

check_PROGRAMS = \
    alloc_new \
    alloc_release \
    alloc_extend \
    alloc_cancel \
    alloc_show \
    alloc_block

noinst_HEADERS = examples.h

alloc_new_SOURCES = alloc_new.c
alloc_release_SOURCES = alloc_release.c
alloc_extend_SOURCES = alloc_extend.c
alloc_cancel_SOURCES = alloc_cancel.c
alloc_show_SOURCES = alloc_show.c
alloc_block_SOURCES = alloc_block.c
