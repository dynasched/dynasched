.. _label-requesting-allocations:

Requesting and managing allocations
===================================

This chapter is for anyone whose code asks ``dsched`` for resources: an
application that grows and shrinks, a workflow engine, a launcher, or a
tool. It follows an allocation through its life - asking for it,
growing it, changing its time, giving it back - and shows the PMIx
calls for each step, with code from the example programs in
``examples/``, which ``make check`` builds.

Everything here is standard PMIx. ``dsched`` has no API of its own: an
allocation is asked for with ``PMIx_Allocation_request()``, and the
directive passed to it says what is wanted done.

.. contents:: On this page
   :local:
   :depth: 1


Two ways to reach dsched
------------------------

A request reaches ``dsched`` by one of two routes, and the route
decides what the allocation is for.

**Through a DVM.** A process or a tool asks a DVM's controller, and
the request goes up the chain of controllers to the backbone
controller, which passes it to ``dsched`` (see
:ref:`label-overview-fit`). This is the route for an allocation that a
DVM will run work in: an application growing, a launcher asking for
the resources to run a job on, or a tool setting up an allocation for
jobs to run in later. A process running under the DVM asks its own
PMIx server, which is part of the DVM. A tool connects to the DVM's
controller and asks it - with PRRTE, to the URI that
``prte --report-uri`` wrote, as the :ref:`quick start
<label-quickstart>` does. Tools should not go around the DVM to reach
``dsched``.

**Directly.** A tool connects to ``dsched`` itself and asks. That is
the route for standing up a new DVM, since there is not yet one to ask
through. How the backbone carries such a grant out depends on how it
runs:

* **A backbone running as an ordinary user,** as for development and
  testing, is itself the DVM. The session is made inside it, and jobs
  are run there with ``prun --alloc-id``, as for any other session.
* **A privileged backbone** is to start a new primary DVM on the
  granted resources, as the allocation's user, for every grant. That
  is not implemented yet.

A job that a direct request brings with it is a *batch job*: the tool
that asked is not connected to the DVM that runs it, so there is no
one to send its output to (see `How long an allocation lasts`_).

Either way, the request is the same, and so is the answer. What
differs is what the runtime does with the allocation afterwards;
:ref:`label-working-with-the-runtime` describes both from the
runtime's side.

**Connecting.** A tool connects to the server it asks with
``PMIx_tool_init()``. The examples connect to whichever server's URI
they are given - the DVM controller's, or ``dsched``'s - and name
themselves, which ``dsched`` requires of a tool that connects to it
directly (``PMIX_TOOL_NSPACE`` and ``PMIX_TOOL_RANK``):

.. literalinclude:: ../examples/examples.h
   :language: c
   :start-after: // [connect]
   :end-before: // [/connect]
   :dedent: 4

A tool asking ``dsched`` directly finds it in one of these ways:

* ``PMIX_CONNECT_TO_SCHEDULER``: the scheduler on the tool's host,
  which PMIx advertises there;
* ``PMIX_SERVER_URI``: the URI that ``dsched --report-uri`` wrote;
* ``PMIX_SERVER_PIDINFO`` or ``PMIX_SERVER_NSPACE``: a particular
  ``dsched``, by its pid or its namespace.

**Who you are.** ``dsched`` knows your user and group from PMIx, as the
server you connected to established them. A controller passing your
request on passes them on unchanged, and ``dsched``'s PMIx keeps them
when the controller runs as root or as ``dsched``'s own user; from a
controller running as any other user, the request is that controller's
own. An allocation belongs to the user who asked for
it, or to the one the request names with ``PMIX_ALLOC_UID`` and
``PMIX_ALLOC_GID``. Only that user, or root, may extend it, release it,
or cancel a request for it. Running jobs in it is a little wider: with
PRRTE, members of the group a request names with ``PMIX_ALLOC_GID`` may
run jobs in the allocation too, but may not change or release it.


Asking for an allocation
------------------------

A new allocation is ``PMIX_ALLOC_NEW``, with attributes that say what
is wanted. ``alloc_new`` builds its request like this:

.. literalinclude:: ../examples/alloc_new.c
   :language: c
   :start-after: // [request]
   :end-before: // [/request]
   :dedent: 4

**What to ask for.** ``dsched`` grants only whole *resource blocks*.
By default the block it hands out - its *minimum allocatable unit* - is
one whole node; a site can make it smaller (see
:ref:`label-working-with-the-runtime`). Ask for:

``PMIX_ALLOC_NUM_NODES``
   That many whole nodes.

``PMIX_ALLOC_NUM_CPUS``
   That many cpus, granted as enough blocks of the minimum allocatable
   unit to hold that many cores (a whole node counts its slots). With
   ``PMIX_ALLOC_NUM_NODES`` too, that many of the nodes with the most
   slots.

``PMIX_ALLOC_RES_BLOCK`` and ``PMIX_ALLOC_NUM_BLOCKS``
   That many blocks - one, if no number is given - of a definition: the
   site's, or one of your own (see `Your own resource blocks`_). A
   request for blocks may not also ask for nodes or cpus.

``PMIX_ALLOC_NODE_LIST``
   The hosts to choose from, comma-delimited or as a PMIx regex. Asking
   for nothing else, the request is for all of them, whole.

``PMIX_ALLOC_EXCLUDE``
   Hosts never to be given.

A new request has to ask for nodes, cpus, memory or blocks: one that
asks for none of these - only for hosts to leave out, say - is refused
with ``PMIX_ERR_BAD_PARAM``.

**How long.** ``PMIX_ALLOC_TIME`` is how long the allocation may run,
as ``[[[[months:]days:]hours:]minutes:]seconds``: ``90`` and ``1:30``
are both a minute and a half, and a month is 30 days. The runtime
enforces it: at the limit it ends the allocation. With no time given,
the allocation has the site's default limit, if the site sets one
(``dsched_default_time_limit``, in the same format), and otherwise none.
A query for ``PMIX_QUERY_DEFAULT_ALLOC_TIME`` returns it. An allocation
that brings its job is given no default: it lasts as long as the job. `Time limits`_ describes how to change it later.

**With its job.** A request may bring the job the allocation is for:
``PMIX_SESSION_APP``, an array of ``pmix_app_t``, and optionally
``PMIX_SESSION_JOB``, an array of ``pmix_info_t`` with the job's own
attributes. ``dsched`` does not read them. It passes them on to the
runtime with the grant, and the runtime starts the job in the
allocation as it makes it. The allocation then lasts as long as the
job: it ends when the job does, and needs no release. The requester
may leave once it has its answer. A job brought on a request made
directly to ``dsched`` is a batch job, whose output goes to files (see
`How long an allocation lasts`_). ``PMIX_SESSION_JOB`` without
``PMIX_SESSION_APP``, or either one on any request but a new
allocation, is refused with ``PMIX_ERR_BAD_PARAM``.

**When it ends.** ``PMIX_ALLOC_INHERITANCE`` on a new allocation says
what becomes of its nodes when the allocation ends: whether they go
back to the scheduler, or stay with the runtime's own pool.
``dsched`` does not read it. It passes it on to the runtime with the
grant, which applies it - from the start, so it holds even for an
allocation whose job ends before the requester has its answer. A value
of the wrong type is refused with ``PMIX_ERR_BAD_PARAM``. On a request
through a DVM, naming it also ties the allocation to its requester;
`How long an allocation lasts`_ has the details.

**Retries.** Give a request a name of your own with
``PMIX_ALLOC_REQ_ID``. A request that repeats one already made - the
same user and the same request id, as a retry after a lost answer
would - is that request, and is never granted twice: it is given the
first one's answer, and waits for it if the first one is still waiting.

**Not yet scheduled.** A request naming specific cpus or memory
(``PMIX_ALLOC_CPU_LIST``, ``PMIX_ALLOC_NUM_CPU_LIST``,
``PMIX_ALLOC_MEM_SIZE``) is refused with ``PMIX_ERR_NOT_SUPPORTED``,
rather than granted without them. ``dsched`` accepts the other standard
attributes, such as ``PMIX_ALLOC_QUEUE`` and ``PMIX_ALLOC_BEGIN``, but
does not act on them yet, and says so in its output.


What comes back
---------------

``PMIx_Allocation_request()`` returns once the request is decided -
which may mean waiting for resources to come free. A grant returns
``PMIX_SUCCESS``, with:

``PMIX_ALLOC_ID``
   The allocation's id, which ``dsched`` assigns. Everything you do with
   the allocation afterwards names it by this.

``PMIX_SESSION_ID``
   The id of the session the runtime runs it as.

``PMIX_ALLOC_NODE_LIST``
   The hosts granted, comma-delimited.

``PMIX_ALLOC_NUM_NODES``, ``PMIX_ALLOC_NUM_CPUS``
   How many hosts, and how many cpus the blocks granted count.

``PMIX_ALLOC_NODE_RESOURCES``
   What was granted on each host: its name and, for a host not granted
   whole, the processing units (``PMIX_ALLOC_CPUSET``) and devices
   (``PMIX_ALLOC_DEVICES``, by PCI bus id) granted there.

``PMIX_ALLOC_REQ_ID``, ``PMIX_ALLOC_UID``, ``PMIX_ALLOC_GID``
   Each as the request gave it, if it did.

``PMIX_NSPACE``
   The namespace of the job the request brought, as the runtime started
   it, if the request brought one and the runtime named it.

With a runtime attached, the answer comes only once the runtime has
started the session; if the runtime refuses, nothing was granted, and
the answer is the runtime's error.

A refusal returns the reason:

.. list-table::
   :header-rows: 1
   :widths: 35 65

   * - Status
     - Why
   * - ``PMIX_ERR_OUT_OF_RESOURCE``
     - It could not be met even with every block free, so it never
       will be.
   * - ``PMIX_ERR_NOT_FOUND``
     - It names a host ``dsched`` does not hold, or a block nobody
       defined.
   * - ``PMIX_ERR_BAD_PARAM``
     - An attribute has the wrong type or form - a time that is not a
       time, say - or the request asks for things that cannot go
       together.
   * - ``PMIX_ERR_NOT_SUPPORTED``
     - It asks for something ``dsched`` cannot do yet.
   * - ``PMIX_ERR_NO_PERMISSIONS``
     - It acts on an allocation that is not the requester's.
   * - ``PMIX_ERR_JOB_CANCELED``
     - It was cancelled while it waited (see `Cancelling a request`_).


How long an allocation lasts
----------------------------

What ends an allocation depends on what it was asked for:

.. list-table::
   :header-rows: 1
   :widths: 45 55

   * - The request
     - The allocation lasts
   * - A new allocation (``PMIX_ALLOC_NEW``)
     - Until it is released, or its time limit runs out. It does not
       end with the process or tool that asked for it.
   * - A new allocation with its job (``PMIX_SESSION_APP``)
     - As long as the job.
   * - A spawn with an allocation of its own (``PMIX_SPAWN_ALLOC``)
     - As long as the spawned job.

The runtime enforces all three: it ends the session when the job ends
or the limit runs out, and then tells ``dsched`` its resources are
free (see :ref:`label-working-with-the-runtime`).

**Asking and leaving.** Because an allocation does not end with its
requester, a tool can ask for one, take its answer, and leave: the
allocation stands for jobs to run in later, with
``prun --alloc-id``, until something releases it or its time runs out.
The same goes for an allocation with its job: the requester may leave
once it has its answer, and the job runs on. A plain allocation with
no time limit, though, is held until someone releases it; a site can
give every such allocation a limit with ``dsched_default_time_limit``
(see `Asking for an allocation`_).

**Tying it to the requester.** A request through a DVM can ask for the
older behaviour instead, an allocation that ends when the process that
asked for it does, in any of these ways:

* ``PMIX_ALLOC_CHILD_SEP`` given as false;
* ``PMIX_SESSION_SEP`` given as false;
* ``PMIX_ALLOC_INHERITANCE`` naming what becomes of the nodes when the
  requester ends, with no ``PMIX_ALLOC_CHILD_SEP`` to say otherwise.

``PMIX_ALLOC_CHILD_SEP`` given as true keeps the allocation separate,
whatever else the request says.

**What becomes of its nodes.** When an allocation ends,
``PMIX_ALLOC_INHERITANCE`` decides where its nodes go:

* ``PMIX_ALLOC_INHERIT_NONE`` or ``PMIX_ALLOC_INHERIT_CHILD``: back to
  the scheduler, which means the runtime first shrinks them out of its
  DVM;
* by default, and with ``PMIX_ALLOC_INHERIT_DEFAULT`` or
  ``PMIX_ALLOC_INHERIT_CHILD_DEFAULT``: into the DVM's general pool,
  where its daemons stay, and the scheduler is told they are free.

**A batch job.** A job that a request made directly to ``dsched``
brings with it runs in a DVM the requester never connected to, so
there is nowhere to send its output. With PRRTE, such a job's
standard input is empty, and its output goes to files: where its
``PMIX_SESSION_JOB`` directives say (``PMIX_OUTPUT_TO_FILE`` or
``PMIX_OUTPUT_TO_DIRECTORY``), and otherwise to
``prte.<namespace>.<rank>.out`` and ``.err`` in the job's working
directory, or its owner's home directory if it has none. The stem
``prte`` is PRRTE's ``prte_pmix_batch_output`` MCA parameter. A job
asked for through a DVM is not a batch job: its requester is connected
to the DVM, and can have the job's output forwarded to it with
``PMIx_IOF_pull()``.


Not waiting for the answer
--------------------------

A request with ``PMIX_ALLOC_NOT_WAITING`` is answered ``PMIX_SUCCESS``
as soon as it has been accepted, with the ``PMIX_ALLOC_ID`` it will be
granted under (and its ``PMIX_ALLOC_REQ_ID``), and is scheduled
afterwards. That suits a tool that queues work and goes away, or a
requester with nothing to do until the resources are there:

.. code-block:: sh

   $ examples/alloc_new --uri prte.uri --nodes 2 --req-id nightly --no-wait
   accepted; it will be granted as:
   allocation id: dsched-myhost-12345.2
   request id:    nightly

To find out later what it was granted, ask ``dsched`` for its
allocation with ``PMIx_Query_info()`` and ``PMIX_QUERY_ALLOCATION``.
Every node allocated whole shows the ``PMIX_ALLOC_ID`` it is in, and
the request id it was asked for under:

.. literalinclude:: ../examples/alloc_show.c
   :language: c
   :start-after: // [query]
   :end-before: // [/query]
   :dedent: 4

.. code-block:: sh

   $ examples/alloc_show --uri dsched.uri
   node1                    8 slots  dsched-myhost-12345.2 nightly
   node2                    8 slots  dsched-myhost-12345.2 nightly
   node3                    8 slots  -

A request made directly to ``dsched`` that waits for its answer
belongs to its connection: a requester that disconnects while it waits
takes its request with it.


How requests are decided
------------------------

Requests wait in a queue, and ``dsched`` decides them in scheduling
cycles: whenever a request arrives, resources come free, or a request
leaves the queue. Which waiting request is granted what is up to the
scheduler ``dsched`` runs. The one it ships, ``fifo``, takes them
strictly in order:

* a request to grow a running allocation goes ahead of every request
  for a new one, behind any earlier growth;
* otherwise, requests are taken in the order they arrived;
* the oldest is granted as soon as the free resources meet it, and none
  behind it is granted before it;
* a request that could not be met even with every block free is
  refused at once, rather than left to hold up the queue.

A resource is free only once the runtime has given it back. Releasing
an allocation, or its time running out, starts that; the resources go
to waiting requests when the runtime reports them returned, which may
be a little later. `Giving resources back`_ says more.


Your own resource blocks
------------------------

A requester can define resource blocks of its own with
``PMIx_Resource_block()``, and then ask for them by name, as for the
site's:

.. literalinclude:: ../examples/alloc_block.c
   :language: c
   :start-after: // [define]
   :end-before: // [/define]
   :dedent: 4

.. literalinclude:: ../examples/alloc_block.c
   :language: c
   :start-after: // [request]
   :end-before: // [/request]
   :dedent: 4

A definition counts devices by type (``PMIX_DEVTYPE_CORE``,
``PMIX_DEVTYPE_GPU``, and so on), by the same rules as the site's
blocks. A block is granted as the blocks of the minimum allocatable
unit that hold it, since only whole units are allocated - so with the
default unit, a whole node.

**Whose it is.** A block's name belongs to the session of whoever
defined it. A job's controller says which session the job runs in, so
every job in one session sees the same blocks, and jobs in different
sessions can use one name for different things. A requester in no
session of ``dsched``'s - a tool, or a job in the DVM's default
session - keeps its blocks under its own namespace, which is why
``alloc_block`` defines its block and asks for it in one run. A
session's blocks go when the session ends.

**The directives:**

``PMIX_RESOURCE_BLOCK_DEFINE``
   Define a block. A name the site already uses, or you already
   defined, is ``PMIX_ERR_EXISTS``.

``PMIX_RESOURCE_BLOCK_EXTEND``, ``PMIX_RESOURCE_BLOCK_REMOVE``
   Add to or take from its counts. A type taken to zero leaves the
   block.

``PMIX_RESOURCE_BLOCK_DELETE``
   Delete it. A request already waiting for blocks of it is not
   affected.

A block that is not defined is ``PMIX_ERR_NOT_FOUND``.

**What you can ask about.** With ``PMIx_Query_info()``:

* ``PMIX_QUERY_MIN_ALLOC_UNIT``: the minimum allocatable unit, as an
  array of ``pmix_resource_unit_t``;
* ``PMIX_QUERY_RES_BLOCKS``: the names of the site's blocks and of
  your own;
* ``PMIX_QUERY_RES_BLOCK_DEF``: what the block a
  ``PMIX_ALLOC_RES_BLOCK`` qualifier names holds;
* ``PMIX_QUERY_DEFAULT_ALLOC_TIME``: the time limit a new allocation is
  given when it names none, in the format of ``PMIX_ALLOC_TIME`` - an
  empty string when there is no default. ``dsched`` answers it when it
  is built against a PMIx that defines the key.


Growing an allocation
---------------------

``PMIX_ALLOC_EXTEND`` asks for more resources for an allocation, more
time, or both:

.. literalinclude:: ../examples/alloc_extend.c
   :language: c
   :start-after: // [request]
   :end-before: // [/request]
   :dedent: 4

**Which allocation.** The one ``PMIX_ALLOC_ID`` names - or, naming
none, the requester's own: the session it runs in, which its controller
says. A requester in no session of ``dsched``'s must name one.

**More resources** are asked for as a new allocation's are, and
scheduled like one, except that growth goes ahead of every new
allocation: a running job's growth comes first. The answer is that of a
grant, describing only what the extension added. With a runtime
attached, the runtime is told to extend the session, and the answer
comes once it has; if the runtime refuses, the extension is undone, and
the answer is its error. An allocation that ends while an extension
waits answers it ``PMIX_ERR_NOT_FOUND``.

**More time** alone is granted at once. See `Time limits`_.

An extension that asks for neither is ``PMIX_ERR_BAD_PARAM``.


Time limits
-----------

An allocation's time limit can be lengthened, shortened or set outright
while it runs:

.. list-table::
   :header-rows: 1
   :widths: 40 60

   * - Request
     - Effect
   * - ``PMIX_ALLOC_EXTEND`` with ``PMIX_ALLOC_TIME``
     - Adds that much to what the limit has left.
   * - ``PMIX_ALLOC_RELEASE`` with ``PMIX_ALLOC_TIME``
     - Takes that much off what the limit has left.
   * - either, with ``PMIX_ALLOC_TIME_LIMIT``
     - Sets the limit to that much, counted from now - longer or
       shorter.

For example, against an allocation granted for ten minutes:

.. code-block:: sh

   $ examples/alloc_extend  --uri prte.uri --id $ID --time 5:00         # 15 minutes left
   $ examples/alloc_release --uri prte.uri --id $ID --time 1:00         # 14
   $ examples/alloc_extend  --uri prte.uri --id $ID --time-limit 30:00  # 30

A request may give ``PMIX_ALLOC_TIME`` or ``PMIX_ALLOC_TIME_LIMIT``, not
both, and a new allocation cannot set a limit it does not have yet. An
allocation with no limit keeps none when time is added or taken. Time
taken down to nothing, or a limit set to nothing, ends the allocation
now. With a runtime attached, the runtime is told the new limit, and
the answer comes once it has applied it.

``PMIX_ALLOC_TIME_LIMIT`` is in PMIx only from the version that defines
it. Giving time back to an allocation the runtime runs needs a PMIx
that defines ``PMIX_SESSION_REDUCE``: a ``dsched`` built against one
that does not refuses it with ``PMIX_ERR_NOT_SUPPORTED``.


Giving resources back
---------------------

``PMIX_ALLOC_RELEASE`` gives back an allocation, some of its nodes, or
some of its time:

.. literalinclude:: ../examples/alloc_release.c
   :language: c
   :start-after: // [request]
   :end-before: // [/request]
   :dedent: 4

**All of it.** Name the allocation with ``PMIX_ALLOC_ID`` (or by its
session, ``PMIX_SESSION_ID``).

**Some of its nodes.** Name them too, with ``PMIX_ALLOC_NODE_LIST``;
the allocation goes on with the rest. A request that names nodes and no
allocation releases each node from the allocation holding it, if every
one of those allocations is the requester's. A host that is not in the
allocation is ``PMIX_ERR_BAD_PARAM``, and an allocation ``dsched``
does not hold is ``PMIX_ERR_NOT_FOUND``; in either case nothing is
released.

**Some of its time.** See `Time limits`_. A release of time never
releases the whole allocation.

**When it is free.** A released resource is free for others only once
the runtime has given it back: its jobs and daemons may still be on it.
So ``dsched`` holds it until the runtime reports it returned, and only
then grants it again. The release itself is answered first:

* a release passed on by your DVM's controller is answered at once, and
  the controller acts on the answer;
* a release made directly is one the runtime has not heard of, so
  ``dsched`` tells the runtime to end the session or to release those
  nodes, and answers once it has.


Cancelling a request
--------------------

``PMIX_ALLOC_REQ_CANCEL`` withdraws a request that is still waiting:

.. literalinclude:: ../examples/alloc_cancel.c
   :language: c
   :start-after: // [request]
   :end-before: // [/request]
   :dedent: 4

* By ``PMIX_ALLOC_REQ_ID``: the request your user made under that id.
  An id the user made several requests under is ``PMIX_ERR_BAD_PARAM``.
* By ``PMIX_ALLOC_ID``: every request waiting under that allocation id -
  a new allocation that was told the id it will be granted under, or an
  extension of the allocation with that id.

The cancelled request, if its requester is waiting, is answered
``PMIX_ERR_JOB_CANCELED``, and the cancel ``PMIX_SUCCESS``. A request
already granted is not cancelled but must be released: the cancel is
answered ``PMIX_ERR_EXISTS``, with the ``PMIX_ALLOC_ID`` to release.
Nothing waiting or granted under the name is ``PMIX_ERR_NOT_FOUND``.

.. code-block:: sh

   $ examples/alloc_cancel --uri prte.uri --req-id nightly
   cancel: PMIX_SUCCESS


Asking dsched about its resources
---------------------------------

Besides the allocation and the block queries above, a tool can ask
``dsched`` with ``PMIx_Query_info()`` for one node's topology:
``PMIX_HWLOC_XML_V1`` or ``PMIX_HWLOC_XML_V2``, as hwloc XML in that
version's format, with the node named by a ``PMIX_HOSTNAME`` or
``PMIX_NODEID`` qualifier.

``PMIX_QUERY_ALLOCATION`` describes each node as a ``PMIX_NODE_INFO``
array of its name, any aliases, its slots (``PMIX_NUM_SLOTS``), the
index of its topology, the processing units it offers
(``PMIX_AVAIL_CPUSET``), how it differs from its topology
(``PMIX_TOPOLOGY_DIFF``) and - for a node allocated whole - the
allocation's ``PMIX_ALLOC_ID`` and ``PMIX_ALLOC_REQ_ID``. Each topology
follows, as a ``PMIX_TOPOLOGY_INFO`` array of the topology and its
index.

A query that answers every key it names returns ``PMIX_SUCCESS``; one
that answers some of them, ``PMIX_ERR_PARTIAL_SUCCESS``, with what it
found; one that answers none, ``PMIX_ERR_NOT_FOUND``.


What is not there yet
---------------------

DynaSched is under development, and :ref:`dynasched(7)
<man7-dynasched>` keeps the current status. Of what this chapter
describes:

* lending and reacquiring resources (the ``PMIX_ALLOC_REAQUIRE``
  directive, and ``PMIX_ALLOC_LEND``) are not supported: the directive
  is refused with ``PMIX_ERR_NOT_SUPPORTED``;
* queues, preemption, dependencies and deferred starts are accepted but
  not acted on, and memory is not scheduled;
* a time limit is applied as asked, or as the site's default when none
  is asked; there is no longest;
* PRRTE gives a session whole nodes only, so a minimum allocatable unit
  smaller than a node cannot yet be granted to it.
* a request made directly to ``dsched`` is granted as a session in the
  backbone, whichever way the backbone runs; starting a new primary DVM
  for it under a privileged backbone is not implemented yet.
