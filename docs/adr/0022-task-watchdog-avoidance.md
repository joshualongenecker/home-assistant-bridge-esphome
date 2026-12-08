# ADR-0022: Long-running work is split across timer ticks so the Task Watchdog never fires

Status: accepted (2026-12-06)
Related: ADR-0003, ADR-0005, ADR-0007, `.github/copilot-instructions.md` § Critical Invariants

## Context

The ESP32 Task Watchdog Timer reboots the device if the main loop blocks past its
timeout. The bridge has operations that would block it if run to completion in one
loop iteration: feature-bit parsing (a dozen-plus bitmasks), MQTT publishing, and
discovery. The publisher already runs on its own pinned task so it cannot starve
the loopTask watchdog (ADR-0005); everything else shares the main loop.

## Decision

- **No single loop iteration runs work that can approach the watchdog timeout.**
  Long operations are split across timer callbacks or loop ticks:
  - feature-bit parsing processes a few bitmasks per `parse_timer_callback_`
    invocation across several callbacks for the common feature ERD (0x0092), plus
    more for the appliance-specific ERDs;
  - the polling bridge budgets its MQTT operations per loop tick;
  - discovery runs are driven by the lifecycle phase machine across ticks
    (ADR-0003), not executed inline.
- **The main loop feeds the watchdog at the points where a tick can run long**:
  after the protocol-stack work and after the startup HSM `run_loop` signal
  (`esp_task_wdt_reset()`).

## Consequences

- The device never reboots from a watchdog bite during normal operation.
- The cost is added structure: work that would naturally be one loop must be
  expressed as a callback or a phase, and a new long operation must be split or
  explicitly budgeted.
- The watchdog feed points are load-bearing; removing one re-introduces the bite.

## Code anchors

- `geappliances_bridge.cpp` — the `esp_task_wdt_reset()` feed points in `loop()`.
- `protocol_stack.h` — the feed after the tight loop.
- `feature_bit_manager.{h,cpp}` — `parse_timer_callback_`, the per-tick bitmask
  budget.
- `erd_bridge_poll.cpp` — per-tick MQTT budgeting.
- `erd_cache_mqtt_publisher.cpp` — the pinned task that keeps publishing off the
  loop core (ADR-0005).