# Nexa OS 2.34 — Per-process scheduler accounting

Nexa OS now retains scheduler activity statistics for every process in addition to the current ready-wait value.

## Process statistics

- `dispatchCount` counts how many times the scheduler selected the process.
- `totalReadyWaitTicks` accumulates simulated instruction ticks spent Ready while another process executes.
- `maxReadyWaitTicks` records the longest continuous Ready interval observed.
- The existing `readyWaitTicks` remains the current uninterrupted wait interval and resets to zero when the process is dispatched.
- The existing `ticks` value remains the number of guest instructions executed by the process.

The counters use saturating 64-bit arithmetic. They are in-memory runtime diagnostics: they are not wall-clock measurements and are not persisted in VM snapshots. Process reaping removes the owning process and its counters.

## Shell diagnostics

Use `schedstat` to print scheduler accounting for every process:

```text
schedstat
```

Use `schedstat PID` for one process:

```text
schedstat 3
```

Each row includes the PID/name, dispatch count, guest CPU ticks, cumulative Ready wait, current Ready wait, and maximum Ready wait. `ps` continues to show the current wait value alongside process and memory metrics.

## Accounting semantics

A Ready process accrues one wait tick for each successfully executed guest instruction by another process. Blocked, stopped, halted, and faulted processes do not accrue Ready wait. The active process's wait interval ends when it is dispatched. The maximum and cumulative counters retain their values across later dispatches.

These are deterministic simulator counters, not host CPU utilization or elapsed-time estimates.

## Regression coverage

The kernel regression suite checks two-process round-robin dispatch, cumulative and current wait accounting, maximum wait tracking, reset on dispatch, per-PID reporting, all-process reporting, and invalid PID handling.
