.. _label-overview:

Overview
========

What DynaSched is
-----------------

DynaSched is a resource scheduler for *dynamic* resource management in
high-performance computing (HPC), built on `PMIx
<https://pmix.org>`_. A conventional batch scheduler decides once, when
a job starts, what resources the job will have until it ends.
DynaSched expects requests to keep arriving and changing while jobs
run. An allocation can grow or shrink. It can be preempted in whole or
in part, and later restored. Resources can be lent and taken back.

The same code serves two roles:

* **In production**, DynaSched is the machine-wide scheduler. It
  typically runs privileged, behind the cluster's backbone (see
  :ref:`label-overview-fit`).

* **In research**, it runs at user level inside an allocation granted
  by the site's scheduler. There it is used to develop and study
  scheduling algorithms and site policies, without needing
  administrative access to a machine.

DynaSched is a framework rather than a single algorithm. Scheduling
algorithms are plugins, and a site can express its own policy for how
they are applied.

DynaSched depends on PMIx, not on any one runtime environment. It
works with any backbone that implements the scheduler-facing functions
of the PMIx server. `PRRTE <https://github.com/openpmix/prrte>`_ is its
reference partner.


Why it exists
-------------

Batch scheduling assumes that a job's size is fixed from start to
finish. That assumption fits less and less of what HPC systems now
run:

* malleable and evolving applications, which can use more resources
  when they become available and give some back when they don't need
  them;
* workflows, whose stages need very different resources over time;
* urgent work that cannot wait in a queue, and so needs preemption;
* power and energy limits, which change what the machine can deliver
  from hour to hour.

New scheduling algorithms and policies for these workloads are hard to
study. Production schedulers are hard to change. A policy can only be
studied by running it on a live system. And results from different
studies are rarely comparable, because each was measured on a
different system under a different workload.

DynaSched is meant to be a **platform** for the dynamic resource
management community, not an argument for any one solution. It gives
researchers a production-quality scheduler in which a wide range of
algorithms can be tried and compared. Its simulation mode runs the
*same* ``dsched`` daemon against a simulated system on an accelerated
clock, so that what is studied is what would run in production.

The range of ideas worth trying is wide. Dynamic job-shop scheduling,
from manufacturing, is the area the project's own publications draw
on. Other fields face the same problem of revising a plan while it is being
carried out: vehicle routing and logistics, on-demand transport
fleets, airline disruption recovery, power-system unit commitment,
market-based resource allocation, and the slicing of
telecommunications networks. DynaSched aims to make it straightforward
to bring an approach from any of these into an HPC scheduler and
measure it. :ref:`label-related-work` lists starting points.


Goals
-----

DynaSched aims to provide:

* **Pluggable scheduling algorithms.** Algorithms are written in C
  against a stable component interface. A route for Python components
  is planned.

* **Site policy that is machine-readable.** Policy is versioned, can
  state when it takes effect, and can be tried in simulation before it
  is applied to a real system.

* **Simulation and replay with the production daemon.** A workload,
  or the log of a real run, can be replayed under a different
  algorithm or policy, and the results compared like for like.

* **A record of every allocation's lifecycle.** The record covers
  requests, grants, growth and shrinkage, and preemption. It serves
  analysis, replay and visualization.

* **Site-defined measures of performance.** DynaSched supplies metric
  components, such as utilization. A site combines them as it sees
  fit, or writes its own.

* **Recovery from failures and restarts,** including requests that
  were in flight at the time.

* **A set of reference algorithms,** running from the very simple to
  the sophisticated, with no one of them presented as the favoured
  approach:

  * **First in, first out.** As simple as a scheduler gets. Even FIFO
    can be extended to be somewhat dynamic, which makes it a fair
    reference point for dynamic scheduling.
  * **A batch scheduler extended for dynamic requests**, following
    work that extended Slurm in this way.
  * **Lagrangian receding-horizon (LRH) scheduling**, an
    optimization-based approach that re-solves the schedule over a
    moving time horizon.

  Each reference algorithm is documented as a worked example of how
  to bring an algorithm into DynaSched.


.. _label-overview-fit:

How DynaSched fits into a cluster
---------------------------------

Terms
^^^^^

Backbone
    The set of privileged daemons, typically one per node, that
    monitor and manage the cluster's nodes. A cluster's backbone may
    be PRRTE, or another product's daemons that implement the
    scheduler-facing PMIx server functions.

Backbone controller
    The backbone daemon that acts as the backbone's interface to the
    scheduler. ``dsched`` attaches to it.

DVM
    A Distributed Virtual Machine: a set of runtime daemons that
    together launch and manage jobs on a set of nodes.

Primary DVM
    A DVM that the backbone instantiates for an allocation, as the
    scheduler directs. It reaches the scheduler through the backbone,
    not directly.

Nested DVM
    A DVM running under a primary DVM. For example, a primary DVM that
    acts as a workflow manager might run each workflow as a nested
    DVM.

Controller
    The daemon in each DVM that is its single point of contact with
    the level above it. Where these pages say "system controller", the
    context says which controller is meant.

Resource block
    A set of resources that is allocated together. A node is one kind
    of resource block: one holding all of that node's resources.

Minimum allocatable unit (MAU)
    The smallest resource block the scheduler hands out. By default it
    is one whole node.

The hierarchy
^^^^^^^^^^^^^

.. graphviz::
   :caption: Requests travel up from the DVMs to ``dsched``; decisions
             travel back down.
   :alt: dsched is attached to the backbone controller, which manages
         the per-node backbone daemons. The backbone controller is
         connected to one primary DVM controller per allocation, and a
         primary DVM controller may have nested DVM controllers under
         it.

   digraph hierarchy {
       rankdir=TB;
       node [shape=box, style="rounded", fontname="Helvetica"];
       edge [dir=both, arrowsize=0.7];

       dsched     [label="dsched\n(scheduler)", style="rounded,bold"];
       backbone   [label="backbone controller"];
       daemons    [label="backbone daemons\n(one per node)", style="rounded,dashed"];
       primary1   [label="primary DVM controller\n(one per allocation)"];
       primary2   [label="primary DVM controller"];
       nested     [label="nested DVM controller\n(e.g. one per workflow)"];

       dsched -> backbone;
       backbone -> daemons [dir=none, style=dashed];
       backbone -> primary1;
       backbone -> primary2;
       primary1 -> nested;
   }

Requests travel up this chain to ``dsched``, and its decisions travel
back down. When ``dsched`` grants an allocation, the backbone
instantiates a primary DVM on the granted resources. A running job
that wants to grow or shrink asks through its own DVM's controller,
and the request is relayed up to ``dsched``.

In production, a primary DVM only places work within the resources it
was granted. Anything beyond that goes up to ``dsched``. In research
use, a user-level ``dsched`` can attach to a primary DVM's controller
and act as the scheduler for that allocation.

Resources and their life cycle
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

DynaSched describes everything it allocates as resource blocks. The
backbone discovers the hardware and reports it to ``dsched``, so
``dsched`` needs no discovery code of its own. Nodes can be added to a
running system, or removed from it, and the backbone reports the
change. A resource counts as free only once the runtime has given it
back to ``dsched``. Being asked to release it is not enough.


Design principles
-----------------

A few principles run through the design:

* **One active algorithm, each with its own pipeline.** ``dsched`` runs
  one scheduling algorithm at a time. Each algorithm defines the steps
  it needs as states in a state machine, on top of a fixed set of core
  states that every algorithm shares, such as receiving a request and
  committing a decision. The flow is steered by activating states.
  Because the core states are the same for every algorithm, policy,
  commitment and logging work the same way whatever algorithm is
  running, which keeps comparisons between algorithms fair.

* **Algorithms propose, and the core commits.** The core owns the
  committed schedule. An algorithm works on its own view of the system
  and proposes changes, and the core applies them.

* **Data is owned by a thread.** Each piece of ``dsched``'s state
  belongs to one thread, and any other thread that needs it shifts the
  work onto the owning thread. Data objects do not carry their own
  locks.

* **Where people want different behaviour, make a framework.** If sites
  or researchers reasonably want something done different ways, it
  becomes a framework with components. Examples include how an
  algorithm recovers after a restart, how performance is measured, and
  how an algorithm's parameters are tuned online.

* **Definitions live in PMIx.** The interfaces DynaSched relies on are
  defined in PMIx. Their implementations in PMIx, PRRTE and DynaSched
  are developed together, and implementing DynaSched is one of the ways
  those definitions get refined.


A brief history
---------------

The ideas behind DynaSched go back to work at Colorado State
University in 2003 and 2004. That work applied Lagrangian
receding-horizon techniques to resource management in ad hoc grid
environments.

.. TODO: a sentence on studies of the DynaSched concept outside HPC
   (to be supplied).

Since then the project has periodically drawn interest. It has also
prompted related quick-look projects, notably DynRM at the Technical
University of Munich and DMR at the Barcelona Supercomputing Center.
What largely held it back was the lack of a correspondingly elastic
runtime to work with. An HPC scheduler can only be as dynamic as the
runtime that carries out its decisions. With elastic support in
PRRTE, that partner now exists, and the effort has been revived.


Status
------

DynaSched is under development. Today ``dsched``:

* grants resource blocks - whole nodes by default, or the blocks a site
  or a user defines - first in first out;
* carries out the whole life of an allocation: a new allocation, an
  extension with more resources or more time, the release of all of it
  or of some of its nodes, time given back or a limit set, and the
  cancelling of a request still waiting;
* works with PRRTE as its runtime, which instantiates, extends, shrinks
  and ends the sessions ``dsched`` directs it to, and tells ``dsched``
  when resources are free again.

:ref:`dynasched(7) <man7-dynasched>` lists what is and is not yet
implemented, and is kept current.

The near-term plan is:

* to give every algorithm the same foundation: the state machines a
  scheduler's own steps plug into, a platform clock, a committed
  schedule that knows about time, and a way for a scheduler to return
  many decisions at once;
* to add reference algorithms that use them: a backfilling scheduler
  first, then more sophisticated ones such as LRH;
* to support DMR as the first outside user.

Running ``dsched`` privileged, to serve unprivileged clients, relies on
cross-privilege support in PMIx. That support is a preliminary
solution, which will need long-term validation in the field.


Where to go next
----------------

Pages marked *(planned)* have not been written yet. Each will be added
as the work it describes is done.

**Everyone**

* :ref:`label-quickstart`
* :doc:`installing-dsched/index`
* :ref:`label-running-with-prrte`
* :doc:`getting-help`
* :ref:`label-related-work`

**Site administrators**

* Deploying ``dsched`` with a backbone *(planned)*; for PRRTE, see
  :ref:`label-running-with-prrte`
* :ref:`label-working-with-the-runtime`
* Running privileged, and security *(planned)*
* Expressing site policy *(planned)*
* Metrics and the site's objective *(planned)*
* Failures, restarts and request delivery *(planned)*
* :doc:`man/index` and :ref:`label-mca`

**Algorithm researchers**

* How to bring an algorithm into DynaSched, with the reference
  algorithms as worked examples *(planned)*
* Writing a scheduler component: pipeline states, tuning parameters
  online, and the schedule representation *(planned)*
* Simulation and replay *(planned)*
* The allocation lifecycle record *(planned)*
* Python components *(planned)*

**Application and runtime developers**

* :ref:`label-working-with-the-runtime`
* Requesting dynamic resources through PMIx: allocation requests,
  session control, preemption and timeout warnings *(planned)*

**DynaSched developers**

* :doc:`developers/index`
* Coding: threading and data ownership, and style *(planned)*
* Internals: frameworks, core states and the path of a request
  *(planned)*
* :doc:`contributing`
