# ADR-0023: Components are wired through a pub-sub event system, not direct function pointers

Status: accepted (2026-12-06)
Related: ADR-0006, ADR-0018, `docs/reference/interfaces.md`

## Context

The bridge composes many components — the ERD client, the subscription/polling/
write bridges, the cache, the publisher, discovery, and the managers. Wiring them
with direct function pointers couples each producer to a fixed set of consumers,
and the GEA2 and GEA3 protocols (which have different event shapes) would then
need separate handler sets.

## Decision

- **Producers publish activity events; consumers subscribe.** The wiring uses the
  `tiny` library's pub-sub system (`tiny_event_subscribe` / publish). The ERD
  client publishes `read_completed`, `read_failed`, and
  `subscription_publication_received`; the bridge subscribes with lambda callbacks
  that route each event to the right manager.
- **Protocol differences are normalized at the adapter.** The GEA2-to-GEA3 adapter
  translates GEA2 events into the same GEA3 activity interface, so the bridge's
  event handlers are protocol-agnostic.

## Consequences

- Adding a consumer is a subscription, not a change to the producer; the data path
  stays decoupled and host-testable (ADR-0018).
- The event vocabulary (`signal_*` in `erd_bridge_common.h`) is a stable contract;
  renaming or reshaping an event is a breaking change for every subscriber.
- Indirection makes a call path harder to trace than a direct call; the event
  names are the map.

## Code anchors

- `lib/tiny/src/tiny_event.c`, `tiny_event_subscription.c` — the pub-sub system.
- `erd_bridge_common.h` — the `signal_*` event vocabulary.
- `gea2_erd_client_adapter.cpp`, `esphome_uart_adapter.cpp` — the protocol
  normalization seam.
- `geappliances_bridge.cpp` and the managers — the subscribers.