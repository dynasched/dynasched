.. _label-related-work:

Related work
============

This page collects the published work that DynaSched builds on, and
work from neighbouring fields that researchers may want to bring to
it. It is a starting point, not a complete survey.


The origins of DynaSched
------------------------

* R. H. Castain, W. W. Saylor and H. J. Siegel, "Application of
  Lagrangian Receding Horizon Techniques to Resource Management in Ad
  Hoc Grid Environments," *Heterogeneous Computing Workshop (HCW), IPDPS
  2004*.

* P. B. Luh and D. J. Hoitomt, "Scheduling of Manufacturing Systems
  Using the Lagrangian Relaxation Technique," *IEEE Transactions on
  Automatic Control* 38(7), 1993.

* P. B. Luh, X. Zhao, Y. Wang and L. S. Thakur, "Lagrangian Relaxation
  Neural Networks for Job Shop Scheduling," *IEEE Transactions on
  Robotics and Automation* 16(1), 2000.


PMIx and dynamic resources in HPC
---------------------------------

* R. H. Castain, J. Hursey, A. Bouteiller and D. Solt, "PMIx: Process
  Management for Exascale Environments," *Parallel Computing* 79:9–29,
  2018.

* A. Tarraf et al., "Malleability in Modern HPC Systems: Current
  Experiences, Challenges, and Future Opportunities," *IEEE
  Transactions on Parallel and Distributed Systems* 35(9):1551–1564,
  2024. `doi:10.1109/TPDS.2024.3406764
  <https://doi.org/10.1109/TPDS.2024.3406764>`_

* J. I. Aliaga, M. Castillo, S. Iserte, I. Martín-Álvarez and R. Mayo,
  "A Survey on Malleability Solutions for High-Performance Distributed
  Computing," *Applied Sciences* 12(10):5231, 2022.
  `doi:10.3390/app12105231 <https://doi.org/10.3390/app12105231>`_

* D. Huber, M. Streubel, I. Comprés, M. Schulz, M. Schreiber and H.
  Pritchard, "Towards Dynamic Resource Management with MPI Sessions and
  PMIx," *EuroMPI/USA '22*, ACM, pp. 57–67, 2022.
  `doi:10.1145/3555819.3555856 <https://doi.org/10.1145/3555819.3555856>`_

* D. Huber, M. Schreiber, M. Schulz, H. Pritchard and D. Holmes,
  "Design Principles of Dynamic Resource Management for
  High-Performance Parallel Programming Models," `arXiv:2403.17107
  <https://arxiv.org/abs/2403.17107>`_, 2024.

* D. Huber et al., "Dynamic Resource Management in HPC Systems using
  Dynamic Processes with PSets," *IEEE HiPC 2025*, pp. 279–289. This
  is the DynRM work.

* S. Iserte, R. Mayo, E. S. Quintana-Ortí, V. Beltran and A. J. Peña,
  "DMR API: Improving Cluster Productivity by Turning Applications into
  Malleable," *Parallel Computing* 78:54–66, 2018.
  `doi:10.1016/j.parco.2018.07.006
  <https://doi.org/10.1016/j.parco.2018.07.006>`_

* P. Sandås, S. Iserte, G. Houzeaux and A. J. Peña, "Dynamic Resource
  Management in Production HPC Clusters," `arXiv:2606.13266
  <https://arxiv.org/abs/2606.13266>`_, 2026.

.. TODO: cite the report of the European project in which Slurm was
   extended for dynamic requests (Isaías Comprés; 2024 or 2025), the
   basis of the dynamic batch reference scheduler.


Resource managers and simulation
--------------------------------

* D. H. Ahn, J. Garlick, M. Grondona, D. Lipari, B. Springmeyer and
  M. Schulz, "Flux: A Next-Generation Resource Management Framework for
  Large HPC Centers," *43rd International Conference on Parallel
  Processing Workshops (ICPPW)*, 2014. Flux's hierarchy of nested
  resource-manager instances is a precedent for DynaSched's hierarchy
  of DVMs.

* P.-F. Dutot, M. Mercier, M. Poquet and O. Richard, "Batsim: a
  Realistic Language-Independent Resources and Jobs Management Systems
  Simulator," *JSSPP 2016*, Springer LNCS, 2017.
  `doi:10.1007/978-3-319-61756-5_10
  <https://doi.org/10.1007/978-3-319-61756-5_10>`_


Dynamic resource management in other fields
-------------------------------------------

Each of these fields revises a plan while it is being carried out, as
a dynamic scheduler does. Each entry is a survey or a landmark paper
that leads into its field's literature.

* **Logistics: dynamic vehicle routing.** H. N. Psaraftis, M. Wen and
  C. A. Kontovas, "Dynamic Vehicle Routing Problems: Three Decades and
  Counting," *Networks* 67(1):3–31, 2016.
  `doi:10.1002/net.21628 <https://doi.org/10.1002/net.21628>`_.
  Also V. Pillac, M. Gendreau, C. Guéret and A. L. Medaglia, "A Review
  of Dynamic Vehicle Routing Problems," *European Journal of
  Operational Research* 225(1):1–11, 2013.
  `doi:10.1016/j.ejor.2012.08.015
  <https://doi.org/10.1016/j.ejor.2012.08.015>`_.
  It introduces the *degree of dynamism*, a way of measuring how much
  of a problem's input arrives after planning has begun.

* **Transport: on-demand fleets.** J. Alonso-Mora, S. Samaranayake, A.
  Wallar, E. Frazzoli and D. Rus, "On-demand High-capacity Ride-sharing
  via Dynamic Trip-vehicle Assignment," *PNAS* 114(3):462–467, 2017.
  `doi:10.1073/pnas.1611675114
  <https://doi.org/10.1073/pnas.1611675114>`_.
  It describes an "anytime" assignment that answers at once and
  improves the answer while time allows.

* **Airlines: disruption recovery.** J. Clausen, A. Larsen, J. Larsen
  and N. J. Rezanova, "Disruption Management in the Airline Industry —
  Concepts, Models and Methods," *Computers & Operations Research*
  37(5):809–821, 2010.

* **Manufacturing: dynamic scheduling.** D. Ouelhadj and S. Petrovic,
  "A Survey of Dynamic Scheduling in Manufacturing Systems," *Journal
  of Scheduling* 12(4):417–431, 2009.
  `doi:10.1007/s10951-008-0090-8
  <https://doi.org/10.1007/s10951-008-0090-8>`_

* **Power systems: unit commitment.** N. P. Padhy, "Unit
  Commitment — A Bibliographical Survey," *IEEE Transactions on Power
  Systems* 19(2):1196–1205, 2004.
  `doi:10.1109/TPWRS.2003.821611
  <https://doi.org/10.1109/TPWRS.2003.821611>`_.
  Lagrangian relaxation has long been a standard method in this field.

* **Markets: economic resource allocation.** R. Buyya, D. Abramson, J.
  Giddy and H. Stockinger, "Economic Models for Resource Management and
  Scheduling in Grid Computing," *Concurrency and Computation: Practice
  and Experience* 14(13–15), 2002. A preprint is `arXiv:cs/0106020
  <https://arxiv.org/abs/cs/0106020>`_.

* **Telecommunications: network slicing.** J. A. Hurtado Sánchez, K.
  Casilimas and O. M. Caicedo Rendon, "Deep Reinforcement Learning for
  Resource Management on Network Slicing: A Survey," *Sensors*
  22(8):3031, 2022. `doi:10.3390/s22083031
  <https://doi.org/10.3390/s22083031>`_
