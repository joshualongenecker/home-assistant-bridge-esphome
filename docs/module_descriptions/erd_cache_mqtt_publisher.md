# ERD Cache MQTT Publisher

## Purpose

Scans the shared ERD cache and publishes updated ERDs to MQTT topics with `retain=true`. Publishing runs on ESPHome's loop task: `GeappliancesBridge::loop()` calls `erd_cache_mqtt_publisher_service()` once per pass, which publishes at most one ERD (ADR-0024). The component requires the ESP-IDF framework (`framework: type: esp-idf`).

## Public API

| Function | Description |
|----------|-------------|
| `erd_cache_mqtt_publisher_init(self, cache, mqtt_client, device_id, primary_board_address)` | Initialize with cache, MQTT client, device ID, and the primary board's detected address (mapped to the legacy no-prefix topic). Subscribes to MQTT connect/disconnect events. |
| `erd_cache_mqtt_publisher_destroy(self)` | Stop publishing, unsubscribe events, delete semaphores. |
| `erd_cache_mqtt_publisher_start(self)` | Set `started = true` so `service()` publishes. Does nothing if `work_semaphore` was not created. |
| `erd_cache_mqtt_publisher_stop(self)` | Clear `started` and take any pending wake from `work_semaphore`. Idempotent. |
| `erd_cache_mqtt_publisher_signal_work(self)` | Give `work_semaphore` so the next `service()` call publishes. Paced while the backlog is large. |
| `erd_cache_mqtt_publisher_service(self)` | Called by the bridge's `loop()` each pass. Takes a pending wake without waiting and, if connected, not paused and dependencies are valid, calls `publish_one()`. Returns `true` if an ERD was published. |
| `erd_cache_mqtt_publisher_publish_one(self)` | Publish at most one updated cache entry: snapshot, topic/hex formatting, retained publish, and publish bookkeeping. No-ops (incrementing `missed_loops`) if MQTT is disconnected or publishing is paused. Called by `service()` once per wake; exposed for tests that drive the publish path directly. |
| `erd_cache_mqtt_publisher_on_connected(self)` | Called when MQTT broker connects. Sets `mqtt_connected = true`, resets `first_round_done`. Does not reset `disconnect_start_ms` (cumulative tracking across ESPHome reconnect cycles). If disconnect duration ≥ 60 s, marks all valid cache entries as `update_required` and resets `publish_index` to 0 for full republish. |
| `erd_cache_mqtt_publisher_on_disconnected(self)` | Called when MQTT broker disconnects. Sets `mqtt_connected = false`, records `disconnect_start_ms`. |
| `erd_cache_mqtt_publisher_pause(self)` | Temporarily pause publishing. Used during HA discovery payload generation to reduce MQTT queue contention. |
| `erd_cache_mqtt_publisher_resume(self)` | Resume publishing after a pause and signal work. |
| `erd_cache_mqtt_publisher_set_time_fn(self, get_time_ms)` | Override the time source (defaults to `esphome::millis`). Useful for testing. |
| `erd_cache_mqtt_publisher_get_publish_rate(self)` | Returns the number of ERD publishes in the last 60 seconds, then resets the window. |
| `erd_cache_mqtt_publisher_first_round_done(self)` | Returns true if the publisher has completed a full cache round since the last pause. Thread-safe — acquires the state mutex. |
| `erd_cache_mqtt_publisher_get_disconnect_count(self)` | Returns the total number of MQTT disconnects since init. Thread-safe. |
| `erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(self)` | Returns the duration of the last MQTT disconnect in milliseconds. Thread-safe. |

## Architecture

### Main-Loop Service

- **No task of its own.** ESPHome's outbound MQTT queue is single-producer and every other component publishes from the loop task, so the publisher does too (ADR-0024). `publish()` only copies the message into that queue, so one ERD per pass costs the loop little.
- **Scheduling**: `service()` takes a wake from `work_semaphore` with a zero timeout and publishes at most one ERD per pass. Work is signalled via `erd_cache_mqtt_publisher_signal_work()`, which rate-limits the wake to one per 100 ms while more than 10 cache entries are dirty — boot and post-reconnect republish otherwise drain the whole cache into ESPHome's 30-slot outbound MQTT queue and overflow it. Below the threshold every call gives, so ordinary changes keep their latency. The elapsed test is an unsigned modulo difference: a window that keeps reading as open against an ancient stamp would suppress every wake forever.

**Shared state:**
- `state_mutex` protects shared state (`mqtt_connected`, `paused`, counters, `first_round_done`) from torn reads between the loop task and the MQTT connect/disconnect callbacks. It is never held across the MQTT publish.
- The cache is protected by its own mutex (`erd_cache_t.lock`); the publisher never mutates the cache directly — it snapshots under the cache lock.

**Lifecycle:**
1. `init()` creates two semaphores: `work_semaphore`, `state_mutex`
2. `start()` sets `started = true`
3. `update_publisher_state_()` gives wakes on every `loop()` iteration while a cache is attached and discovery is idle — once through `resume()`, and once by calling `signal_work()` directly. A cache update by itself does not give a wake, and either give can be deferred by the backlog pacing gate inside `signal_work()`
4. At the end of the same function, `service()` takes a wake and acquires `state_mutex` to check `mqtt_connected`, `paused`, and dependency validity
5. `service()` calls `erd_cache_mqtt_publisher_publish_one()` once
6. `stop()` clears `started` and takes any pending wake. Idempotent — safe to call multiple times.
7. `destroy()` calls `stop()`, unsubscribes events, deletes semaphores

## Publishing Flow (`erd_cache_mqtt_publisher_publish_one`)

1. Bail out (returning `false`, incrementing `missed_loops`) if MQTT is disconnected or publishing is paused
2. Fetch the next eligible entry via `erd_cache_snapshot_next_updated()` — atomically copies the payload out of the arena under the cache lock and clears `update_required`; entries with `publish_cooldown > 0` are skipped (rate limited), keeping `update_required = true` for retry
3. Build the MQTT topic: `geappliances/{device_id}/erd/0x{ERD:04x}/value` for the primary board, `geappliances/{device_id}/erd/0x{ADDR:02x}_0x{ERD:04x}/value` for secondary boards
4. Convert the binary payload to a lowercase hex string
5. Publish via `mqtt_client_publish_raw()` with `retain = true`
6. On success: `erd_cache_mark_published()` reloads the publish cooldown timer. On drop: `erd_cache_mark_unpublished()` re-sets `update_required` so the entry is picked up on the next wake.
7. Update counters (`total_published`, `publish_count_window`, `first_round_done`) under the state mutex

## Additional Fields

| Field | Type | Description |
|-------|------|-------------|
| `paused` | `bool` | True when publishing is temporarily paused (via `pause()`). `publish_one()` skips publishing while paused. |
| `first_round_done` | `bool` | True after the publisher has scanned the full cache with no pending entries since the last `pause()` or `on_connected()`. Set when the snapshot returns no entry. |
| `get_time_ms` | `uint32_t (*)(void)` | Time source function pointer. Defaults to `esphome::millis`. |
| `disconnect_start_ms` | `uint32_t` | `millis()` when MQTT disconnected; 0 if connected. Used to determine if a full republish is needed on reconnect. |
| `last_work_signal_ms` | `uint32_t` | `get_time_ms()` at the last backlog-paced `signal_work()` that actually gave the semaphore. A zero stamp means "never stamped" and disengages the gate, so at boot and at each 2^32 ms wrap calls pass through until one records a non-zero time. Read without the state mutex: a stale read is always an older stamp, so it can only ever admit one extra wake. |

## MQTT Connect/Disconnect Handling

- On connect: sets `mqtt_connected = true`, resets `first_round_done`. Does not reset `disconnect_start_ms` (cumulative tracking across ESPHome reconnect cycles). If disconnect duration ≥ 60 s, marks all valid cache entries as `update_required` for full republish.
- On disconnect: sets `mqtt_connected = false`, records `disconnect_start_ms`

When `mqtt_connected` is false, `publish_one()` skips publishing and increments `missed_loops`; `service()` also short-circuits before calling it.

## Pre-allocated Buffers

The publish path uses pre-allocated buffers in the publisher struct to avoid heap allocation and keep the loop task's stack use small:
- `topic_buf[128]` — MQTT topic string
- `hex_buf[512]` — hex payload (max 248 bytes of data = 496 hex chars + null)

## Stats

| Field | Description |
|-------|-------------|
| `total_published` | Total ERD publishes since init |
| `missed_loops` | Publish attempts skipped while MQTT disconnected or paused |
| `publish_count_window` | Publishes in the last 60 s window (reset by `get_publish_rate()`) |

## Dependencies

- `erd_cache.h` — shared ERD cache (snapshot read path)
- `i_mqtt_client.h` — MQTT publish interface and connect/disconnect events
- `i_tiny_event.h` — event subscription for MQTT connect/disconnect
- `freertos/FreeRTOS.h`, `freertos/semphr.h` — FreeRTOS semaphore and mutex APIs

## Key Design Decisions

- **Loop task only**: Publishing used to run in a FreeRTOS task pinned to core 0 (ADR-0005). That task raced the loop task on ESPHome's single-producer MQTT queue, which mixed up topics and payloads and double-freed queue buffers. With `USE_MQTT_IDF_ENQUEUE`, `publish()` does not block, so publishing moved to the loop task (ADR-0024). Do not move it back to a task.
- **Single publish path**: `service()` and the tests share one `erd_cache_mqtt_publisher_publish_one()`; there is no second synchronous implementation to drift.
- **Shared-state safety**: `state_mutex` protects shared state from torn reads. Cache access goes through the cache's own mutex.
- **Pre-allocated buffers**: The publish path uses struct-allocated buffers (`topic_buf`, `hex_buf`) to avoid heap allocation.
- **Semaphore-based signaling**: The main loop signals work via `work_semaphore`; `service()` takes it without waiting. `signal_work()` paces that signaling while a large backlog is queued, so a full-cache republish drains in roughly `count / 10` seconds instead of at main-loop rate.
- **Graceful degradation**: If `work_semaphore` creation fails, `start()` does nothing and nothing is published. If `state_mutex` creation fails, shared state is read without protection (acceptable for single-core or low-contention scenarios).
- **No cache ownership**: The publisher does not own the cache — it only reads from it. Cache lifecycle is managed by `GeappliancesBridge`.
- **No MQTT lifecycle ownership**: The publisher does not manage MQTT connections — it reacts to connect/disconnect events from `EsphomeMqttClientAdapter`.

## Testing

Covered by unit tests in `test/tests/erd_cache_mqtt_publisher_test.cpp` and `test/tests/erd_cache_mqtt_publisher_pause_test.cpp` (initialization, publish flow, pause/resume, MQTT connect/disconnect handling, rate limiting, retry-on-drop, and publish-rate tracking). Tests drive the publish path through `erd_cache_mqtt_publisher_publish_one()` and assert on the MQTT test double's recorded publishes.
