# ADR-0021: The data path uses fixed-capacity arrays, never heap-allocating containers

Status: accepted (2026-12-06)
Related: ADR-0004, ADR-0009, `.github/copilot-instructions.md` § Critical Invariants

## Context

The bridge runs on ESP32 variants (single-core C3 and dual-core) where heap
fragmentation is a live risk: the ERD publisher churns the heap continuously
(measured at ~1 500 allocations/s in the Critical Invariants notes), and a
discovery run transiently holds ~52 KB contiguous (ADR-0009). A heap-allocating
container — `std::vector`, `std::set`, any `new`-backed structure — adds an
allocation pattern the code does not control, and its growth is bounded by nothing
the code can size.

## Decision

- **The data path never uses heap-allocating containers.** Fixed-capacity arrays
  replace them wherever a collection is needed:
  - the ERD cache holds `ERD_CACHE_CAPACITY` (300) entries in a static array
    backed by the bump arena (ADR-0004);
  - the custom-ERD registry caps at `ERD_REGISTRY_MAX_EXTRA` (128) entries;
  - the polling list is a fixed `POLLING_LIST_MAX_SIZE` buffer;
  - ERD sets are sorted arrays searched by binary search — there is no hash index
    and no node-based container.
- **Capacity is chosen explicitly at the declaration**, not grown at runtime.

## Consequences

- Memory usage is predictable and container growth cannot fragment the heap, so
  the largest-free-block budget a discovery run relies on (ADR-0009) stays
  meaningful.
- Lookups are O(n) linear scan or O(log n) binary search instead of O(1); this is
  accepted because the collections are small (≤300 entries).
- Adding a collection means picking a capacity and defending it. A structure that
  needs unbounded growth is a signal the design is wrong, not a reason to add a
  container.

## Code anchors

- `erd_cache.h` — `ERD_CACHE_CAPACITY`, the static `entries[]` + arena.
- `erd_registry.h` / `erd_registry.cpp` — `ERD_REGISTRY_MAX_EXTRA`, sorted-array
  binary search.
- `erd_bridge_poll.h`, `erd_poll_list_builder.h` — `POLLING_LIST_MAX_SIZE`,
  `probe_entry_t erds[]`.