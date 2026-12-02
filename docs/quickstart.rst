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
machine, ask it for an allocation, run a job in it, and give it back.
This uses the two example programs in ``examples/``, which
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

Ask ``dsched`` for one node for ten minutes. The answer names the
allocation, and says what was granted:

.. code-block:: sh

   $ examples/alloc_new --uri dsched.uri --nodes 1 --time 10:00
   allocation id: dsched-myhost-12345.1
   session id:    1
   nodes:         myhost
   cpus:          8

Run a job in the allocation, naming it by its id:

.. code-block:: sh

   $ prun --dvm-uri file:prte.uri --alloc-id dsched-myhost-12345.1 -n 2 hostname
   myhost
   myhost

Give it back, and stop both:

.. code-block:: sh

   $ examples/alloc_release --uri dsched.uri --id dsched-myhost-12345.1
   release of dsched-myhost-12345.1: PMIX_SUCCESS
   $ dsterm --uri file:dsched.uri
   $ pterm --dvm-uri file:prte.uri

The allocation is held until it is released, or until its ten minutes
are up, when PRRTE ends it. Run ``dsched`` with ``-v`` instead of
``--daemonize`` to watch it grant the node, direct PRRTE to start the
session, and free the node once PRRTE reports the session over.

Here the requests went to ``dsched`` directly. An application asks
through the DVM it runs in instead, and PRRTE passes the request on;
an allocation asked for that way belongs to the job that asked, and
ends when that job does. :ref:`label-working-with-the-runtime`
describes both routes.
