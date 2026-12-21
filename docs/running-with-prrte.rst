.. _label-running-with-prrte:

Running DynaSched with PRRTE
============================

This page describes how to bring up ``dsched`` together with `PRRTE
<https://github.com/openpmix/prrte>`_, DynaSched's reference backbone,
so that each finds the other. Either can be started first. Each can
also be told which of the other to attach to, so that the pairing is
the one you meant.

The terms used here (backbone, backbone controller, DVM) are defined in
:ref:`label-overview-fit`.


What you are starting
---------------------

PRRTE runs as a persistent DVM. Its daemons form the backbone, and its
master daemon, the one ``prte`` starts on the node where it runs, is
the backbone controller. ``dsched`` attaches to that daemon, and to no
other: PRRTE refuses a scheduler that attaches to any of its other
daemons.

The two are connected by a PMIx connection, which ``dsched`` makes if
PRRTE is running when it starts, and PRRTE makes if ``dsched`` is
running when it starts. Either way, the connection is used in both
directions: PRRTE passes allocation requests to ``dsched``, and
``dsched`` asks PRRTE which nodes it has.

.. graphviz::
   :caption: Whichever starts second makes the connection.
   :alt: Two cases. When PRRTE starts first, dsched attaches to the
         PRRTE master daemon as it starts. When dsched starts first, the
         PRRTE master daemon attaches to dsched as it starts. In both
         cases dsched then asks PRRTE for its nodes.

   digraph pairing {
       rankdir=LR;
       node [shape=box, style="rounded", fontname="Helvetica"];
       edge [fontname="Helvetica", fontsize=10];

       subgraph cluster_dsched_first {
           label="dsched started first"; fontname="Helvetica"; style="dashed";
           d2 [label="dsched"];
           p2 [label="PRRTE master daemon\n(backbone controller)"];
           d2 -> p2 [dir=back, label="attaches as it starts"];
       }
       subgraph cluster_prrte_first {
           label="PRRTE started first"; fontname="Helvetica"; style="dashed";
           d1 [label="dsched"];
           p1 [label="PRRTE master daemon\n(backbone controller)"];
           d1 -> p1 [label="attaches as it starts"];
       }
   }

There is one ``dsched`` per backbone, and one per user on a node: a
second ``dsched`` started by the same user on the same node finds the
first one holding the scheduler's rendezvous file, says so, and exits
with status 1. The first is unaffected.


Configuring PRRTE to work with a scheduler
------------------------------------------

Whichever is started first, PRRTE needs these settings. Each MCA
parameter can be given on the ``prte`` command line with ``--prtemca``,
or in a parameter file.

* **A persistent DVM.** Start it with ``prte``, which keeps the DVM
  running until ``pterm`` stops it, rather than ``prterun``.

* **The backbone's daemons:** ``--system-server`` (the MCA parameter
  ``pmix_system_server``) starts the DVM's daemons as the system
  servers on their nodes.

* **The backbone controller:** ``pmix_system_controller=1`` makes the
  DVM's master daemon the system controller, which is what ``dsched``
  looks for.

* **Elastic mode:** ``prte_elastic_mode=1``. Without it, PRRTE refuses
  requests to create, grow or release an allocation before they reach
  the scheduler.

* **A scheduler to defer to:** name one with ``--scheduler`` (see
  `Naming the other explicitly`_), or with one of the ``ras_pmix_*``
  parameters it stands for. Until one is named, PRRTE decides
  allocation requests itself rather than passing them to a scheduler.

* **A user the scheduler may run as.** PRRTE accepts a scheduler
  running as root, as the user the DVM runs as, or as one of the users
  listed in ``pmix_scheduler_uids``. For ``dsched`` to see which user
  made each request the DVM passes on, the DVM must run as root - as a
  multi-user DVM does - or as ``dsched``'s own user. A DVM of any other
  user has every request it passes on taken as its own.

For example, a DVM that defers to the system scheduler on its node:

.. code-block:: sh

   prte --daemonize --system-server --scheduler system \
        --prtemca pmix_system_controller 1 --prtemca prte_elastic_mode 1

``dsched`` needs no settings of its own to work with PRRTE.


Starting either one first
-------------------------

**PRRTE first.** When ``dsched`` starts, it looks for a system
controller on its node, attaches to the one it finds, and takes the
nodes of the controller's DVM, with their slots, as the nodes it
allocates.

**dsched first.** ``dsched`` starts without a controller, and so with
no nodes: it says so, and refuses allocation requests until a
controller attaches. When PRRTE starts, it attaches to the ``dsched``
on its node, and ``dsched`` asks it for its nodes. PRRTE answers once
its DVM is ready, so the answer describes all of the DVM's nodes.

Either way, ``dsched`` ends up allocating the DVM's nodes. ``dsched``
has no source of nodes of its own: the backbone owns the inventory.

**Seeding the DVM for testing.** A DVM pointed at a scheduler usually
starts on its head node alone, since it is the scheduler's job to give
it nodes. To try ``dsched`` on a few machines, start the DVM on them
with ``--host`` or ``--hostfile`` and set ``ras_pmix_seed_pool``:

.. code-block:: sh

   prte --daemonize --system-server --scheduler system --hostfile myhosts \
        --prtemca pmix_system_controller 1 --prtemca prte_elastic_mode 1 \
        --prtemca ras_pmix_seed_pool 1

Those nodes become the DVM's default session, and ``dsched`` grants
from them as it would from any controller's nodes. Without
``ras_pmix_seed_pool``, PRRTE does not use the hosts it was given, and
says so. Seeding is meant for testing and development.

What happens from there - the inventory, resource definitions, grants
and returns - is described in :ref:`label-working-with-the-runtime`.


Naming the other explicitly
---------------------------

Discovery finds the system controller or scheduler on the node. To be
sure of the pairing, for example when testing, or when a process other
than the system one is meant, name the other side.

**From** ``dsched``: ``--controller <arg>`` names the system controller
to attach to. A controller named this way is required: if ``dsched``
cannot reach it, ``dsched`` does not start. ``<arg>`` is one of:

* ``pid:<pid>`` or ``pid:file:<path>``: the controller's pid, given
  directly or in a file;
* ``file:<path>``: a PMIx rendezvous file the controller wrote;
* ``uri:<uri>`` or ``uri:file:<path>``: the controller's PMIx URI,
  given directly or in a file;
* ``ns:<namespace>``: the controller's PMIx namespace;
* ``system``: only the system-level server;
* ``system-first``: the system-level server if there is one, else any
  server ``dsched`` may use.

See :ref:`dsched(1) <man1-dsched>`.

**From PRRTE:** ``--scheduler <arg>`` names the scheduler to attach
to. ``<arg>`` is one of:

* ``pid:<pid>``: the scheduler's pid;
* ``uri:<uri>`` or ``uri:file:<path>``: the scheduler's PMIx URI, given
  directly or in a file;
* ``ns:<namespace>``: the scheduler's PMIx namespace;
* ``system``: the system scheduler.

Each form of ``--scheduler`` is shorthand for one of the ``ras_pmix_*``
MCA parameters: ``ras_pmix_server_pid``, ``ras_pmix_uri``,
``ras_pmix_nspace`` and ``ras_pmix_system_scheduler``. Like any
command-line setting, it overrides the same parameter in the
environment or a parameter file. Giving the same parameter a different
value on the command line as well, with ``--prtemca``, is an error:
``prte`` names both settings and does not start.

Each side can report where it is for the other to use. To start
``dsched`` first and name it to PRRTE by its URI:

.. code-block:: sh

   dsched --daemonize --report-uri /path/to/dsched.uri
   prte --daemonize --system-server --scheduler uri:file:/path/to/dsched.uri \
        --prtemca pmix_system_controller 1 --prtemca prte_elastic_mode 1

To start PRRTE first and name it to ``dsched``:

.. code-block:: sh

   prte --daemonize --system-server --report-uri /path/to/prte.uri \
        --prtemca pmix_system_controller 1 --prtemca prte_elastic_mode 1
   dsched --daemonize --controller uri:file:/path/to/prte.uri

``--daemonize`` returns once each is ready to accept connections, so
the second command can follow the first at once.


Checking that they are paired
-----------------------------

Start ``dsched`` with ``-v`` to see what it attached to and which nodes
it took:

.. code-block:: none

   [node01:04242] [dsched-node01-4242,0] attached to system controller [prte-node01-4240@0,0]
   [node01:04242] [dsched-node01-4242,0] node pool: 4 nodes, 128 slots, from the system controller

When PRRTE attaches to a ``dsched`` that is already running, the same
two lines appear as it does.


Stopping and restarting
-----------------------

``dsterm`` stops ``dsched``, and ``pterm`` stops PRRTE. Either can be
stopped and started again while the other runs:

* **dsched stops.** PRRTE forgets it, and while no scheduler is
  attached, the requests PRRTE would pass to one fail. A ``dsched``
  started again attaches to PRRTE as it starts, as in `Starting either
  one first`_.

* **PRRTE stops.** ``dsched`` notes that its controller has gone, and
  keeps the nodes it had. When PRRTE starts again it attaches to
  ``dsched``, which keeps those nodes rather than taking them again:
  the nodes ``dsched`` allocates come from a system controller once,
  so a controller that drops and reconnects does not change them.


Troubleshooting
---------------

``dsched`` has no nodes to allocate
    ``dsched`` found no system controller, and no controller has
    attached to it. Check that the DVM is persistent and was started with
    ``pmix_system_controller=1``: only then is it a system controller
    for ``dsched`` to attach to, or does it attach to ``dsched``. Run
    ``dsched -v`` to see where its nodes came from.

PRRTE refuses the scheduler
    ``dsched`` is running as a user PRRTE does not accept as its
    scheduler. Run it as root or as the DVM's user, or list its user in
    ``pmix_scheduler_uids``.

Requests are served by PRRTE alone
    PRRTE was not told to defer to a scheduler. Give ``--scheduler``,
    or one of the ``ras_pmix_*`` parameters.

Requests to grow or shrink are refused
    The DVM is not in elastic mode. Set ``prte_elastic_mode=1``.

A second ``dsched`` exits at once
    A ``dsched`` is already running as the same user on that node. Only
    one can hold the scheduler's rendezvous file; stop the first with
    ``dsterm``, or use it.
