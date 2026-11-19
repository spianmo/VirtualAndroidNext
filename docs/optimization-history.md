# Optimization history

Every performance attempt, kept or rejected, gets one row: the hypothesis, the
disposition (Accepted, Rejected, Measured), and the lesson that outlives it.
No raw logs, paths or tables of runs. Measurements count only on Apple cores.

## Engine

| Attempt | Disposition and lesson |
| --- | --- |
| Bake the guest register's CpuState offset into the gadget instead of decoding it from the operand (prototype) | Measured: a dependent ADD chain went from about 2.1 to 1.1 ns per instruction on an M2 Max and was unchanged on the build server's cores. Specialization pays on Apple cores only, so tune there. |
| Write `FPCR` on every FP gadget | Rejected before implementation: one `msr fpcr` costs about 8 ns on an M2 Max. Install the guest FPCR at engine entry and on guest writes only. |
