.. _label-working-with-the-runtime:

How dsched and the runtime work together
========================================

This chapter describes what passes between ``dsched`` and the runtime
it schedules for, from the moment they are paired: how ``dsched``
learns what there is to allocate, how resource blocks are defined, how
a request reaches ``dsched``, how a grant becomes a running session,
and how resources come back. :ref:`label-running-with-prrte` describes
how the two are started and paired in the first place.

The runtime here is the backbone, and ``dsched`` deals with its
controller (see :ref:`label-overview-fit`). The examples use PRRTE,
DynaSched's reference backbone. Everything that passes between the two
is defined by PMIx, so another backbone that implements the same calls
works the same way.

The division of labour is simple:

* **The runtime owns the hardware.** It discovers the nodes and what is
  on them, runs the sessions it is told to run, and alone knows when
  something it was running has stopped using a resource.

* **dsched owns the schedule.** It decides who gets what, and tells the
  runtime. It has no discovery code of its own, and treats as free only
  what the runtime has given back.

.. contents:: On this page
   :local:
   :depth: 1


Startup: learning the inventory
-------------------------------

Once ``dsched`` is attached to the backbone controller - whichever of
the two started first - it asks the controller for its nodes with a
``PMIX_QUERY_ALLOCATION`` query. The controller answers once its DVM is
ready, so the answer describes every node. Each node is reported as a
``PMIX_NODE_INFO`` array of:

* its name (``PMIX_HOSTNAME``) and any aliases;
* its number of slots (``PMIX_NUM_SLOTS``);
* the processing units the runtime can use and allocate on it
  (``PMIX_AVAIL_CPUSET``) - which may be fewer than the hardware has, if
  the runtime was itself given only some of them;
* the index of its topology (``PMIX_TOPOLOGY_INDEX``), and, for a node
  that differs from that topology - a failed core, a missing device -
  how it differs (``PMIX_TOPOLOGY_DIFF``, an hwloc topology diff).

Nodes of the same hardware share a topology, so each topology is sent
once, as a ``PMIX_TOPOLOGY_INFO`` array holding the topology and the
index the nodes refer to it by.

From each node's topology, its differences and the processing units it
offers, ``dsched`` works out the node's *inventory*: its cores, each
with the processing units of it the node offers, and its devices - GPUs,
NICs and block devices, named by PCI bus id - each placed in the package
and NUMA domain it is local to. ``dsched -v`` shows each node's
inventory as it is built.

The nodes the DVM started with are its *default session*, session 0.
That is the pool ``dsched`` grants from. ``dsched`` numbers the sessions
it creates from 1, so its sessions and the runtime's default session
never share an id.

The inventory is taken once, at startup. A node the runtime gains or
loses afterwards is not yet seen.


Resource definitions
--------------------

Everything ``dsched`` grants is a whole number of *resource blocks*.
Each node is cut into blocks as soon as its inventory is known.

**The site's blocks** are defined with the MCA parameter
``dsched_resource_blocks``, as ``name:type=count[,type=count...]``,
separated by ``;`` - or in a file, one per line, named as
``file://<path>``. The types are:

* ``node``, ``package`` and ``numa``: a whole one of each. A block of
  one of these names nothing else;
* ``core`` and ``hwt`` (hardware threads) - a block counts one or the
  other, not both;
* ``gpu``, ``network`` (any NIC) and ``block`` (a block device).

Memory is not scheduled yet. For example::

    mau:node=1;gpu1:core=8,gpu=1;half:package=1

The block named ``mau`` is the *minimum allocatable unit*: what a
request for some number of cpus is granted in. It must be defined, and
by default it is ``mau:node=1``, one whole node - ``mau:core=4`` would
make it four cores of one package. Definitions that cannot be read
stop ``dsched`` at startup, saying why.

**How nodes are cut.** Every node is cut into the whole node, and into
blocks of each definition. Each block takes units of the node until no
more whole blocks can be made; what is left over stays idle. By
default a block takes units from one package only, so a package whose
cores do not divide evenly into blocks leaves the rest idle rather
than pair them with another package's; ``dsched_blocks_span_packages``
lets a block span packages. Blocks of different definitions overlap,
so a block is free only while none of its units is held: once a
node's ``gpu1`` block is granted, the whole node cannot be. A node
whose topology was not reported has no inventory, and can be allocated
only whole. ``dsched -v`` shows how many blocks of each definition
every node was cut into.

**A user's own blocks** are defined with ``PMIx_Resource_block()``. The
call goes to the user's controller, which passes it on to ``dsched``,
saying who the user is (``PMIX_REQUESTOR``) and which session it runs
in (``PMIX_SESSION_ID``). The block is named within that session. It is
the session, not any one allocation, that names it, because a session
can be made of several allocation operations - an extension adds one -
and its blocks are wanted for every request made from it. A user's
block is granted as the blocks of the minimum allocatable unit that
hold it. :ref:`label-requesting-allocations` describes defining and
asking for them, and the queries about blocks.


How a request reaches dsched
----------------------------

A process asks for resources with ``PMIx_Allocation_request()``. Its
PMIx server is part of its DVM, so the request goes to that DVM's
controller, and up the chain of controllers to the backbone controller,
which passes it to ``dsched``. A tool asking for an allocation for a
DVM to run work in connects to that DVM's controller and asks it in
the same way. A tool that connects to ``dsched`` directly is standing
up a new DVM: with a backbone running as an ordinary user, the session
is made in the backbone itself; a privileged backbone that starts a
new primary DVM for each grant is not implemented yet.

A controller passing a request on adds what only it can say:

* **who asked** - the process (``PMIX_REQUESTOR``), and the user and
  group (``PMIX_USERID``, ``PMIX_GRPID``) its PMIx server established
  for it, passed on unchanged. ``dsched``'s PMIx keeps them when the
  controller runs as root or as ``dsched``'s own user, and otherwise
  takes the request as the controller's own - so run the controller
  that passes on users' requests as one of those;
* **whom the allocation is for** - ``PMIX_ALLOC_UID`` and
  ``PMIX_ALLOC_GID``, which PRRTE settles before passing the request
  on;
* **which session the requester runs in** - ``PMIX_SESSION_ID``, which
  is where ``dsched`` looks for the blocks the requester defined. A
  release or extension may name the session it acts on itself; the
  requester's own session is then only the default.

``dsched`` turns the request into a number of blocks - of the minimum
allocatable unit, of whole nodes, or of the block it names - and queues
it for a scheduling cycle. A request ``dsched`` could never meet is
refused at once, and one that names resources it cannot place yet, such
as specific cpus or memory, is refused rather than silently ignored.

:ref:`label-requesting-allocations` describes every kind of request -
growing, giving back and cancelling as well as asking - from the
requester's side.


Granting: the directive, then the answer
----------------------------------------

A grant is two messages, sent in this order:

#. **The directive.** ``dsched`` directs the backbone controller to
   instantiate the session, with ``PMIx_Session_control()`` and
   ``PMIX_SESSION_INSTANTIATE``. The directive names the session by
   ``dsched``'s session id and the allocation by its ``PMIX_ALLOC_ID``,
   and carries what was granted, whom it belongs to, and who asked.
   This is what makes the session: the runtime creates a session only
   when the scheduler directs it to. If the request brought the job
   the allocation is for (``PMIX_SESSION_APP`` and
   ``PMIX_SESSION_JOB``), the directive carries it as given, and the
   runtime starts it in the session and ends the session when the job
   ends. ``dsched`` passes on the namespace the runtime names for the
   job (``PMIX_NSPACE``) in its answer. If the request said what becomes
   of the allocation's nodes when it ends (``PMIX_ALLOC_INHERITANCE``),
   the directive carries that too, so the runtime has it however soon
   the session ends.

#. **The answer.** Once the controller has instantiated the session,
   ``dsched`` answers the request. The answer tells the requester what
   it was granted; it is not an instruction to anyone. If the controller
   refuses the directive, nothing was made, the grant is undone, and the
   requester is given the controller's error instead.

.. graphviz::
   :caption: A grant: the directive goes first, and the answer follows
             once the session exists.
   :alt: A process asks its controller for resources; the controller
         passes the request to dsched. dsched decides, then directs the
         backbone controller to instantiate the session. When that has
         been done, dsched answers the request, and the controller
         passes the answer to the process.

   digraph grant {
       rankdir=LR;
       node [shape=box, style="rounded", fontname="Helvetica"];
       edge [fontname="Helvetica", fontsize=10];

       proc   [label="requesting\nprocess"];
       ctrl   [label="backbone\ncontroller"];
       dsched [label="dsched", style="rounded,bold"];

       proc -> ctrl   [label="1. request"];
       ctrl -> dsched [label="2. request, passed on"];
       dsched -> ctrl [label="3. INSTANTIATE", style=bold];
       ctrl -> dsched [label="4. done"];
       dsched -> ctrl [label="5. answer"];
       ctrl -> proc   [label="6. answer"];
   }

The directive and the answer travel over different connections, so
nothing but this order would let the runtime count on seeing the
directive first. Because it does, the runtime can rely on it: when the
answer to a request it passed on arrives, PRRTE finds the session the
answer names and finishes it from the request: which namespace owns
it, whether a group may use it, and whether it lives only as long as
that namespace. By default it does not - an allocation stands until it
is released or its time runs out, and one made with its job lasts as
long as the job - but a request can tie the allocation to its
requester (:ref:`label-requesting-allocations` lists how). Those are
things only the request says, and ``dsched`` is not asked to understand
them.

The order also means a grant reaches the runtime even when the runtime
never sees the answer:

* a tool that asked ``dsched`` directly gets its answer from ``dsched``,
  but the session is the directive's. A job the tool brought is run as
  a *batch job*: the runtime has no connection to the tool, so the
  job's standard input is empty and PRRTE writes its output to files;
* a request made with ``PMIX_ALLOC_NOT_WAITING`` is answered at once,
  with the ``PMIX_ALLOC_ID`` it will be granted under, and its grant
  arrives later by directive alone.

An extension of an allocation - more resources, more time, or both - is
granted the same way: ``dsched`` directs the controller to extend the
session (``PMIX_SESSION_EXTEND``), with what was added, and answers once
it has. The answer describes only what the extension added, and
``ras/pmix`` checks that the controller now holds it in that session.
A grant or an extension carries the time the request asked for
(``PMIX_ALLOC_TIME``), and the runtime enforces it: at the limit it ends
the session, which comes back as any other ending does. An extension's
time is added to what the limit has left.

What was granted is described node by node in
``PMIX_ALLOC_NODE_RESOURCES``, in both the directive and the answer:
each node's name and, for a node not granted whole, the processing
units (``PMIX_ALLOC_CPUSET``) and devices (``PMIX_ALLOC_DEVICES``)
granted there. PRRTE gives a session whole nodes only, so for now it
refuses a directive that grants part of one.


Giving back
-----------

A resource is free only once the runtime has given it back. Being asked
to release it is not enough: the runtime's jobs and daemons may still
be on it, and granting it again would collide with them. So ``dsched``
holds what a session had until the runtime says it is done with it,
which it does with ``PMIx_Session_control()``:

* ``PMIX_SESSION_COMPLETE`` - the session is over, and everything it
  held is free. PRRTE sends it however the session ends: its job
  finishing, a terminate, its time limit, a release of the whole
  allocation, or - for an allocation tied to its requester - the
  namespace that owns it ending. Where the session's nodes are shrunk
  out of the DVM, it is sent once the shrink has finished.

* ``PMIX_SESSION_RETURNED`` - some of the session's nodes are free,
  named in ``PMIX_SESSION_RESOURCES``, and the session goes on. PRRTE
  sends it once a release of some of a session's nodes has shrunk them
  out of the DVM.

A release names the allocation, by ``PMIX_ALLOC_ID`` or by the session,
and may name some of its nodes. A release that names nodes and no
allocation releases each from the allocation holding it, if every one
of those is the requester's. A release can reach ``dsched`` two ways:

* **Through the controller.** The controller passes the release on, and
  acts on ``dsched``'s answer: ``dsched`` answers it at once, and holds
  the resources until the controller reports them back.

* **Any other way** - a tool asking ``dsched`` directly. The runtime has
  not heard of it, so ``dsched`` directs the controller to terminate
  the session (``PMIX_SESSION_TERMINATE``), and the session's resources
  come back as for any other ending. A release of only some of a
  session's nodes is carried out by directing the controller to release
  them (``PMIX_SESSION_REDUCE``), and they come back as any other
  returned nodes do.

Time comes back the same way it is extended. A release may give some
back (``PMIX_ALLOC_TIME``, taken off what the limit has left), and an
extension or a release may set the limit outright
(``PMIX_ALLOC_TIME_LIMIT``). ``dsched`` directs the controller to apply
either change (``PMIX_SESSION_REDUCE``, ``PMIX_SESSION_EXTEND``).

.. graphviz::
   :caption: Resources are freed by the runtime's report, not by the
             release.
   :alt: A release passed on by the controller is answered by dsched
         at once. The controller then shrinks the nodes out of the DVM
         and reports the session complete, or the nodes returned, and
         only then does dsched free them.

   digraph giveback {
       rankdir=LR;
       node [shape=box, style="rounded", fontname="Helvetica"];
       edge [fontname="Helvetica", fontsize=10];

       ctrl   [label="backbone\ncontroller"];
       dsched [label="dsched", style="rounded,bold"];

       ctrl -> dsched [label="1. release, passed on"];
       dsched -> ctrl [label="2. answer (resources still held)"];
       ctrl -> ctrl   [label="3. shrink the nodes out"];
       ctrl -> dsched [label="4. COMPLETE or RETURNED", style=bold];
   }

A request waiting for resources held this way is granted as soon as the
report frees them.

Only the system controller may report a session complete or returned:
anyone else is refused with ``PMIX_ERR_NO_PERMISSIONS``, and a session
``dsched`` does not know is ``PMIX_ERR_NOT_FOUND``. A report of
completion names each job that ran in the session
(``PMIX_JOB_INFO_ARRAY``, with ``PMIX_NSPACE`` and
``PMIX_JOB_TERM_STATUS``), which ``dsched`` logs. Any other session
control sent to ``dsched`` is refused with ``PMIX_ERR_NOT_SUPPORTED``.


What is not there yet
---------------------

The collaboration is being built a step at a time, and
:ref:`dynasched(7) <man7-dynasched>` lists what ``dsched`` does and does
not do yet. Of what this chapter describes:

* a time limit is passed on as asked, or as the site's default
  (``dsched_default_time_limit``) for a new allocation that asks none
  and brings no job; there is no longest;
* PRRTE gives a session whole nodes only, so a minimum allocatable unit
  smaller than a node cannot yet be granted to it;
* the inventory is taken once, and later changes to the runtime's nodes
  are not seen;
* a request made directly to ``dsched`` is granted as a session in the
  backbone. A privileged backbone is to start a new primary DVM, as the
  allocation's user, for each grant instead, and does not yet;
* a request for resources to go to the DVM's general pool
  (``PMIX_ALLOC_SHARE``) is not supported under a scheduler.
