# GeappliancesBridge — Specification

## 1. Overview

### 1.1 Purpose

The main ESPHome component class that orchestrates the entire GE Appliances bridge. It manages UART interfaces for GEA2/GEA3 protocols, drives the startup state machine, handles MQTT connection lifecycle, and coordinates all sub-managers (autodiscovery, device identity, feature bits).

### 1.2 Responsibilities

- Own and construct all component instances (adapters, managers, bridges)
- Wire components together during `setup()`
- Drive the GEA2 tight-loop and delegate ongoing work in `loop()`
- Own the wire-level protocol machinery via the embedded `ProtocolStack` (UART adapters, GEA2/GEA3 interfaces, ERD clients, shared timer group) and drive it once per `loop()` iteration
- Expose configuration setters called by the ESPHome code generator
- Implement `IBridgeServices` so the startup HSM can request bridge actions without depending on this concrete class

### 1.3 Not Responsible For

- Assembling the device ID (`DeviceIdentityManager`)
- Determining which ERDs are valid (`FeatureBitManager` / `ErdRegistry`)
- MQTT connection lifecycle (`EsphomeMqttClientAdapter`)
- Startup phase sequencing (`StartupHsm`)
- Wire-level protocol driving (`ProtocolStack` — adapters, interfaces, ERD clients, the GEA2 tight loop, the shared timer group)

---

## 2. Public API

### 2.1 ESPHome Component Lifecycle

| Method | Description |
|--------|-------------|
| `setup()` | Initialize timer group, UART adapters, ERD clients, GEA interfaces, managers |
| `loop()` | Drive protocol stack and startup HSM |
| `dump_config()` | Log current configuration and state |
| `get_setup_priority()` | Returns `setup_priority::DATA` (600) — after MQTT (50), same as UART |
| `teardown()` | Clean up bridges and MQTT adapter |

### 2.2 Configuration Setters (called from `__init__.py` code generation)

| Setter | Description |
|--------|-------------|
| `set_gea3_uart(uart)` / `set_gea2_uart(uart)` | Configure UART interfaces |
| `set_client_address(address)` | Set the bridge's bus address (default `0xE4`) |
| `set_device_id(id)` | Pre-configure a static device ID |
| `set_mode(mode)` | Set bridge mode: POLL (0), SUBSCRIBE (1), or AUTO (2) |
| `set_polling_interval(ms)` | Set polling interval (default 10000 ms) |
| `set_appliance_api_parsing(bool)` | Enable feature bit-based ERD filtering (default true) |
| `set_generate_device_config(bool)` | Enable HA discovery payload generation (default true) |
| `set_filter_config_topics(bool)` | Filter diagnostic entities during discovery publishing (default true) |
| `add_custom_erd(erd)` | Add a custom ERD to poll |
| `set_erd_publish_rate_sensor(sensor)` | Sensor for ERD publish rate |
| `set_erd_cache_entries_sensor(sensor)` | Sensor for ERD cache entry count |
| `set_erd_cache_updates_sensor(sensor)` | Sensor for ERD cache update count |
| `set_mqtt_publish_rate_sensor(sensor)` | Sensor for MQTT publish rate |
| `set_throttle_rate_seconds(uint8_t)` | Set ERD cache throttle rate in seconds (default 1) |

---

## 3. Protected Methods

| Method | Description |
|--------|-------------|
| `handle_erd_client_activity_(args)` | Route ERD activity to appropriate manager (autodiscovery, device ID, feature bits) |
| `should_route_to_feature_bits_(erd)` | Decide whether an ERD read goes to FeatureBitManager or DeviceIdentityManager |
| `initialize_mqtt_client_()` | Create and configure the MQTT client adapter |
| `initialize_erd_bridge_()` | Initialize subscription or polling bridge based on mode |
| `loop()` → `protocol_stack_.run(gea2_pending)` | Drive GEA2/GEA3 hardware via the embedded `ProtocolStack` (see `protocol_stack.md`); the bridge computes `gea2_pending` from autodiscovery state |
| `start_feature_bit_reading_()` | Start the feature bit read sequence |
| `handle_subscription_failed()` | Handle subscription bridge failure; trigger polling fallback in AUTO mode |
| `handle_polling_failed()` | Handle polling bridge failure; clean up or recover |
| `start_custom_erd_polling_()` | Initialize polling for user-configured custom ERDs |
| `maybe_start_custom_erd_polling_()` | Guarded entry point for custom ERD polling (prevents re-initialization) |
| `log_poll_state_transitions_()` | Debug: log polling HSM state changes |

---

## 4. Startup Sequence
The bridge progresses through a linear sequence of phases via the `startup_hsm_wrapper_`:

```
startup_delay → autodiscovery → device_id → mqtt_client_init
             → feature_bits → bridge_init → subscription_watch
             → running
```

Each phase is driven by the startup HSM, which invokes `IBridgeServices` methods on the bridge to perform work and check completion.

---

## 5. Bridge Initialization Flow

During `startup_state_bridge_init`, `initialize_erd_bridge_()` runs:

1. **Apply ERD filter:** If appliance API parsing is enabled and complete, sets the valid-ERD filter on the registry.
2. **Select mode:** Determines polling vs. subscription based on mode setting and GEA2/GEA3 protocol.
3. **Build probe list:** Calls `build_poll_list_()` (which delegates to `erd_poll_list_builder`) to build the list of ERDs to probe.
4. **Initialize bridges:**
   - **Polling mode:** Initializes `erd_bridge_poll_` with the probe list, known host address, and appliance type.
   - **Subscription mode:** Initializes `erd_bridge_subscribe_` with the known host address.
   - **Write bridge:** Always initialized with the real host address from `autodiscovery_manager_.get_host_address()` (autodiscovery completes before bridge init).

---

## 6. Protocol Stack Driving

The wire-level protocol machinery lives in the embedded `ProtocolStack` (see `protocol_stack.md`). Each `loop()` iteration computes `gea2_pending` from autodiscovery state and calls `protocol_stack_.run(gea2_pending)`, which executes the GEA2 tight loop (100 ms wall-clock, 200 ms hard cap) when GEA2 work is in flight, the GEA3 iteration (10 ms) otherwise, or a timer-only iteration with no UART configured. A manual millisecond counter inside the stack drives the GEA2 interface's internal timers without starving the shared timer group.

| Constant | Value | Description |
|----------|-------|-------------|
| `kGea2LoopDurationMs` | 100 ms | Wall-clock duration for GEA2 tight loop |
| `kGea3LoopDurationMs` | 10 ms | Wall-clock duration for GEA3 protocol tick |

---

## 7. Data Structures

Key member variables:

| Member | Type | Description |
| `startup_hsm_wrapper_` | `startup_hsm_wrapper_t` | Startup state machine wrapper (embeds `tiny_hsm_t` and `IBridgeServices*`) |
| `protocol_stack_` | `ProtocolStack` | Wire-level protocol machinery: UART adapters, GEA2/GEA3 interfaces, ERD clients, GEA2→GEA3 adapter, buffers, GEA2 tick source, shared timer group (see `protocol_stack.md`) |
| `uart_` / `gea2_uart_` | `UARTComponent*` | UART interfaces |
| `erd_cache_` | `erd_cache_t` | Shared ERD cache |
| `erd_cache_publisher_` | `erd_cache_mqtt_publisher_t` | MQTT publisher |
| `erd_registry_` | `ErdRegistry` | Valid/registered ERD tracking |
| `mqtt_client_adapter_` | `esphome_mqtt_client_adapter_t` | MQTT adapter (`.initialized` replaces the old `mqtt_client_adapter_initialized_` flag) |
| `erd_bridge_subscribe_` | `erd_bridge_subscribe_t` | Subscription bridge |
| `erd_bridge_poll_` | `erd_bridge_poll_t` | Polling bridge |
| `erd_write_bridge_` | `erd_write_bridge_t` | Write bridge |
| `autodiscovery_manager_` | `AutodiscoveryManager` | Appliance discovery |
| `device_identity_manager_` | `DeviceIdentityManager` | Device ID generation |
| `feature_bit_manager_` | `FeatureBitManager` | Feature bit reading (`is_initialized()` replaces the old `feature_bit_reading_started_` flag) |
| `custom_erds_[CUSTOM_ERDS_MAX]` | `tiny_erd_t[128]` | User-configured custom ERDs |
| `poll_probe_list_[POLLING_LIST_MAX_SIZE]` | `uint16_t[649]` | Pre-built probe list |

### 7.1 Data-Plane Phase Machine

Eleven independent booleans (`erd_bridge_initialized_`, `subscription_bridge_initialized_`, `polling_bridge_initialized_`, `write_bridge_initialized_`, `custom_erd_polling_started_`, `steady_state_reached_`, `mqtt_client_adapter_initialized_`, `feature_bit_reading_started_`, `gea2_protocol_active_`, `erd_cache_publisher_paused_`, `discovery_just_resumed_`) were only valid in the handful of combinations the previous `loop()` source order happened to produce. They are replaced by three small machines:

| Machine | States | Replaces |
|---------|--------|----------|
| `DataPlanePhase data_plane_phase_` | `kIdle`, `kPolling`, `kSubscription`, `kSubscriptionCustomPolling`, `kSubscriptionSettled` | `erd_bridge_initialized_`, `subscription_bridge_initialized_`, `polling_bridge_initialized_`, `write_bridge_initialized_`, `custom_erd_polling_started_` |
| `DataPlaneReadiness data_plane_readiness_` | `kNotSteady`, `kSteady` (one-way latch) | `steady_state_reached_` |
| `PublisherPausePhase publisher_pause_phase_` | `kIdle`, `kPaused`, `kResuming` | `erd_cache_publisher_paused_`, `discovery_just_resumed_` |

Two more booleans became owner-side state instead of bridge-side copies: `mqtt_client_adapter_initialized_` → `mqtt_client_adapter_.initialized` (set by `esphome_mqtt_client_adapter_init()`, cleared by `destroy()`), and `feature_bit_reading_started_` → `feature_bit_manager_.is_initialized()` (true once `init()` installed an ERD client; `cleanup()` resets it). `gea2_protocol_active_` became `protocol_stack_.set_gea2_active()`.

Phase transitions (all inside `initialize_erd_bridge_()`, `start_custom_erd_polling_()`, `handle_polling_failed()`, `handle_subscription_failed()`, and `teardown()`):

```text
kIdle --initialize_erd_bridge_()--> kPolling | kSubscription
kSubscription --start_custom_erd_polling_()--> kSubscriptionCustomPolling | kSubscriptionSettled
kSubscriptionCustomPolling --handle_polling_failed()--> kSubscription
kSubscription* --handle_subscription_failed()--> kPolling   (AUTO-mode fallback rebuild)
any phase --teardown()--> kIdle
```

The phase never returns to `kIdle` before teardown: the write bridge is initialized at the end of `initialize_erd_bridge_()` on every path and destroyed only in `teardown()`. `is_bridge_initialized()` is `data_plane_phase_ != kIdle`; the getters `get_subscription_state()` / `get_polling_state()` return `*_state_none` when the phase does not imply a live bridge of that kind (`phase_has_subscription_bridge()` / `phase_has_polling_bridge()`), so a stale bridge struct can never be read through the public interface.

---

## 8. Invariants

1. **IBridgeServices implementation:** `GeappliancesBridge` implements `IBridgeServices`, the abstract contract consumed by the startup HSM. This eliminates `friend` declarations and lets the HSM be unit-tested with a mock.
2. **Probe list ownership:** The `poll_probe_list_` member stores the built probe list so the pointer passed to `erd_bridge_poll_init()` remains valid across the probe phase.
3. **ERD cache publisher delegation:** The `erd_cache_mqtt_publisher_` drains `update_required` entries from the shared cache and publishes them to MQTT from its own background task — one entry per wake, and paced while the backlog is large (publisher spec §2.5) — decoupling the bridges from direct MQTT interaction.
4. **Single appliance:** The bridge operates with a single discovered appliance address.
5. **Fixed capacity arrays throughout:** All data structures use fixed-capacity arrays to avoid heap allocation (custom ERDs: `CUSTOM_ERDS_MAX` = 128, probe list: `POLLING_LIST_MAX_SIZE` = 659, ERD cache: `ERD_CACHE_CAPACITY` = 300).

---

## 9. Dependencies

| Dependency | Role |
|------------|------|
| ESPHome `Component` base class | Lifecycle (setup, loop, teardown) |
| ESPHome `uart::UARTComponent` | UART interfaces |
| ESPHome `mqtt::MQTTClientComponent` | MQTT client |
| `tiny_gea3_interface`, `tiny_gea3_erd_client` | GEA3 protocol stack |
| `tiny_gea2_interface`, `tiny_gea2_erd_client` | GEA2 protocol stack |
| `AutodiscoveryManager` | Appliance discovery |
| `DeviceIdentityManager` | Device ID generation |
| `FeatureBitManager` | Feature bit reading |
| `esphome_uart_adapter` | UART → i_tiny_uart |
| `esphome_mqtt_client_adapter` | ESPHome MQTT → i_mqtt_client |
| `gea2_erd_client_adapter` | GEA2 → GEA3 interface |
| `erd_bridge_subscribe`, `erd_bridge_poll`, `erd_write_bridge` | ERD bridges |
| `erd_poll_list_builder` | Probe list construction |
| `erd_registry` | Valid/registered ERD tracking |
| `erd_cache_mqtt_publisher` | Cache → MQTT publishing |
| `erd_bridge_common.h` | Shared signals, timing, utilities |
| `tiny_hsm`, `tiny_timer` | State machine and timer infrastructure |

---

## 10. Known Limitations

1. **Single appliance:** The bridge operates with a single discovered appliance address. Multi-appliance support would require significant architectural changes.
2. **Fixed capacity arrays:** All data structures use fixed-capacity arrays. If the appliance supports more ERDs than the cache can hold (`ERD_CACHE_CAPACITY` = 300 entries, or its 4096-byte arena), the entry is not cached and a warning is logged (`erd_cache_update_locked()` in `erd_cache.cpp`, once per condition) — the drop is reported, not silent.
3. **No rollback:** The startup sequence is linear — once a phase completes, it does not re-run. If a phase fails, the bridge continues with fallback values.
4. **GEA2 tight loop blocks the main loop:** During the 100 ms GEA2 tight loop, the ESPHome main loop is blocked. This is necessary for correct GEA2 half-duplex operation but limits the responsiveness of other ESPHome components during that window.
5. **Startup HSM bridge access:** The startup HSM uses the `container_of` pattern via `services_from_hsm()` to recover the `IBridgeServices` pointer from the embedded `startup_hsm_wrapper_t`. This avoids a static global back-pointer and keeps the HSM self-contained.

## 11. HA Discovery Integration

The bridge integrates Home Assistant MQTT discovery via the `ha_discovery_manager_` and coordinates with the `erd_cache_publisher_` to avoid MQTT queue contention during discovery payload generation and cleanup.

**Discovery does not run on normal boots.** HA discovery topics are retained on the MQTT broker, so the bridge skips discovery on regular reboots. Discovery runs in four scenarios:

1. **Fresh install** (no stored state in NVS): initial discovery publish → reboot
2. **Discovery data hash changed** (firmware update changed discovery definitions): cleanup → publish → reboot
3. **Device ID changed** (different appliance or config change): cleanup → publish → reboot
4. **Discovery Refresh button pressed**: cleanup → publish → reboot

Change detection runs in `check_steady_state()` (not `setup()`), since device identity is not available until steady state is reached. After each successful publish, a `DiscoveryRecord {version, hash, device_id, appliance_api_parsing, filter_config_topics, valid_erds_republishes, valid_erds_stable_checks, valid_erds_fingerprint}` struct is stored in NVS for comparison on the next boot.

### 11.1 Configuration Flags

Two boolean configuration flags control discovery behavior. Both are set via the ESPHome code generator during `setup()` and read by `loop()` to gate discovery actions.

| Flag | Default | Description |
|------|---------|-------------|
| `generate_device_config_` | `true` | When `true`, the bridge checks for discovery changes (hash, device ID, appliance_api_parsing, or filter_config_topics) at steady state and runs cleanup + republish if needed. Also enables the initial discovery publish on fresh installs. When `false`, all automatic discovery change detection is skipped. The Discovery Refresh button always works regardless of this flag (it's a user-initiated manual action). Normal boots skip discovery regardless (topics retained by MQTT broker). |
| `filter_config_topics_` | `true` | When `true`, the discovery manager filters out internal/diagnostic entities during discovery publishing. Passed to `ha_discovery_manager_configure()`. |

**Configuration setters:**

```cpp
void set_generate_device_config(bool generate_device_config);
void set_filter_config_topics(bool filter_config_topics);
```

Both setters store their value directly into the corresponding member variable. They are called from `__init__.py` during ESPHome code generation based on the user's YAML configuration.

### 11.2 Discovery State Fields

| Field | Type | Description |
|-------|------|-------------|
| `publisher_pause_phase_` | `PublisherPausePhase` | Publisher pause machine (`kIdle` / `kPaused` / `kResuming`), replacing the old `erd_cache_publisher_paused_` / `discovery_just_resumed_` boolean pair. `kPaused` while `ha_discovery_manager_is_processing()` holds or the lifecycle is in `kPhasePublishing` or `kPhaseRebootPending` (so ERD values do not refill the MQTT queue while the reboot is waiting for it to drain); on resume the phase becomes `kResuming` and returns to `kIdle` once `erd_cache_mqtt_publisher_first_round_done()` confirms the post-resume drain finished — so the "Device is in steady state" log fires exactly once per pause cycle. |

The following state variables were previously members of `GeappliancesBridge` but have been extracted into their respective managers:

| Variable | Owner |
|----------|-------|
| `phase_` | `DiscoveryLifecycleManager` |
| `trigger_` | `DiscoveryLifecycleManager` |
| `initial_publish_done_` | `DiscoveryLifecycleManager` |
| `reboot_start_ms_` | `DiscoveryLifecycleManager` |
| `phase_start_ms_` | `DiscoveryLifecycleManager` |
| `last_erd_publish_rate_publish_` | `DiagnosticSensorPublisher` |
| `last_erd_cache_stats_publish_` | `DiagnosticSensorPublisher` |
| `last_mqtt_disconnect_stats_publish_` | `DiagnosticSensorPublisher` |

`DiscoveryLifecycleManager` keeps its lifecycle in one `Phase` value instead of the cluster of independent booleans it used to carry, which were only valid in the handful of combinations the previous `loop()` source order happened to produce:

| Phase | Meaning |
|-------|---------|
| `kPhaseIdle` | Nothing running; accepts the next request |
| `kPhaseQueuedInitial` | Initial publish requested, waiting for readiness |
| `kPhaseQueuedCleanup` | Cleanup + republish requested, waiting for readiness |
| `kPhaseCleaning` | Deleting stale discovery topics |
| `kPhasePublishing` | A discovery run is in flight |
| `kPhaseRebootPending` | Published and recorded; rebooting once MQTT has drained (barrier echoed) or after `kRebootDrainTimeoutMs` |
| `kPhaseClaimed` | Transient: a trigger won the atomic claim from Idle and is recording `trigger_` before publishing the queued phase; `loop()` treats it as busy |

```text
Idle --trigger_initial_discovery()--> Claimed --(trigger recorded)--> QueuedInitial
Idle --trigger_ota_cleanup() / trigger_discovery_refresh()--> Claimed --(trigger recorded)--> QueuedCleanup
QueuedInitial --ready--> Publishing
QueuedCleanup --ready--> Cleaning
Cleaning --cleanup done--> Publishing
Cleaning --kPhaseTimeoutMs with no topic removed--> Idle  (aborted, no record)
Publishing --run failed--> RebootPending       (budget left) / Idle (spent)
Publishing --kPhaseTimeoutMs with no successful publish--> same as a failed run
Publishing --run complete--> RebootPending
RebootPending --barrier echoed (MQTT drained) or kRebootDrainTimeoutMs--> Idle
```

`trigger_` (`kTriggerNone` / `kTriggerOta` / `kTriggerDiscoveryRefresh` / `kTriggerInitial`) records why the current phase was entered. It is orthogonal to the phase because the same cleanup → publish → reboot sequence runs for every trigger. `initial_publish_done_` is the one piece of state outside the phase: a sticky latch that keeps a fresh install from publishing twice in the same boot if the NVS record never landed.

### 11.3 Discovery Change Detection (check_steady_state())

When steady state is first reached, `check_steady_state()` calls `discovery_lifecycle_manager_.check_discovery_changes()` with the current device ID. The method loads a `DiscoveryRecord {version, hash, device_id, appliance_api_parsing, filter_config_topics, valid_erds_republishes, valid_erds_stable_checks, valid_erds_fingerprint}` struct through the injected `load_discovery_record` hook (NVS preferences key `0x64697363u` / "disc" on the device).

The outcomes are:

- **No stored state (fresh install):** `trigger_initial_discovery()` is called. The bridge will publish discovery topics without cleanup, then reboot. This trigger is gated on the discovery-abort reboot budget (section 11.6): with `kMaxAbortReboots` (3) attempts already spent and no record stored, the boot logs "No stored discovery record, but the discovery-abort reboot budget (3) is spent; holding the initial publish" and stays idle. The initial path never arms the pending-publish marker, so an ungated trigger would re-run a doomed attempt on every boot forever. Only a Discovery Refresh press retries — a power cycle does not, because the count is in NVS and only a successful publish clears it.
- **Record version differs:** `trigger_ota_cleanup()`; the layout or payload format changed. A version 4 record (104 bytes, no fingerprint) is still read: the loader falls back to that size, so an upgraded device cleans up and republishes once instead of taking the fresh-install path.
- **Hash, device ID, appliance_api_parsing, or filter_config_topics changed:** `trigger_ota_cleanup()` is called. The bridge will clean old topics, publish fresh discovery, and reboot.
- **Valid-ERD fingerprint changed:** `trigger_ota_cleanup()` as above, within a bound (below).

Every publish that followed a cleanup logs, at INFO, how many configs it published against how many the cleanup removed (the previous run's retained set), naming the valid-ERD change when that was the trigger, e.g. `valid-ERD change republish: 155 configs published, 167 removed by the cleanup; 12 fewer than before`. A shortfall is entities Home Assistant is about to delete.
- **No changes detected:** Nothing happens. The bridge proceeds normally with retained topics on the broker.

The hash is compared against `HA_DISCOVERY_DATA_HASH`, a compile-time constant generated by the discovery pipeline. The device ID is compared against the current value from `DeviceIdentityManager`. The config flags are compared against the current YAML values.

The **valid-ERD fingerprint** is what discovery is filtered by: FNV-1a over the host address, the distinct secondary-board addresses the configuration names (custom ERDs with an explicit board address, ascending; the primary sentinel `0xFF` is skipped), and the sorted valid-ERD set in `ErdRegistry`. The bridge sets it (`set_valid_erds_fingerprint()`) just before the check. It changes when the bridge moves to another host board, a configuration change adds or removes a secondary board, or firmware changes the feature bits, which would otherwise leave the published entity list stale.

Board liveness is deliberately not an input (issue #212, #210 item 6). The fingerprint used to hash the board addresses present in the ERD cache, so one boot where a configured secondary board did not answer changed it, and the cleanup + republish that followed dropped that board's lines (the run filters by the cache) and Home Assistant deleted its entities: 12 of 167 on `gea-esphome-waterheaters3` when board `0x62` went silent. Now the configured boards are hashed, and a configured board ERD is published whether or not it is cached (`ha_discovery_manager_set_configured_board_erds()`, set in `setup()`), so a silent board leaves its entities stale instead of deleted, and nothing republishes when it comes back.

Changing the fingerprint's inputs changes every bridge's stored fingerprint once, so the first boot on firmware with this change normally does one fingerprint republish (cleanup, republish, reboot). That republish is subject to the usual gates, not guaranteed: a bridge whose record already holds `kMaxValidErdsRepublishes` (2) fingerprint republishes in a row logs "Valid-ERD set changed again after 2 republishes in a row; not republishing" and skips it, and the pending-publish and abort-budget branches above take precedence over every change check. A bridge that flip-flopped on the old cache-derived fingerprint is the likely case for the first. On such a bridge the published set stays as it was until a Discovery Refresh press. `kRecordVersion` was not bumped: the record layout is unchanged, and a version bump (ungated) would only replace that fingerprint republish with a version-change one. It is 0, and this trigger inert, whenever there is no valid-ERD filter: with `appliance_api_parsing: false`, or when the feature bits produced no valid ERDs (for example the common feature ERD 0x0092 could not be read). A 0 never triggers a republish.

Unlike the other inputs, the fingerprint is read live from the appliance, and feature-bit reads may fail partially, so it is bounded: after `kMaxValidErdsRepublishes` (2) republishes in a row caused only by the fingerprint, further fingerprint changes are logged and ignored until the fingerprint has been seen unchanged at `kValidErdsStableChecksToReset` (3) checks in a row. A set that flaps between boots keeps breaking that streak, so it cannot republish and reboot forever. Discovery Refresh, or any other discovery change, resets the count. The check runs at each steady-state transition, which is every boot and every Reconnect Appliance press.

### 11.4 loop() Delegation

Each `loop()` iteration delegates discovery and diagnostic work to the extracted managers:

1. **Update publisher state:** Call `update_publisher_state_()` to pause the publisher's background task while Home Assistant discovery is generating payloads, and to resume it otherwise. Both of an iteration's wakes of the publisher come from here: `erd_cache_mqtt_publisher_resume()` gives `work_semaphore` after clearing `paused`, and the function then calls `erd_cache_mqtt_publisher_signal_work()` directly when a cache is attached and discovery is not active.

2. **Discovery lifecycle:** Delegates to `discovery_lifecycle_manager_.loop()`, which advances the discovery phase machine by at most one transition per call: initial publish (fresh install), cleanup + republish (hash/device ID change or Discovery Refresh), and the final reboot. The machine gates on steady state, MQTT initialization, and device ID completion, and handles the full lifecycle: optional cleanup, discovery publishing, safe-mode counter clearing, OTA rollback cancellation, NVS state storage, and the final reboot delay.

3. **Diagnostic sensor publishing:** Delegates to `diagnostic_sensor_publisher_.loop()`, which publishes ERD publish rate, MQTT publish rate, ERD cache stats, and MQTT disconnect stats at their configured intervals (~60 seconds).

### 11.5 trigger_discovery_refresh() Flow

`trigger_discovery_refresh()` is now a **public** method (previously protected with `friend DiscoveryRefreshButton`). It delegates to `discovery_lifecycle_manager_.trigger_discovery_refresh()`.

The actual behavior is implemented in `DiscoveryLifecycleManager`:

1. **Atomic claim:** CAS `phase_` from `kPhaseIdle` to the transient `kPhaseClaimed`. If the CAS fails (any other phase, including a concurrent claim that won first), log a warning naming the request and the current phase and return. "One phase at a time" is the invariant the enum enforces, and the CAS makes it hold across cores.
2. **Queue the request:** Set `trigger_` to `kTriggerDiscoveryRefresh`, then publish it with a release store of `kPhaseQueuedCleanup`, and log "Discovery refresh queued, will execute when appliance is ready".

No guard checks for steady state, MQTT readiness, or device ID are performed at press time. The request is queued and will execute in `loop()` once all prerequisites are met. This allows the user to press the button at any time, even during startup.

### 11.6 NVS State Storage and Reboot Preparation

After a successful discovery run, `DiscoveryLifecycleManager::finish_publish_()` performs several steps before arming the reboot. Each host-environment step goes through an injected hook, so the phase machine runs identically on the device and in the unit-test harness:

1. **Confirm the firmware** (`confirm_firmware`): writes `0` to the ESPHome preferences key matching `SAFE_MODE_RTC_KEY` (233825507UL), syncs immediately, and calls `esp_ota_mark_app_valid_cancel_rollback()`. This prevents the device from entering safe mode due to rapid reboots during the cleanup → publish → reboot cycle, and marks the current OTA partition valid so the bootloader does not roll back. It runs for a failed run too, so a good OTA is never rolled back because discovery failed.
2. **Store the discovery record** (`save_discovery_record`): saves `DiscoveryRecord {version, hash, device_id, appliance_api_parsing, filter_config_topics, valid_erds_republishes, valid_erds_stable_checks, valid_erds_fingerprint}` to NVS preferences (key `0x64697363u` / "disc"). The `hash` field is `ha_discovery_manager_data_hash()`, `device_id` comes from `DeviceIdentityManager`, both config flags from the current YAML configuration, and `valid_erds_fingerprint` from the bridge (section 11.3), with the fingerprint-republish count and a zeroed stable-check streak. This stored state is compared against on the next boot to detect changes requiring cleanup. `version` is `kRecordVersion`, bumped whenever the record layout changes.

A **failed** run (or one refused by the largest-free-block gate in `begin_publish_()`) skips the record and goes through `abort_publish_run_()` instead: the run's allocations are released, `kMaxAbortReboots` (3) reboots in NVS (key `0x64726162u` / "drab") bound the recovery, and each reboot gives the clean heap a failed run cannot restore. Leaving the stored record stale or absent is what makes the next boot retry — which is why both automatic retriggers (the pending-publish marker and the absent-record initial publish) check the spent budget before starting, and why a spent budget ends in a logged hold rather than another attempt.

### 11.7 Integration with ha_discovery_manager

The bridge owns a `ha_discovery_manager_t` instance (`ha_discovery_manager_`). The manager is driven by `DiscoveryLifecycleManager` from `loop()` via delegation:

- **Configuration:** `ha_discovery_manager_configure()` is called when discovery starts (during any discovery path: initial publish, change-triggered cleanup, or Discovery Refresh), passing the device identity (ID, model, serial, appliance type), the `filter_config_topics_` flag, the ERD cache, and the MQTT client interface.
- **Start:** `ha_discovery_manager_start()` transitions the manager from `IDLE` to `BUILDING`.
- **Drive:** `ha_discovery_manager_run()` is called each `loop()` iteration while `ha_discovery_manager_is_processing()` returns `true`. This advances the manager through its state machine, decompressing JSONL chunks and publishing discovery payloads at a rate-limited interval (50 ms).
- **Completion:** When the manager reaches `COMPLETE` or `FAILED` state, `ha_discovery_manager_is_processing()` returns `false`, signaling that discovery publishing is done.

### 11.8 Integration with ha_discovery_cleanup

The cleanup module is accessed via `ha_discovery_manager_.cleanup` and driven by `DiscoveryLifecycleManager`. All cleanup paths (hash/device ID change, Discovery Refresh) use the same cleanup module; initial publish skips cleanup entirely.

`DiscoveryLifecycleManager` handles the full lifecycle:

- **Configuration:** `ha_discovery_cleanup_configure()` is called with the device ID, MQTT client interface, and time source.
- **Start:** `ha_discovery_cleanup_start()` begins the cleanup process.
- **Drive:** `ha_discovery_cleanup_run()` is called each `loop()` iteration while the phase is `kPhaseCleaning`.
- **Completion:** `ha_discovery_cleanup_is_done()` returns `true` when all phases are complete. `DiscoveryLifecycleManager` then destroys the cleanup module, resets the discovery manager, and proceeds to publish fresh discovery topics.

### 11.9 Reboot with safe_reboot()

After cleanup and discovery publishing complete, `DiscoveryLifecycleManager` reboots using `esphome::App.safe_reboot()` instead of `esphome::App.reboot()` (the `reboot` hook). `safe_reboot()` performs a graceful MQTT disconnect before resetting, ensuring a clean session end on the broker. This prevents the broker from thinking the device is still connected, which could cause stale availability topics or delayed reconnection events.

Before the reboot, the reboot waits until MQTT has sent everything queued before it: it subscribes to `geappliances/<device_id>/bridge/reboot_barrier`, publishes a non-retained barrier message there (`<reboot start ms>:<n>`, re-sent every 2 s, `kRebootBarrierRetryMs`) and reboots when the broker delivers that message back. MQTT keeps one connection's messages in order, so the echo proves every earlier publish (discovery configs and the ERD values that queued up behind them) has left the device. If the barrier never returns (MQTT down, broker gone) the device reboots anyway after 60 s (`kRebootDrainTimeoutMs`). ESPHome's MQTT teardown waits on the esp-mqtt client lock; if the MQTT task is still blocked writing a backlog, the main loop stalls in that shutdown long enough to trip the 5 s task watchdog on single-core chips, so the drain matters more than the delay it replaces. The reboot also defragments the heap after the memory-intensive cleanup and publish cycle.

### 11.10 Publisher Pause/Resume Rationale

The ERD cache publisher is paused during discovery activity to avoid competing for the ESP-IDF MQTT task's inbound/outbound queues. Without pausing, the background publisher task would continue draining cache updates while the discovery manager publishes config payloads, potentially causing:

- MQTT queue overflow, leading to dropped messages
- Retained-clear messages from cleanup being overwritten by late cache publishes
- Unpredictable ordering of discovery config vs. value messages on the broker

The pause also covers `kPhaseRebootPending`: the reboot waits for the MQTT queue to drain, and a resumed publisher would keep refilling it. The publisher resumes after the reboot.

The pause/resume cycle ensures a clean separation: discovery messages are published without interference, then the cache publisher resumes and drains accumulated updates. The `first_round_done` mechanism confirms the publisher has completed a full cache round after resuming, returning `publisher_pause_phase_` from `kResuming` to `kIdle`. The `data_plane_readiness_` latch (`kSteady`) is set by `check_steady_state()` (called from the startup HSM), which also triggers discovery change detection at that point; this is the signal that gates HA discovery startup.
