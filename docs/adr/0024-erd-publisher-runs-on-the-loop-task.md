# ADR-0024: ERD publishing runs on the ESPHome loop task

Status: accepted (2026-12-17)
Related: ADR-0005 (superseded), ADR-0022

## Context

ADR-0005 moved ERD publishing to a FreeRTOS task pinned to core 0 because a
synchronous `esp_mqtt_client_publish()` could block the main loop for seconds.
The component has since forced `USE_MQTT_IDF_ENQUEUE`, which makes ESPHome's
`publish()` non-blocking: it copies the message into an outbound queue that
ESPHome's own MQTT task drains.

That queue is an `EventPool` plus a `LockFreeQueue`, both single-producer.
Every other ESPHome component (sensors, text sensors, status) publishes from the
loop task, so the publisher task made a second producer. On dual-core chips
(ESP32, ESP32-S3) the two ran truly in parallel (loop on core 1, publisher on
core 0); on single-core chips preemption between equal-priority tasks still
interleaved them. The race was visible as topics carrying another message's
payload in Home Assistant (a text sensor reading `0003ad79`, truncated numbers),
and the same race double-releases pool elements, double-freeing their heap
buffers. An ESP32-S3 adapter with a large ERD profile rebooted with
"exception/panic" every day or two.

## Decision

- The publisher has no task. `GeappliancesBridge::loop()` calls
  `erd_cache_mqtt_publisher_service()` once per iteration, which consumes the
  wake that `signal_work()` left and publishes at most one ERD.
- Nothing in the component publishes to MQTT from any task but the loop task.
- Backlog pacing (§2.5 of the spec) and the snapshot read path (ADR-0004) are
  unchanged.

## Consequences

- One producer for ESPHome's MQTT queue: no corrupted payloads, no double free.
- 4 KB of task stack and a TCB are freed; shutdown needs no handshake or yield.
- A publish costs the loop one queue copy. If a future change makes `publish()`
  blocking again (dropping `USE_MQTT_IDF_ENQUEUE`), publishing must not move
  back to a task; budget it per loop tick instead (ADR-0022).
- `erd_cache_mqtt_publisher.cpp` refuses to build without `USE_MQTT_IDF_ENQUEUE`
  (`#error`), so dropping the define fails the build instead of blocking the loop.

## Code anchors

- `erd_cache_mqtt_publisher.h` / `.cpp`: `service()`, `start()`, `stop()`.
- `geappliances_bridge.cpp`: `update_publisher_state_()`.
- `__init__.py`: `cg.add_define("USE_MQTT_IDF_ENQUEUE")`.
- `test/tests/erd_cache_mqtt_publisher_test.cpp`: `service_*` tests. The FreeRTOS
  stub's binary semaphore holds one wake (a give sets it, a take clears it), so the
  tests prove `service()` publishes only after `signal_work()` and follows its pacing.
