# Nexa OS 2.33 — Per-process page-fault accounting

Each process snapshot now exposes a cumulative `pageFaults` count in `ProcessInfo`, and the `ps` shell command prints it as `page_faults`.

The count combines the process's data address space and its executable-code address space. It increments when a memory translation must demand-map a missing page or page in a swapped page. Protection checks remain distinct from demand-page and swap-in events.

The virtual memory manager retains its existing system-wide `pageFaults()` total and adds `pageFaults(pid)` for address-space-level inspection. Per-address-space counters are discarded when that address space is destroyed; the system-wide total remains cumulative.

Regression tests cover:
- A process with no demand-page or swap-in events reports zero faults.
- First access to an unmapped data page increments that process's count.
- Paging a swapped page back into memory increments the owning address space's count.
- Destroying an address space clears its per-address-space counter without resetting the system-wide total.
- The `ps` output includes the process page-fault total.
