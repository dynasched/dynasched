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

   DynaSched is under development. This release grants resource blocks
   first in first out, and much else a scheduler does is not there yet.
   See `CURRENT STATUS`_ before relying on any of the behavior described
   here.

This page is a summary. The DynaSched manual describes each topic in
full; see `THE MANUAL`_.


THE MANUAL
----------

The manual is installed as HTML in ``$prefix/share/doc/dynasched/html``,
and is at https://dynasched.readthedocs.io. Its chapters:

* :ref:`label-quickstart` - building DynaSched, and a first run;
* :ref:`label-running-with-prrte` - starting ``dsched`` with a PRRTE
  DVM, and pairing the two;
* :ref:`label-requesting-allocations` - asking for an allocation,
  growing it, changing its time, giving it back and cancelling a
  request, with example programs;
* :ref:`label-working-with-the-runtime` - what passes between
  ``dsched`` and the runtime: the inventory, resource blocks, grants and
  giving back;
* :ref:`label-mca` - setting parameters.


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

Everything asks ``dsched`` through the standard PMIx APIs, as a PMIx
tool: a request for an allocation a DVM will run work in comes through
that DVM's controller, and a tool asks ``dsched`` directly only to
stand up a new DVM. :ref:`label-requesting-allocations` describes every
kind of request, attribute and answer in full.

**Allocation requests** (``PMIx_Allocation_request()``), by directive:

``PMIX_ALLOC_NEW``
   A new allocation: whole nodes (``PMIX_ALLOC_NUM_NODES``), cpus
   (``PMIX_ALLOC_NUM_CPUS``), or blocks of a definition
   (``PMIX_ALLOC_RES_BLOCK``, ``PMIX_ALLOC_NUM_BLOCKS``), from hosts it
   may name or exclude, for a time (``PMIX_ALLOC_TIME``), and with the
   job it is for if it brings one (``PMIX_SESSION_APP``,
   ``PMIX_SESSION_JOB``), which the runtime starts in it, and what
   becomes of its nodes when it ends (``PMIX_ALLOC_INHERITANCE``), which
   the runtime applies. Answered when it is granted or refused, or at
   once with ``PMIX_ALLOC_NOT_WAITING``. The answer carries the
   allocation's ``PMIX_ALLOC_ID``. The allocation lasts until it is
   released or its time runs out, or, if it brought its job, as long as
   the job; it does not end with its requester unless the request asks
   for that.

``PMIX_ALLOC_EXTEND``
   More resources for an allocation, more time, or both - or a new time
   limit (``PMIX_ALLOC_TIME_LIMIT``). Growth is scheduled ahead of
   every new allocation.

``PMIX_ALLOC_RELEASE``
   Give back an allocation, some of its nodes, or some of its time.
   Resources are free once the runtime has given them back.

``PMIX_ALLOC_REQ_CANCEL``
   Withdraw a request still waiting, by its ``PMIX_ALLOC_REQ_ID`` or by
   the ``PMIX_ALLOC_ID`` it waits under.

Any other directive is refused with ``PMIX_ERR_NOT_SUPPORTED``.

**Resource blocks** of a requester's own are defined with
``PMIx_Resource_block()``, and asked for by name.

**Queries** (``PMIx_Query_info()``): the allocation
(``PMIX_QUERY_ALLOCATION``), the minimum allocatable unit, the blocks
defined and what one holds, a node's topology as hwloc XML, and the
default time limit (``PMIX_QUERY_DEFAULT_ALLOC_TIME``, with a PMIx that
defines it).

**Session control** (``PMIx_Session_control()``) is how the system
controller reports a session over (``PMIX_SESSION_COMPLETE``) or some of
its nodes returned (``PMIX_SESSION_RETURNED``); only the system
controller may send it. :ref:`label-working-with-the-runtime` describes
it, and what ``dsched`` sends the controller in turn.

**Job control**: ``dsched`` runs no jobs, so the only job control it
acts on is ``PMIX_JOB_CTRL_TERMINATE`` with no targets, which stops
``dsched`` itself - what :ref:`dsterm(1) <man1-dsterm>` sends. Only root
and the user ``dsched`` runs as may send it.


RESOURCE BLOCKS
---------------

``dsched`` allocates in *resource blocks*: sets of a node's resources
that are allocated together, and only whole. From each node's topology
it works out the node's cores and devices, and cuts the node into the
whole node and into blocks of each definition the site gives in
``dsched_resource_blocks``. The block named ``mau`` is the *minimum
allocatable unit*, and is one whole node by default. Users can define
blocks of their own. :ref:`label-working-with-the-runtime` describes the
definitions, their syntax, and how nodes are cut.


HOW A REQUEST IS SCHEDULED
--------------------------

Requests wait in a queue - growth of a running allocation ahead of new
allocations, each oldest first - and are decided in *scheduling
cycles*, which run when a request arrives, resources come free, or a
request leaves the queue. The **scheduler** (framework ``dsched``)
proposes from a snapshot of the pool and the queue, and ``dsched``
checks the proposal against the pool as it is by then and applies it.
One scheduler decides: the highest-priority one installed, unless the
``dsched`` MCA parameter names another.

Every step is a state in one of three state machines - a request's, an
allocation's (session's) and a cycle's. Setting ``dsched_state_verbose``
to 1 logs every state entered, with the time.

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
   ``file://<path>`` - see :ref:`label-working-with-the-runtime`. The default is
   ``mau:node=1``. Definitions that cannot be read stop ``dsched`` at
   startup, saying why.

``dsched_blocks_span_packages``
   Whether a resource block may take resources from more than one
   processor package. The default is no.

``dsched_default_time_limit``
   The time limit given to a new allocation that asks for none and
   brings no job to run, in the format of ``PMIX_ALLOC_TIME``: up to
   five numbers separated by ``:``, read from the right as seconds,
   minutes, hours, days and months. The default is none: such an
   allocation has no limit. A value that cannot be read stops
   ``dsched`` at startup, saying why. A query for
   ``PMIX_QUERY_DEFAULT_ALLOC_TIME`` returns it.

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
  use or exclude, and the time limit are acted on: there are no named
  queues, preemption, dependencies or deferred starts, and memory is
  not scheduled. A time limit is passed to the runtime as asked, or as
  the site's default (``dsched_default_time_limit``) for a new
  allocation that asks none and brings no job. There is no longest.

* The pool is fixed at startup. Nodes the system controller gains or
  loses afterwards are not seen.

* PRRTE accepts a grant or an extension that holds whole nodes, and
  refuses one that holds part of a node until it can give a session
  part of a node.

* A request made directly to ``dsched`` is granted as a session in the
  backbone. Under a privileged backbone, each such grant is to get a
  new primary DVM, which is not implemented yet.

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
   :ref:`label-requesting-allocations`,
   :ref:`label-working-with-the-runtime`,
   :ref:`dsched(1) <man1-dsched>`,
   :ref:`dsterm(1) <man1-dsterm>`,
   :ref:`dsched-info(1) <man1-dsched-info>`,
   :ref:`The Modular Component Architecture (MCA) <label-mca>`
