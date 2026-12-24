# Nexa OS 2.35 — Per-process memory ranking

Nexa OS adds a read-only process memory ranking command for quick inspection of resident-memory consumers.

## Shell command

Use `memtop` to list up to ten processes, ordered by resident bytes:

```text
memtop
```

Choose a row limit from 1 through 100:

```text
memtop 5
```

The output reports each process's PID/name, resident bytes, resident pages, virtual pages, swapped pages, cumulative page faults, and configured memory page limit. Processes are ordered by resident bytes in descending order. Ties use ascending PID so repeated snapshots are deterministic.

## Accounting semantics

The ranking uses the existing live `ProcessInfo` memory snapshot. Resident bytes include the process's data and executable address spaces, matching `ps`; swapped pages are shown separately and are not counted as resident bytes. Shared physical mappings are accounted in each process address space that maps them, consistent with the established per-process memory accounting semantics.

This is a point-in-time diagnostic, not a memory quota or an automatic process-killing policy. It does not mutate process state, page tables, or the scheduler.

## Validation

Kernel regression tests create two processes with different resident-page counts, execute them to completion, verify descending memory order, check the row limit, and reject invalid count arguments.
