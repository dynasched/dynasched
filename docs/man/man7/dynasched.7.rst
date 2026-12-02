.. _man7-dynasched:

dynasched
=========

.. include_body

dynasched |mdash| The DynaSched dynamic scheduler


DESCRIPTION
-----------

DynaSched is a resource scheduler for HPC systems, built on PMIx. It
has no protocol of its own: the scheduler is a PMIx server in the
scheduler role, and whatever asks it for resources does so through the
standard PMIx APIs, as a PMIx tool. A resource manager, a launcher, a
workflow engine or a user's own program can make an allocation request
without knowing anything about DynaSched beyond where to find it.

DynaSched is written for *dynamic* scheduling: requests can arrive at
any time, from running jobs as well as from users, and the scheduler
is built to revise its schedule as they do. Its scheduling logic is in
plugins, so the algorithm, the ordering of pending requests and the
metrics used to judge an allocation can each be replaced without
touching the rest.

.. important::

   DynaSched is under development. This release allocates whole nodes,
   first in first out, and much else a scheduler does is not there yet.
   See `CURRENT STATUS`_ before relying on any of the behavior described
   here.


THE PROGRAMS
------------

:ref:`dsched(1) <man1-dsched>`
   The scheduler daemon. Everything else on this page is about what
   ``dsched`` does.

:ref:`dsterm(1) <man1-dsterm>`
   Stops a running ``dsched``, in an orderly way.

:ref:`dsched-info(1) <man1-dsched-info>`
   Reports how DynaSched was built and installed, which plugins it
   has, and the MCA parameters they take.


HOW THE PIECES FIT TOGETHER
---------------------------

A system running DynaSched has three kinds of PMIx process:

* **The scheduler**, ``dsched``, which decides which resources each
  request gets.

* **The system controller**, which owns and runs the resources: it
  starts jobs on the nodes the scheduler allocates, and tells the
  scheduler about the system and what happens on it. A PRRTE DVM run
  as the system controller is one. There is at most one per system.

* **Tools**: any other process that talks to the scheduler, from a
  command such as :ref:`dsterm(1) <man1-dsterm>` to a running job that
  wants more resources.

When ``dsched`` starts, it connects to the system controller, if one is
running: the one named by its ``--controller`` option, or else one PMIx
finds on the local host. A system controller started after ``dsched``
connects to it instead. Either way, ``dsched`` and the controller each
know the other once both are up.

The nodes ``dsched`` allocates are the controller's: it asks the
controller for the nodes in its DVM, with their slots. ``dsched`` has
no source of nodes of its own - the backbone owns the inventory - so
without a controller it has none. :ref:`dsched(1) <man1-dsched>`
describes how the pool is built.

A PRRTE DVM uses ``dsched`` for its allocations when it is started with
``ras_pmix_system_scheduler`` set, and grants them to its jobs only in
elastic mode (``prte_elastic_mode``). Its users then ask the DVM, which
asks ``dsched`` on their behalf and applies the answer.

PMIx advertises ``dsched`` on its host, so tools need not be told where
it is. PMIx writes the rendezvous files it uses for a scheduler: one
that a tool asking for *the* scheduler (``PMIX_CONNECT_TO_SCHEDULER``)
finds, and one each by ``dsched``'s pid and by its namespace, for a tool
pointed at a particular scheduler with ``PMIX_SERVER_PIDINFO`` or
``PMIX_SERVER_NSPACE``. A ``dsched`` run with ``--report-uri`` also
writes its PMIx URI where it is told, for a tool pointed at it with
``PMIX_SERVER_URI``.

``dsched`` takes the PMIx namespace ``dsched-<host>-<pid>``, with rank 0,
unless its environment names another (see :ref:`dsched(1)
<man1-dsched>`).


REQUESTS
--------

``dsched`` answers five kinds of PMIx request.

Allocation requests
^^^^^^^^^^^^^^^^^^^

A tool asks for resources with ``PMIx_Allocation_request()``, naming
what it wants done by the directive it passes:

``PMIX_ALLOC_NEW``
   A new allocation. ``dsched`` queues the request and answers it when
   it is granted or refused - see `HOW A REQUEST IS SCHEDULED`_. Only
   whole resource blocks are granted (see `RESOURCE BLOCKS`_). These
   attributes decide what:

   * ``PMIX_ALLOC_NUM_NODES``: the number of whole nodes;
   * ``PMIX_ALLOC_NUM_CPUS``: the number of cpus - granted as blocks of
     the minimum allocatable unit, enough to hold that many cores (a
     whole node counts its slots);
   * ``PMIX_ALLOC_RES_BLOCK`` and ``PMIX_ALLOC_NUM_BLOCKS``: that many
     blocks (one, if the number is not given) of a definition - the
     site's, or one the requester defined with ``PMIx_Resource_block()``.
     A requester's own blocks are granted as the blocks of the minimum
     allocatable unit that hold them. A request for blocks may not also
     ask for nodes or cpus;
   * ``PMIX_ALLOC_NODE_LIST``: the hosts to choose from, as a
     comma-delimited list or a PMIx regex - with neither nodes nor cpus
     nor blocks asked for, the request is for all of them, whole;
   * ``PMIX_ALLOC_EXCLUDE``: hosts never to grant it.

   With none of these, the request is for one block of the minimum
   allocatable unit. A request naming a host ``dsched`` does not hold,
   or a block nobody has defined, is refused with
   ``PMIX_ERR_NOT_FOUND``, and one that could not be met even with every
   block free is refused with ``PMIX_ERR_OUT_OF_RESOURCE``.

   A request that names specific cpus or memory
   (``PMIX_ALLOC_CPU_LIST``, ``PMIX_ALLOC_NUM_CPU_LIST``,
   ``PMIX_ALLOC_MEM_SIZE``) is refused with ``PMIX_ERR_NOT_SUPPORTED``:
   those are not scheduled yet.

   ``PMIX_ALLOC_TIME`` says how long the allocation may run, as
   ``[[[[months:]days:]hours:]minutes:]seconds`` - so ``90`` and
   ``1:30`` are both a minute and a half, and a month is 30 days. It is
   passed to the system controller with the session, and the controller
   enforces it: at the limit it ends the session, and reports it
   complete. A time that is not of that form is refused with
   ``PMIX_ERR_BAD_PARAM``. There is no default limit, and no longest
   one, yet.

   A request that repeats one already made - the same user and the same
   ``PMIX_ALLOC_REQ_ID``, as a retry would - is that request, and is
   never granted twice: it is given the first one's answer, waiting for
   it if the first one is still waiting - for a decision, or for the
   controller to instantiate its grant.

   A grant is carried out by the runtime that is to run the session.
   With a system controller attached, ``dsched`` directs it to
   instantiate the session with ``PMIx_Session_control()``
   (``PMIX_SESSION_INSTANTIATE``), giving:

   * the session's id, which is ``dsched``'s;
   * ``PMIX_SESSION_RESOURCES``: the hosts granted
     (``PMIX_ALLOC_NODE_LIST``) and what was granted on each
     (``PMIX_ALLOC_NODE_RESOURCES``);
   * ``PMIX_ALLOC_ID``, and ``PMIX_ALLOC_REQ_ID`` if the request gave
     one;
   * ``PMIX_ALLOC_UID`` and ``PMIX_ALLOC_GID``: whom it belongs to -
     whom the request asked for, else the requester;
   * ``PMIX_REQUESTOR``: the requester, so that a controller that
     passed the request on can finish it.

   The requester is answered once the controller has instantiated the
   session; if the controller refuses, the grant is undone and the
   requester is given the controller's error. The answer tells the
   requester what it was granted - it is not what makes the session.
   With no controller there is no runtime to direct, and the answer is
   all there is.

   A grant is answered ``PMIX_SUCCESS``, with:

   * ``PMIX_ALLOC_ID``: the allocation's id, which ``dsched`` assigns,
     and which a release names;
   * ``PMIX_SESSION_ID``: the session's id;
   * ``PMIX_ALLOC_NODE_LIST``: the hosts granted, comma-delimited;
   * ``PMIX_ALLOC_NUM_NODES`` and ``PMIX_ALLOC_NUM_CPUS``: how many
     hosts, and how many cpus the blocks granted count;
   * ``PMIX_ALLOC_NODE_RESOURCES``: what was granted on each host - its
     name and, for a host not granted whole, the processing units
     (``PMIX_ALLOC_CPUSET``) and devices (``PMIX_ALLOC_DEVICES``, by PCI
     bus id) granted there;
   * ``PMIX_ALLOC_REQ_ID``, ``PMIX_ALLOC_UID`` and ``PMIX_ALLOC_GID``,
     each as the request gave it, if it did.

   A request that a system controller passes on for one of its users
   is the user's: it names the user in ``PMIX_REQUESTOR``, and the
   user's identity in ``PMIX_ORIGIN_USERID`` and ``PMIX_ORIGIN_GRPID``.
   ``dsched`` believes that identity from root, from its own user, and
   from its system controller.

   An allocation is held until it is released. It is not released when
   its requester disconnects.

``PMIX_ALLOC_EXTEND``
   Extend an allocation, named by ``PMIX_ALLOC_ID`` - or, naming none,
   the requester's own: the session it runs in, which a system
   controller passing the request on gives as ``PMIX_SESSION_ID``. A
   requester in no session of ``dsched``'s that names no allocation is
   refused with ``PMIX_ERR_BAD_PARAM``. Only root and the user who was
   granted the allocation may extend it.

   An extension asks for more resources, in the terms a new allocation
   uses, for more time (``PMIX_ALLOC_TIME``), or both; one that asks
   for neither is refused with ``PMIX_ERR_BAD_PARAM``. More resources
   are scheduled like a new allocation, except that an extension waits
   ahead of every new allocation, and behind any earlier extension: a
   running job's growth comes first. More time alone is granted at
   once: nothing limits it yet. The time is added to what the
   allocation's limit has left - it extends the limit rather than
   replacing it - and an allocation with no limit keeps none. An
   extension may give the limit outright instead, with
   ``PMIX_ALLOC_TIME_LIMIT`` - how long the allocation is to run from
   now, longer or shorter - where the PMIx ``dsched`` was built with
   defines it. It may not give both.

   With a system controller attached, ``dsched`` directs it to extend
   the session (``PMIX_SESSION_EXTEND``), giving the resources added
   (``PMIX_SESSION_RESOURCES``, as for a grant), the time, the
   ``PMIX_ALLOC_ID`` and the requester, and answers once the controller
   has done so. If the controller refuses, the extension is undone and
   the requester is given the controller's error. The answer is that of
   a grant, describing only what the extension added. If the allocation
   ends while an extension waits, the extension is answered
   ``PMIX_ERR_NOT_FOUND``.

``PMIX_ALLOC_RELEASE``
   Release an allocation, named by ``PMIX_ALLOC_ID`` (or by
   ``PMIX_SESSION_ID``) - or, if the request also names hosts in
   ``PMIX_ALLOC_NODE_LIST``, only those of its nodes. Only root and the
   user who was granted the allocation may release it; anyone else is
   refused with ``PMIX_ERR_NO_PERMISSIONS``. An allocation ``dsched``
   does not hold is ``PMIX_ERR_NOT_FOUND``, and a host that is not in it
   ``PMIX_ERR_BAD_PARAM``, with nothing released. The freed nodes go to
   the requests waiting for them.

   A release that names hosts and no allocation releases each host from
   the allocation that holds it. Every host must be in one of
   ``dsched``'s allocations, and each of those must be the requester's
   to release; otherwise nothing is released.

   What a runtime runs is free only once the runtime has given it back.
   So a session the system controller instantiated, released whole, is
   held until the controller reports it complete (see `Session
   control`_). A release the controller passed on is answered at once,
   and the controller acts on the answer; a release made any other way
   directs the controller to terminate the session
   (``PMIX_SESSION_TERMINATE``), and is answered with its outcome.

   A release of some of such a session's nodes is likewise held until
   the controller reports them returned (``PMIX_SESSION_RETURNED``; see
   `Session control`_), when the PMIx ``dsched`` was built with defines
   it - with an older one, they are freed when the release is answered.
   A release of some of a session's nodes that did not come through the
   controller is one it has not heard of, so ``dsched`` directs it to
   release them (``PMIX_SESSION_REDUCE``), and answers once it has. Such
   a release may take nodes from one allocation only. With a PMIx that
   does not define ``PMIX_SESSION_REDUCE``, nothing can direct it, and
   such a release is refused with ``PMIX_ERR_NOT_SUPPORTED``.

   A release may also give back time, where the PMIx ``dsched`` was
   built with defines ``PMIX_SESSION_REDUCE``: ``PMIX_ALLOC_TIME`` is
   taken off what the allocation's limit has left, and
   ``PMIX_ALLOC_TIME_LIMIT`` sets the limit outright, as for an
   extension. Time belongs to an allocation, so the release must name
   one; it may name some of its nodes too, but a release of time never
   releases the whole allocation. Time taken down to nothing ends it.
   The controller is directed to apply the change
   (``PMIX_SESSION_REDUCE``), and the release answered once it has.

``PMIX_ALLOC_REQ_CANCEL``
   Cancel a request that is waiting: the one the requester's user made
   under ``PMIX_ALLOC_REQ_ID``, or every request waiting under
   ``PMIX_ALLOC_ID`` - a new allocation that was told the id it will be
   granted under, or an extension of the allocation with that id. A
   request is its user's to cancel, or root's. The cancelled request,
   if its requester is waiting, is answered ``PMIX_ERR_JOB_CANCELED``,
   and the cancel ``PMIX_SUCCESS``. A request id the user made several
   requests under is refused with ``PMIX_ERR_BAD_PARAM``. A request
   granted already is not cancelled but released: the cancel is
   answered ``PMIX_ERR_EXISTS``, with the ``PMIX_ALLOC_ID`` to release.
   Otherwise it is ``PMIX_ERR_NOT_FOUND``.

Any other directive is refused with ``PMIX_ERR_NOT_SUPPORTED``.

``dsched`` also accepts ``PMIX_ALLOC_QUEUE`` and
the request's other standard attributes, but does not yet act on them,
and says so in its output. A string or numeric
attribute whose value is not of the type PMIx defines for it is an
error: the request is refused with ``PMIX_ERR_BAD_PARAM``.

A request is normally answered when it is decided, so the requester
waits for its allocation. A request that carries
``PMIX_ALLOC_NOT_WAITING`` is answered ``PMIX_SUCCESS`` as soon as it
has been accepted, with the ``PMIX_ALLOC_ID`` it will be granted under
(and its ``PMIX_ALLOC_REQ_ID``), and is scheduled afterwards. When it is
granted, the controller instantiates the session as for any other
grant; the requester learns what it was granted from a
``PMIX_QUERY_ALLOCATION`` query, which shows each allocated node's
``PMIX_ALLOC_ID`` and ``PMIX_ALLOC_REQ_ID``. A
requester that disconnects while it is still waiting for an answer
takes its request with it.

Queries
^^^^^^^

A tool asks about the scheduler's resources with
``PMIx_Query_info()``. ``dsched`` answers these keys:

* ``PMIX_QUERY_ALLOCATION``: the nodes ``dsched`` holds, each as a
  ``PMIX_NODE_INFO`` array of its name, any aliases, its number of
  slots (``PMIX_NUM_SLOTS``), the index of its topology if it has one,
  the processing units it offers (``PMIX_AVAIL_CPUSET``), how it differs
  from its topology (``PMIX_TOPOLOGY_DIFF``), and - for a node that is
  allocated whole - the allocation's ``PMIX_ALLOC_ID`` and
  ``PMIX_ALLOC_REQ_ID``; followed by each topology, as a
  ``PMIX_TOPOLOGY_INFO`` array of the topology and its index.

* ``PMIX_QUERY_MIN_ALLOC_UNIT``: the minimum allocatable unit, as an
  array of ``pmix_resource_unit_t``.

* ``PMIX_QUERY_RES_BLOCKS``: the names of the resource blocks defined -
  the site's, and the requester's own.

* ``PMIX_QUERY_RES_BLOCK_DEF``: the definition of the block a
  ``PMIX_ALLOC_RES_BLOCK`` qualifier names, as an array of
  ``pmix_resource_unit_t``.

* ``PMIX_HWLOC_XML_V1`` and ``PMIX_HWLOC_XML_V2``: one node's topology,
  as hwloc XML in that version's format. The query must name the node
  with a ``PMIX_HOSTNAME`` or ``PMIX_NODEID`` qualifier. A node
  ``dsched`` does not know, or one whose topology it does not hold, is
  an error (``PMIX_ERR_BAD_PARAM``).

A query that answers every key it names returns ``PMIX_SUCCESS``. One
that answers some of them returns ``PMIX_ERR_PARTIAL_SUCCESS``, with
the results it found, and one that answers none returns
``PMIX_ERR_NOT_FOUND``.

Job control
^^^^^^^^^^^

``dsched`` runs no jobs, so the only job control it acts on is
``PMIX_JOB_CTRL_TERMINATE`` with no targets, which stops ``dsched``
itself. It is what :ref:`dsterm(1) <man1-dsterm>` sends. Only root and
the user ``dsched`` runs as may send it: anyone else is refused with
``PMIX_ERR_NO_PERMISSIONS``. Any other job control is refused with
``PMIX_ERR_NOT_SUPPORTED``.

Session control
^^^^^^^^^^^^^^^

The system controller reports that a session it instantiated for
``dsched`` is over, and everything it held recovered, with
``PMIx_Session_control()`` and ``PMIX_SESSION_COMPLETE``, naming the
session by its id and each job that ran in it
(``PMIX_JOB_INFO_ARRAY``, with ``PMIX_NSPACE`` and
``PMIX_JOB_TERM_STATUS``). ``dsched`` then frees what the session held.
It reports that some of a session's nodes have come back while the
session goes on with ``PMIX_SESSION_RETURNED``, naming them in
``PMIX_SESSION_RESOURCES`` (``PMIX_ALLOC_NODE_LIST``); ``dsched`` then
frees what the session held on them. Only the system controller may
report a session complete or returned; anyone else is refused with
``PMIX_ERR_NO_PERMISSIONS``, and a session ``dsched`` does not know is
``PMIX_ERR_NOT_FOUND``.

Any other session-control request is refused with
``PMIX_ERR_NOT_SUPPORTED``: none is implemented yet.

Defining resource blocks
^^^^^^^^^^^^^^^^^^^^^^^^

A user defines a resource block of its own with
``PMIx_Resource_block()``, which its system controller passes on to
``dsched``, and then asks for blocks of it by name. A block's name is
unique within the session of whoever defined it: ``dsched`` keeps a
definition in the session the controller says the requester runs in
(``PMIX_SESSION_ID``), or else with the requester (``PMIX_REQUESTOR``),
and drops it when that session ends. A request for blocks finds the
definition the same way: the controller adds the requester's session to
an allocation request that names none itself. It is the session, not an
allocation, because a session outlives any one allocation operation on
it - an extension, for example - and its blocks are wanted for every
request made from it.

* ``PMIX_RESOURCE_BLOCK_DEFINE`` defines it, with the same rules as the
  site's blocks (see `RESOURCE BLOCKS`_). A name the site already uses,
  or the requester already defined, is ``PMIX_ERR_EXISTS``.
* ``PMIX_RESOURCE_BLOCK_EXTEND`` and ``PMIX_RESOURCE_BLOCK_REMOVE`` add
  to and take from its counts; a type taken to zero leaves the block.
* ``PMIX_RESOURCE_BLOCK_DELETE`` deletes it. A request already waiting
  for blocks of it is not affected.

A block that is not defined is ``PMIX_ERR_NOT_FOUND``.


RESOURCE BLOCKS
---------------

``dsched`` allocates in *resource blocks*: sets of a node's resources
that are allocated together, and only whole.

**Inventory.** With each node, the system controller reports its
topology and the processing units the node offers. From them ``dsched``
works out the node's inventory: its cores, each with the processing
units of it the node offers, and its devices - GPUs, NICs and block
devices, as PMIx enumerates them, named by PCI bus id - each placed in
the package and NUMA domain it is local to. A node whose topology was
not reported has no inventory, and can be allocated only whole.

**Definitions.** The site defines its blocks with the MCA parameter
``dsched_resource_blocks``, as ``name:type=count[,type=count...]``,
separated by ``;``, or names a file holding them, one per line, as
``file://<path>``. The types are ``node``, ``package``, ``numa``,
``core``, ``hwt`` (hardware threads), ``gpu``, ``network`` (any NIC) and
``block`` (a block device). A block of a whole node, package or NUMA
domain names nothing else; a block counts cores or hardware threads, not
both; memory is not scheduled yet. The block named ``mau`` is the
*minimum allocatable unit* - what a request for cpus is granted in - and
must be defined. The default is ``mau:node=1``, a whole node. For
example::

    mau:node=1;gpu1:core=8,gpu=1;half:package=1

**Cutting.** Every node is cut into the whole node and into blocks of
each definition. Each block of a definition takes units of the node
until no more whole blocks can be made; what is left over stays idle.
By default a block takes units from one package only - so a package
whose cores do not divide evenly into blocks leaves the rest idle,
rather than pair them with another package's - unless
``dsched_blocks_span_packages`` is true. Blocks of different definitions
overlap, so a block is free only while none of its units is held: once
a node's ``gpu1`` block is granted, the whole node cannot be.
``dsched -v`` shows each node's inventory and how many blocks of each
definition it was cut into.


HOW A REQUEST IS SCHEDULED
--------------------------

Allocation requests wait in a queue, oldest first, and are decided in
*scheduling cycles*. A cycle runs when something happens that the
scheduler asked to be woken for: a request arrives, nodes come free, or
a request leaves the queue undecided. The **scheduler** (framework
``dsched``) proposes something from a snapshot of the pool and of the
queue: to grant a waiting request some of the free nodes, to refuse it,
or nothing - using **metrics** (framework ``dmetric``) to judge between
the allocations it could make. ``dsched`` then checks the proposal
against the pool as it is by then, and applies it: the request is
answered, and leaves the queue.

A cycle that decided a request is followed by another, since the next
one may now be decided too. Only one cycle runs at a time. One
scheduler decides: an installation may hold many, and the
highest-priority one that offers itself is used. The ``dsched`` MCA
parameter names it.

Every step is a state in one of three state machines: one for each
request, from its arrival to its answer; one for each allocation
(session), from its grant to its end; and one for each cycle. The core's
states are the same whichever scheduler runs, and a scheduler adds its
own steps to the cycle. Setting the ``dsched_state_verbose`` MCA
parameter to 1 logs every state entered, with the time: a trace of what
``dsched`` did with each request, and when.

DynaSched includes these frameworks and plugins:

``dsched``: schedulers
   ``fifo``: first in, first out. Only the oldest waiting request is
   considered, and none behind it is until it is decided. It is granted
   free blocks chosen in pool order, filling one node before the next -
   or, when it asks for both a number of nodes and a number of slots,
   that number of the nodes with the most slots, so that it is met
   whenever it can be. A request that could not be met even with every
   block free is refused rather than left to hold up the queue.

``dmetric``: metrics
   ``energy``: a metric based on energy use.

``dlog``: logging
   ``stdfd``: logging to standard output and standard error.

``dinstalldirs``: installation directories
   ``env`` and ``config``: where DynaSched finds its own files. This
   framework is internal, and is not a choice to make.

:ref:`dsched-info(1) <man1-dsched-info>` lists the plugins an
installation has. Plugins are selected by priority, and the
framework's own MCA parameter, named for it (``dsched``, ``dmetric``,
and so on), restricts which may be used; see :ref:`label-mca`.


CONFIGURATION
-------------

DynaSched is configured through MCA parameters, which can be set on
the ``dsched`` command line (``--dmca <param> <value>``), in the
environment (``DSCHED_MCA_<param>``) or in parameter files. A value
given on the command line takes precedence over one in the
environment, which takes precedence over one in a file. PMIx's own MCA
parameters are set with ``--pmixmca`` or ``PMIX_MCA_<param>`` instead.
:ref:`label-mca` describes all of this in full, and
:ref:`dsched-info(1) <man1-dsched-info>` lists every parameter with its
current value.

These are the parameters most often wanted:

``dsched_tmpdir``
   The root of ``dsched``'s session directory tree, in which PMIx also
   makes its socket. ``dsched --tmpdir`` sets it.

``dsched_verbose``
   The verbosity of ``dsched``'s own output. ``dsched -v`` sets 5 and
   ``dsched --debug`` 10, unless this parameter is set.

``<framework>_base_verbose``
   The verbosity of one framework's output - for example,
   ``dsched_base_verbose 5`` shows which schedulers are selected.

``dsched_fifo_priority``
   The priority of the ``fifo`` scheduler. The highest-priority
   scheduler is the one selected. Each plugin has a
   ``<framework>_<plugin>_priority`` parameter like it.

``dsched_progress_thread_cpus``, ``dsched_bind_progress_thread_reqd``
   The CPUs to bind ``dsched``'s progress threads to, as a
   comma-delimited list of ranges, and whether that binding is
   required.

``dsched_keep_fqdn_hostnames``
   Keep fully qualified host names, rather than reducing them to their
   first component.

``dsched_resource_blocks``
   The resource blocks ``dsched`` allocates in, inline or as
   ``file://<path>`` - see `RESOURCE BLOCKS`_. The default is
   ``mau:node=1``. Definitions that cannot be read stop ``dsched`` at
   startup, saying why.

``dsched_blocks_span_packages``
   Whether a resource block may take resources from more than one
   processor package. The default is no.

``dsched_param_files``
   The parameter files to read, as a comma-delimited list, in place of
   the defaults below. A file later in the list takes precedence over
   one earlier.

``dsched_override_param_file``
   One more parameter file, whose values take precedence over every
   other source, the command line included. ``dsched`` warns about each
   value it overrides, unless ``dsched_suppress_override_warning`` is
   true.

``dsched_param_files``, ``dsched_override_param_file`` and
``dsched_suppress_override_warning`` govern how the files are read, so
they are taken only from the command line or the environment.


CURRENT STATUS
--------------

DynaSched is under development. ``dsched`` grants and releases
resource blocks from its pool, first in first out, but much of what a
scheduler does is not there yet:

* New allocations, extensions, releases and cancels are carried out;
  reacquiring and lending resources are not. Of a request's
  attributes, only the number of nodes, cpus and blocks, the hosts to
  use or exclude, and the time limit are acted on: there is no queue,
  preemption, dependency or deferred start, and memory is not
  scheduled. A time limit is passed to the runtime as asked, with no
  default and no longest.

* The pool is fixed at startup. Nodes the system controller gains or
  loses afterwards are not seen.

* PRRTE accepts a grant or an extension that holds whole nodes, and
  refuses one that holds part of a node until it can give a session
  part of a node.

* An allocation is held until it is released, even if its holder goes
  away.

* The ``energy`` metric and the ``stdfd`` logger do nothing yet.

* Of session control, only a controller's reports that a session is
  complete, or has given back some of its nodes, are implemented.


FILES
-----

``$HOME/.dsched/mca-params.conf``
   The user's MCA parameter file. Its values take precedence over the
   system file's.

``$prefix/etc/dsched-mca-params.conf``
   The system's MCA parameter file.

``$prefix/lib/dsched/``
   DynaSched's plugins, when they are built as separate libraries.

``dsched_tmpdir``, or else the system's temporary directory
   ``dsched``'s session directory, in which PMIx makes the directory that
   holds its socket. ``dsched`` makes the directory if it does not exist,
   and then removes it when it exits; one that already existed is left
   in place.

``pmix-user.<uid>``, in the system's temporary directory
   PMIx's rendezvous files for ``dsched``: ``pmix.sched.<host>``, and
   ``pmix.<host>.tool.<pid>`` and ``pmix.<host>.tool.<namespace>``.
   They are removed when ``dsched`` exits, by ``dsterm`` or by a signal
   it can catch; the directory, which other PMIx servers of the same
   user share, stays.


.. seealso::
   :ref:`dsched(1) <man1-dsched>`,
   :ref:`dsterm(1) <man1-dsterm>`,
   :ref:`dsched-info(1) <man1-dsched-info>`,
   :ref:`The Modular Component Architecture (MCA) <label-mca>`
