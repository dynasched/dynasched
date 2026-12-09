.. _label-quickstart:

Quick start
===========

In many cases, DynaSched can be built and installed by simply
indicating the installation directory on the command line:

.. code-block:: sh

   $ tar xf dsched-<version>.tar.bz2
   $ cd dsched-<version>
   $ ./configure --prefix=<path> |& tee config.out
   ...lots of output...
   $ make -j 8 |& tee make.out
   ...lots of output...
   $ make install |& tee install.out
   ...lots of output...

Note that there are many, many configuration options to the
``./configure`` step.  Some of them may be needed for your particular
environment; see below for descriptions of the options available.

If your installation prefix path is not writable by a regular user,
you may need to use ``sudo`` or ``su`` to run the ``make install``
step.  For example:

.. code-block:: sh

   $ sudo make install |& tee install.out
   [sudo] password for builduser: <enter your password here>
   ...lots of output...

Finally, note that VPATH builds are fully supported.  For example:

.. code-block:: sh

   $ tar xf dsched-<version>.tar.bz2
   $ cd dsched-<version>
   $ mkdir build
   $ cd build
   $ ../configure --prefix=<path> |& tee config.out
   ...etc.



A first run
-----------

To see ``dsched`` grant something, pair it with a PRRTE DVM on one
machine, ask the DVM for an allocation, run a job in it, and give it
back. This uses the example programs in ``examples/``, which
``make check`` builds in your build tree. You also need a PRRTE with
elastic support installed; :ref:`label-running-with-prrte` explains the
settings used here.

Start the DVM, and then ``dsched``, which finds the DVM on its node and
takes its nodes as the ones it allocates:

.. code-block:: sh

   $ prte --daemonize --system-server --scheduler system \
          --report-uri prte.uri \
          --prtemca pmix_system_controller 1 --prtemca prte_elastic_mode 1
   $ dsched --daemonize --report-uri dsched.uri

Ask the DVM for one node for ten minutes. PRRTE passes the request on
to ``dsched``, and passes back the answer, which names the allocation
and says what was granted:

.. code-block:: sh

   $ examples/alloc_new --uri prte.uri --nodes 1 --time 10:00
   allocation id: dsched-myhost-12345.1
   session id:    1
   nodes:         myhost
   cpus:          8

``alloc_new`` has gone, but the allocation has not: it stands until it
is released or its ten minutes are up. Run a job in it, naming it by
its id:

.. code-block:: sh

   $ prun --dvm-uri file:prte.uri --alloc-id dsched-myhost-12345.1 -n 2 hostname
   myhost
   myhost

Give it back through the DVM, and stop both:

.. code-block:: sh

   $ examples/alloc_release --uri prte.uri --id dsched-myhost-12345.1
   release of dsched-myhost-12345.1: PMIX_SUCCESS
   $ dsterm --uri file:dsched.uri
   $ pterm --dvm-uri file:prte.uri

PRRTE passes the release on to ``dsched``, ends the session, and then
tells ``dsched`` the node is free again; at the ten-minute limit, PRRTE
would have ended it by itself. Run ``dsched`` with ``-v`` instead of
``--daemonize`` to watch it grant the node, direct PRRTE to start the
session, and free the node once PRRTE reports the session over.

An allocation asked for this way does not end with the tool that asked
for it. One asked for together with its job lasts as long as the job,
and one a request ties to its requester ends with it.
:ref:`label-requesting-allocations` describes all three, and the
other route: asking ``dsched`` directly, which is for standing up a
new DVM.
