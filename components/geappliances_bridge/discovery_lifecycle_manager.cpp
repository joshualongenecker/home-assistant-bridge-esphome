#include "discovery_lifecycle_manager.h"

#include <cstdio>
#include <cstring>
#include <inttypes.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "geappliances_bridge_log.h"

#ifndef USE_ESP_IDF
#error "This component requires ESPHome with framework: type: esp-idf"
#endif

#if defined(USE_ESP_IDF_STUBS)
// Unit-test harness: NVS, the OTA rollback API, the task watchdog and the
// ESPHome MQTT availability object are not available, so the hook defaults
// below are no-ops and tests inject their own recorders.
#else
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_heap_caps.h"
#include "esphome/core/application.h"
#include "esphome/core/preferences.h"
#include "esphome/components/mqtt/mqtt_client.h"
#endif

GEA_TAG(TAG) = "discovery_lifecycle_manager";

namespace esphome {
namespace geappliances_bridge {

namespace {


#if defined(USE_ESP_IDF_STUBS)

void apply_mqtt_availability(void*, ha_discovery_manager_t*) {}

bool load_discovery_record(void*, DiscoveryLifecycleManager::DiscoveryRecord*) { return false; }

void save_discovery_record(void*, const DiscoveryLifecycleManager::DiscoveryRecord&) {}

void confirm_firmware(void*) {}

// "No abort reboot armed yet", and the write always succeeds: the same view a
// working NVS gives at count 0. Tests that need the spent budget or a failing
// write inject their own recorder.
uint8_t read_abort_reboot_count(void*) { return 0; }

bool write_abort_reboot_count(void*, uint8_t) { return true; }

// "No teardown is waiting for a republish", and a write that always succeeds:
// the view a working NVS gives when the marker is clear. Tests that need the
// torn-down state or an unwritable marker inject their own recorder.
bool read_publish_pending(void*) { return false; }

bool write_publish_pending(void*, bool) { return true; }

// A heap that always fits, i.e. the view a freshly booted device gives. Tests
// that need a fragmented heap inject their own value.
uint32_t read_largest_free_block(void*) { return 0xFFFFFFFFu; }

void feed_watchdog(void*) {}

void reboot(void*) {}

#else
// NVS key for the persisted DiscoveryRecord ("disc").
constexpr uint32_t kDiscoveryNvsKey = 0x64697363u;
// ESPHome's own safe-mode counter; zeroing it marks the running firmware good.
constexpr uint32_t kSafeModeRtcKey = 233825507UL;
// NVS key for the discovery-abort reboot budget ("drab"). Separate from the
// record and from ESPHome's safe-mode counter: those are firmware-validation
// state, this counts discovery runs.
constexpr uint32_t kAbortRebootNvsKey = 0x64726162u;
// NVS key for the "a cleanup has not been republished yet" marker ("drpp").
// A separate preference rather than a DiscoveryRecord field: a record field
// would force kRecordVersion up, and a version bump makes every bridge clean
// up and republish once at the next OTA. Same reasoning as kAbortRebootNvsKey.
constexpr uint32_t kPublishPendingNvsKey = 0x64727070u;

void apply_mqtt_availability(void*, ha_discovery_manager_t* manager) {
  auto mqtt_client = esphome::mqtt::global_mqtt_client;
  if (mqtt_client == nullptr) return;
  const auto& availability = mqtt_client->get_availability();
  // Reuse ESPHome's own birth/LWT availability (default "<topic_prefix>/status")
  // so HA marks appliance entities unavailable when the bridge drops offline.
  // An empty topic (birth/will disabled) leaves availability off.
  ha_discovery_manager_set_availability(manager,
      availability.topic.c_str(),
      availability.payload_available.c_str(),
      availability.payload_not_available.c_str());
}

bool load_discovery_record(void*, DiscoveryLifecycleManager::DiscoveryRecord* out) {
  if (out == nullptr) return false;
  auto pref = global_preferences->make_preference<DiscoveryLifecycleManager::DiscoveryRecord>(
      kDiscoveryNvsKey);
  DiscoveryLifecycleManager::DiscoveryRecord stored{};
  if (pref.load(&stored)) {
    return DiscoveryLifecycleManager::decode_record(
        reinterpret_cast<const uint8_t*>(&stored), sizeof(stored), out);
  }
  // A record written by firmware with the version 4 layout: ESPHome won't load
  // a blob of another size as the current struct, so read the old size.
  auto legacy = global_preferences->make_preference<DiscoveryLifecycleManager::DiscoveryRecordV4>(
      kDiscoveryNvsKey);
  DiscoveryLifecycleManager::DiscoveryRecordV4 old{};
  if (!legacy.load(&old)) return false;
  return DiscoveryLifecycleManager::decode_record(old.bytes, sizeof(old.bytes), out);
}

void save_discovery_record(void*, const DiscoveryLifecycleManager::DiscoveryRecord& record) {
  auto pref = global_preferences->make_preference<DiscoveryLifecycleManager::DiscoveryRecord>(
      kDiscoveryNvsKey);
  pref.save(&record);
  global_preferences->sync();
  ESP_LOGD(TAG, "Stored discovery state hash=0x%08" PRIx32
           " device_id=%s api_parsing=%d filter_topics=%d valid_erds=0x%08" PRIx32,
           record.hash, record.device_id,
           record.appliance_api_parsing, record.filter_config_topics,
           record.valid_erds_fingerprint);
}

void confirm_firmware(void*) {
  // Always confirm the firmware is valid so a good OTA is not rolled back,
  // regardless of the discovery outcome.
  uint32_t val = 0;
  ESPPreferenceObject rtc_pref =
      global_preferences->make_preference<uint32_t>(kSafeModeRtcKey, false);
  rtc_pref.save(&val);
  global_preferences->sync();
  esp_ota_mark_app_valid_cancel_rollback();
  ESP_LOGI(TAG, "Safe mode counter cleared, OTA rollback cancelled");
}

uint8_t read_abort_reboot_count(void*) {
  auto pref = global_preferences->make_preference<uint8_t>(kAbortRebootNvsKey);
  uint8_t count = 0;
  if (!pref.load(&count)) return 0;
  return count;
}

bool write_abort_reboot_count(void*, uint8_t count) {
  auto pref = global_preferences->make_preference<uint8_t>(kAbortRebootNvsKey);
  if (!pref.save(&count)) {
    ESP_LOGE(TAG, "Could not persist the discovery-abort reboot count");
    return false;
  }
  global_preferences->sync();
  return true;
}

bool read_publish_pending(void*) {
  auto pref = global_preferences->make_preference<uint8_t>(kPublishPendingNvsKey);
  uint8_t pending = 0;
  if (!pref.load(&pending)) return false;
  return pending != 0;
}

bool write_publish_pending(void*, bool pending) {
  auto pref = global_preferences->make_preference<uint8_t>(kPublishPendingNvsKey);
  const uint8_t value = pending ? 1u : 0u;
  if (!pref.save(&value)) {
    ESP_LOGE(TAG, "Could not persist the pending-discovery-publish marker");
    return false;
  }
  global_preferences->sync();
  return true;
}

// MALLOC_CAP_DEFAULT is what the run's plain malloc() calls draw from. On the
// fleet's targets (C3/C6/S3, no SPIRAM heap) this equals MALLOC_CAP_INTERNAL,
// which ha_discovery_manager_start() logs; revisit if a PSRAM target ever runs
// discovery.
uint32_t read_largest_free_block(void*) {
  return static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT));
}

void feed_watchdog(void*) { esp_task_wdt_reset(); }

void reboot(void*) { esphome::App.safe_reboot(); }

#endif

}  // namespace

void DiscoveryLifecycleManager::init(
    ha_discovery_manager_t* ha_discovery_manager,
    DeviceIdentityManager& device_identity_manager,
    esphome_mqtt_client_adapter_t& mqtt_client_adapter,
    erd_cache_t* erd_cache,
    bool generate_device_config,
    bool appliance_api_parsing,
    bool filter_config_topics,
    bool (*is_ready)(void* context),
    void* is_ready_context,
    const Hooks& hooks)
{
  this->ha_discovery_manager_ = ha_discovery_manager;
  this->device_identity_manager_ = &device_identity_manager;
  this->mqtt_client_adapter_ = &mqtt_client_adapter;
  this->erd_cache_ = erd_cache;
  this->generate_device_config_ = generate_device_config;
  this->appliance_api_parsing_ = appliance_api_parsing;
  this->filter_config_topics_ = filter_config_topics;
  this->is_ready_ = is_ready;
  this->is_ready_context_ = is_ready_context;

  this->hooks_ = hooks;
  if (this->hooks_.apply_mqtt_availability == nullptr) {
    this->hooks_.apply_mqtt_availability = &apply_mqtt_availability;
  }
  if (this->hooks_.load_discovery_record == nullptr) {
    this->hooks_.load_discovery_record = &load_discovery_record;
  }
  if (this->hooks_.save_discovery_record == nullptr) {
    this->hooks_.save_discovery_record = &save_discovery_record;
  }
  if (this->hooks_.confirm_firmware == nullptr) {
    this->hooks_.confirm_firmware = &confirm_firmware;
  }
  if (this->hooks_.read_abort_reboot_count == nullptr) {
    this->hooks_.read_abort_reboot_count = &read_abort_reboot_count;
  }
  if (this->hooks_.write_abort_reboot_count == nullptr) {
    this->hooks_.write_abort_reboot_count = &write_abort_reboot_count;
  }
  if (this->hooks_.read_publish_pending == nullptr) {
    this->hooks_.read_publish_pending = &read_publish_pending;
  }
  if (this->hooks_.write_publish_pending == nullptr) {
    this->hooks_.write_publish_pending = &write_publish_pending;
  }
  if (this->hooks_.read_largest_free_block == nullptr) {
    this->hooks_.read_largest_free_block = &read_largest_free_block;
  }
  if (this->hooks_.feed_watchdog == nullptr) {
    this->hooks_.feed_watchdog = &feed_watchdog;
  }
  if (this->hooks_.reboot == nullptr) {
    this->hooks_.reboot = &reboot;
  }
  this->get_time_ms_ = &esphome::millis;

  this->set_phase_(kPhaseIdle);
  this->trigger_ = kTriggerNone;
  this->initial_publish_done_ = false;
  this->reboot_start_ms_ = 0;
  this->reboot_barrier_topic_[0] = '\0';
  this->reboot_barrier_subscribed_ = false;
  this->reboot_barrier_seq_ = 0;
  this->reboot_barrier_sent_ms_ = 0;
  this->reboot_barrier_echoed_.store(false, std::memory_order_relaxed);
  this->phase_start_ms_ = 0;
  this->progress_ms_ = 0;
  this->progress_snapshot_ = 0;
}

const char* DiscoveryLifecycleManager::phase_name(Phase phase) {
  switch (phase) {
    case kPhaseIdle: return "idle";
    case kPhaseQueuedInitial: return "initial publish queued";
    case kPhaseQueuedCleanup: return "cleanup queued";
    case kPhaseCleaning: return "cleaning topics";
    case kPhasePublishing: return "publishing";
    case kPhaseRebootPending: return "reboot pending";
    case kPhaseClaimed: return "request in progress";
  }
  return "unknown";
}

bool DiscoveryLifecycleManager::is_ready() const {
  return this->is_ready_ != nullptr &&
         this->is_ready_(this->is_ready_context_) &&
         this->device_identity_manager_ != nullptr &&
         this->device_identity_manager_->get_state() == DEVICE_ID_STATE_COMPLETE;
}

void DiscoveryLifecycleManager::set_phase_(Phase phase)
{
  this->phase_.store(static_cast<uint8_t>(phase), std::memory_order_release);
}

bool DiscoveryLifecycleManager::claim_request_(Phase target, Trigger trigger,
                                               [[maybe_unused]] const char* request)
{
  // Accept only from Idle, atomically: trigger_discovery_refresh() can run
  // off the main loop, so a plain check-then-act could let two triggers both
  // pass the Idle check and overwrite each other's trigger. The claim lands
  // in kPhaseClaimed first so loop() never observes a queued phase whose
  // trigger_ is still stale; the release store publishes trigger_ with it.
  uint8_t expected = static_cast<uint8_t>(kPhaseIdle);
  if (!this->phase_.compare_exchange_strong(expected, static_cast<uint8_t>(kPhaseClaimed),
                                            std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
    ESP_LOGW(TAG, "%s ignored: discovery is %s", request,
             phase_name(static_cast<Phase>(expected)));
    return false;
  }
  this->trigger_ = trigger;
  this->set_phase_(target);
  return true;
}

bool DiscoveryLifecycleManager::decode_record(const uint8_t* blob, size_t size,
                                              DiscoveryRecord* out) {
  if (blob == nullptr || out == nullptr) return false;
  if (size != sizeof(DiscoveryRecord) && size != kRecordV4Size) return false;
  DiscoveryRecord record{};
  memcpy(&record, blob, size);  // v4 is a prefix; the newer fields stay 0
  *out = record;
  return true;
}

void DiscoveryLifecycleManager::trigger_ota_cleanup() {
  if (!this->claim_request_(kPhaseQueuedCleanup, kTriggerOta, "Discovery cleanup")) {
    return;
  }
  ESP_LOGI(TAG, "OTA discovery cleanup queued, will execute when appliance is ready");
}

void DiscoveryLifecycleManager::trigger_discovery_refresh() {
  if (!this->claim_request_(kPhaseQueuedCleanup, kTriggerDiscoveryRefresh, "Discovery refresh")) {
    return;
  }
  ESP_LOGI(TAG, "Discovery refresh queued, will execute when appliance is ready");
}

void DiscoveryLifecycleManager::trigger_initial_discovery() {
  if (this->initial_publish_done_) return;
  if (!this->claim_request_(kPhaseQueuedInitial, kTriggerInitial, "Initial discovery")) {
    return;
  }
  ESP_LOGI(TAG, "Initial HA discovery publish queued, will execute when appliance is ready");
}

void DiscoveryLifecycleManager::trigger_pending_republish_() {
  if (!this->claim_request_(kPhaseQueuedCleanup, kTriggerPendingRepublish,
                            "Pending discovery republish")) {
    return;
  }
  ESP_LOGI(TAG, "Pending discovery republish queued, will execute when appliance is ready");
}

void DiscoveryLifecycleManager::check_discovery_changes(const char* current_device_id) {
  if (current_device_id == nullptr) {
    return;
  }
  const Phase current = this->phase();
  if (current != kPhaseIdle) {
    ESP_LOGW(TAG, "Discovery change check skipped: discovery is %s", phase_name(current));
    return;
  }
  if (!this->generate_device_config_) {
    return;
  }
  this->next_valid_erds_republishes_ = 0;

  // Refresh the availability topic before hashing: the manager's buffers are
  // only guaranteed populated at publish time, and the hash must reflect the
  // current LWT topic so a topic_prefix/node-name change triggers a republish.
  this->hooks_.apply_mqtt_availability(this->hooks_.context, this->ha_discovery_manager_);

  DiscoveryRecord stored{};
  if (!this->hooks_.load_discovery_record(this->hooks_.context, &stored)) {
    // No record means this device has never completed a publish run, so the
    // initial trigger must respect the abort budget's terminal state (issue
    // #205): a device refused by begin_publish_()'s heap gate spends the budget
    // without ever storing a record, and because the initial path goes
    // straight to begin_publish_() it never arms the pending marker either. The
    // ungated trigger therefore reboot-looped forever -- one full 75-210 s
    // publish attempt with the appliance wedged, one reboot, on every boot --
    // exactly the way the marker retrigger did before it was gated below.
    // Fresh installs are unaffected: read_abort_reboot_count() reports 0 when
    // the pref is unset, so the gate only fires after three spent attempts.
    //
    // Holding is unavoidable here, not merely convenient. With no stored record
    // there is nothing to compare against, so a later version, hash, device-id
    // or valid-ERD change is undetectable too: an OTA that regenerates the
    // discovery data will not republish while the hold stands. Discovery
    // Refresh is the only recovery -- a power cycle does not lift it, because
    // the budget lives in NVS and only a successful publish clears it.
    if (this->hooks_.read_abort_reboot_count(this->hooks_.context) >= kMaxAbortReboots) {
      ESP_LOGW(TAG, "No stored discovery record, but the discovery-abort reboot budget (%u) "
                    "is spent; holding the initial publish. Press Discovery Refresh to retry.",
               (unsigned) kMaxAbortReboots);
      return;
    }
    this->trigger_initial_discovery();
    return;
  }

  // A cleanup that tore the topics down in an earlier boot and never got its
  // republish leaves exactly this state: the stored record still matches every
  // current input (it was written by the last successful publish), so all the
  // comparisons below report "nothing changed" while the broker has no configs
  // at all. The marker is the only surviving evidence of the teardown, so it
  // forces a cleanup + republish (issue #203: a Discovery Refresh whose publish
  // run died on the heap left a refrigerator with no entities until an operator
  // pressed the button a second time).
  if (this->hooks_.read_publish_pending(this->hooks_.context)) {
    // The retrigger must not defeat the abort budget's terminal state: the
    // budget exists so a permanently failing run cannot reboot-loop, and with
    // the marker set a spent budget would otherwise turn every boot into
    // another cleanup + refused-run cycle (an NVS write and a broker pass
    // each) forever. Hold instead. The change check runs once per boot, so
    // this logs once; a manual Discovery Refresh is not budget-gated, and a
    // successful publish clears the budget and the marker together. The hold
    // also takes precedence over every change branch below it: with the marker
    // set, a concurrent hash, device-id or version change is swallowed until
    // the hold lifts -- the configs are already gone, so a second teardown
    // could only lose more. Do not "fix" that ordering.
    if (this->hooks_.read_abort_reboot_count(this->hooks_.context) >= kMaxAbortReboots) {
      ESP_LOGW(TAG, "A previous boot removed the discovery configs without republishing, "
                    "but the discovery-abort reboot budget (%u) is spent; holding the "
                    "automatic republish. Press Discovery Refresh to retry.",
               (unsigned) kMaxAbortReboots);
      return;
    }
    ESP_LOGI(TAG, "A previous boot removed the discovery configs without republishing; "
                  "cleaning old topics and republishing");
    this->trigger_pending_republish_();
    return;
  }

  // Older records have no compatible combined custom hash/config state.
  if (stored.version != kRecordVersion) {
    ESP_LOGI(TAG, "Discovery hash version changed; cleaning old topics");
    this->trigger_ota_cleanup();
    return;
  }

  const bool hash_changed =
      (stored.hash != ha_discovery_manager_data_hash(this->ha_discovery_manager_));
  const bool device_id_changed =
      (stored.device_id[0] != '\0' && strcmp(stored.device_id, current_device_id) != 0);
  const bool api_parsing_changed =
      (stored.appliance_api_parsing != this->appliance_api_parsing_);
  const bool filter_topics_changed =
      (stored.filter_config_topics != this->filter_config_topics_);
  // Only a known fingerprint counts (see set_valid_erds_fingerprint())
  const bool valid_erds_changed =
      (this->valid_erds_fingerprint_ != 0 &&
       stored.valid_erds_fingerprint != this->valid_erds_fingerprint_);

  if (hash_changed || device_id_changed || api_parsing_changed || filter_topics_changed) {
    ESP_LOGI(TAG, "Discovery state changed (hash=%s, device_id=%s, api_parsing=%s, filter_topics=%s, valid_erds=%s), cleaning old topics",
             hash_changed ? "changed" : "same",
             device_id_changed ? "changed" : "same",
             api_parsing_changed ? "changed" : "same",
             filter_topics_changed ? "changed" : "same",
             valid_erds_changed ? "changed" : "same");
    this->trigger_ota_cleanup();
    return;
  }

  if (valid_erds_changed) {
    // The only trigger read live from the appliance: bound it (see
    // kMaxValidErdsRepublishes)
    if (stored.valid_erds_republishes >= kMaxValidErdsRepublishes) {
      ESP_LOGW(TAG, "Valid-ERD set changed again after %u republishes in a row; not republishing "
                    "(the appliance's feature bits may be read inconsistently). Press Discovery "
                    "Refresh to republish.",
               (unsigned) stored.valid_erds_republishes);
      if (stored.valid_erds_stable_checks != 0) {
        stored.valid_erds_stable_checks = 0;  // the streak is broken
        this->hooks_.save_discovery_record(this->hooks_.context, stored);
      }
      return;
    }
    this->next_valid_erds_republishes_ = static_cast<uint8_t>(stored.valid_erds_republishes + 1);
    ESP_LOGI(TAG, "Discovery state changed (valid_erds=changed), cleaning old topics");
    this->trigger_ota_cleanup();
    return;
  }

  // Nothing changed. Enough checks in a row with the fingerprint unchanged
  // end a run of fingerprint-driven republishes.
  if (stored.valid_erds_republishes != 0 && this->valid_erds_fingerprint_ != 0) {
    stored.valid_erds_stable_checks++;
    if (stored.valid_erds_stable_checks >= kValidErdsStableChecksToReset) {
      stored.valid_erds_republishes = 0;
      stored.valid_erds_stable_checks = 0;
    }
    this->hooks_.save_discovery_record(this->hooks_.context, stored);
  }
}

void DiscoveryLifecycleManager::begin_cleanup_() {
  // Unlike the automatic initial publish, an explicit cleanup trigger (an OTA
  // version change or the Discovery Refresh button) intentionally proceeds
  // even when generate_device_config_ is off: stale topics from an earlier
  // firmware still need removing.
  if (!is_ready()) {
    return;
  }
  // Allocate the cleanup module's per-run topic queue before anything is
  // committed. A cleanup that cannot track the topics it removes must not
  // start, and refusing here changes neither NVS nor the broker, so the next
  // boot simply tries again.
  ha_discovery_cleanup_configure(&this->ha_discovery_manager_->cleanup,
      this->device_identity_manager_->get_device_id(),
      &this->mqtt_client_adapter_->interface, this->get_time_ms_);
  if (!ha_discovery_cleanup_start(&this->ha_discovery_manager_->cleanup)) {
    ESP_LOGE(TAG, "Discovery cleanup refused: the topic queue could not be allocated. "
                  "The existing discovery configs were left in place.");
    this->trigger_ = kTriggerNone;
    this->set_phase_(kPhaseIdle);
    return;
  }

  // Record the intent before removing anything. The point of no return for
  // Home Assistant's retained configs is the first removal publish, which only
  // happens once the phase is kPhaseCleaning, so arming the marker after the
  // allocation above is still ahead of every teardown; if the marker cannot be
  // written, nothing has been removed and the queue allocated above is
  // released again.
  const bool already_pending = this->hooks_.read_publish_pending(this->hooks_.context);
  // Skip the write when the marker is already set: a held or looping state must
  // not write NVS on every pass.
  if (!already_pending &&
      !this->hooks_.write_publish_pending(this->hooks_.context, true)) {
    ESP_LOGE(TAG, "Discovery cleanup refused: the pending-publish marker could not be "
                  "stored, so a failed republish would not be recoverable. The existing "
                  "discovery configs were left in place.");
    ha_discovery_cleanup_destroy(&this->ha_discovery_manager_->cleanup);
    this->trigger_ = kTriggerNone;
    this->set_phase_(kPhaseIdle);
    return;
  }
  if (this->trigger_ == kTriggerDiscoveryRefresh) {
    ESP_LOGI(TAG, "Starting discovery-refresh HA discovery cleanup...");
  } else if (this->trigger_ == kTriggerPendingRepublish) {
    ESP_LOGI(TAG, "Starting HA discovery cleanup to recover a torn-down publish...");
  } else {
    ESP_LOGI(TAG, "Starting OTA-triggered HA discovery cleanup...");
  }
  this->cleanup_completed_ = false;
  this->cleanup_removed_ = 0;
  this->phase_start_ms_ = this->get_time_ms_();
  // Idle timeout: measures silence from phase entry until the module removes
  // its first topic. The snapshot is seeded from the module instead of assumed
  // zero, so a re-run can never inherit a stale count.
  this->progress_ms_ = this->phase_start_ms_;
  this->progress_snapshot_ =
    ha_discovery_cleanup_total_removed(&this->ha_discovery_manager_->cleanup);
  this->set_phase_(kPhaseCleaning);
}

void DiscoveryLifecycleManager::begin_publish_() {
  // Refuse a run that cannot fit instead of starting one that dies part-way.
  // Freeing a run's buffers does not give the heap back to the next allocation
  // (see abort_publish_run_()), and a long-lived device's heap is often far
  // below what a run needs: on gea-esphome-refer a Discovery Refresh had
  // 30 388 B free when its cleanup started and 15 172 B by the time the cleanup
  // finished, against the ~53 KB ha_discovery_manager_start() allocates. The run
  // died with every config already removed and the appliance stayed entity-less.
  // Refusing costs one reboot out of the bounded budget, and the next boot
  // republishes on a clean heap -- measured at 237 568 B largest block after a
  // reset against 102 400-143 360 B after an aborted run -- because the pending
  // marker says to.
  //
  // Conservative on purpose: the run's four allocations are separate, so a heap
  // that could satisfy them out of several blocks is still refused. A false
  // refusal costs one reboot; a false acceptance would start a run already
  // known to be doomed -- ha_discovery_manager_start() fails its allocations
  // (how the #203 run died: 30 388 B free against the ~53 KB it needs) and the
  // graceful FAILED path performs the same bounded reboot, just after burning
  // the attempt and its 75-210 s.
  const uint32_t largest_block = this->hooks_.read_largest_free_block(this->hooks_.context);
  const uint32_t needed = ha_discovery_manager_run_allocation_size();
  if (largest_block < needed) {
    ESP_LOGE(TAG, "Not starting the discovery publish run: largest free block %" PRIu32
                  " B, run needs %" PRIu32 " B; rebooting to recover the heap",
             largest_block, needed);
    // Same contract as the other abort paths: the firmware is confirmed
    // whatever discovery does, so a good OTA is not rolled back because a run
    // was refused.
    this->hooks_.confirm_firmware(this->hooks_.context);
    this->abort_publish_run_();
    return;
  }

  ha_discovery_manager_init(this->ha_discovery_manager_);

  ha_discovery_manager_configure(
      this->ha_discovery_manager_,
      this->device_identity_manager_->get_device_id(),
      this->device_identity_manager_->get_model_number(),
      this->device_identity_manager_->get_serial_number(),
      this->device_identity_manager_->get_appliance_type(),
      this->filter_config_topics_,
      this->erd_cache_,
      &this->mqtt_client_adapter_->interface);
  this->hooks_.apply_mqtt_availability(this->hooks_.context, this->ha_discovery_manager_);
  ha_discovery_manager_start(this->ha_discovery_manager_);
  this->phase_start_ms_ = this->get_time_ms_();
  // Idle timeout: measures silence from phase entry until the first entity is
  // published. Seeded from the run, which init() above just zeroed.
  this->progress_ms_ = this->phase_start_ms_;
  this->progress_snapshot_ =
    ha_discovery_manager_total_published(this->ha_discovery_manager_);
  this->set_phase_(kPhasePublishing);
}

void DiscoveryLifecycleManager::finish_publish_() {
  // A discovery run ends in either COMPLETE or FAILED; is_processing() is
  // false for both, so branch on the actual state. A FAILED run (e.g. a
  // buffer-allocation or decompression error) must not be recorded as a
  // successful publish, or the next boot's change check sees a matching
  // hash and never retries.
  const bool discovery_failed =
      ha_discovery_manager_get_state(this->ha_discovery_manager_) == ha_discovery_state_failed;

  this->hooks_.confirm_firmware(this->hooks_.context);

  if (discovery_failed) {
    // abort_publish_run_() releases the discovery allocations (the ~52 KB of
    // run buffers plus tinfl state), clears run state and decides whether to
    // reboot. It never saves the record: an absent or stale record is what
    // makes check_discovery_changes() re-trigger discovery on the next boot.
    // The record alone is NOT enough for a run that followed a cleanup -- the
    // record from the previous successful publish is still stored and still
    // matches, so the change check would report "nothing changed" over a broker
    // with no configs. The marker armed in begin_cleanup_() covers that case.
    this->abort_publish_run_();
    ESP_LOGE(TAG, "HA discovery failed; not saving discovery state, will retry on next boot");
    return;
  }

  if (this->trigger_ == kTriggerInitial) {
    this->initial_publish_done_ = true;
  }
  [[maybe_unused]] const char* trigger_kind = this->trigger_ == kTriggerInitial
      ? "Initial"
      : (this->trigger_ == kTriggerDiscoveryRefresh
             ? "Refresh"
             : (this->trigger_ == kTriggerPendingRepublish ? "Pending" : "OTA"));
  // A Discovery Refresh run ends any run of fingerprint-driven republishes.
  // Decided from trigger_ (published by the claim's release store), not by
  // the refresh trigger writing the count: that may run on another task.
  const bool refresh_run = this->trigger_ == kTriggerDiscoveryRefresh;
  this->trigger_ = kTriggerNone;

  // How many configs the republish put back against how many the cleanup took
  // down. The cleanup removes every retained config under the device, i.e. the
  // previous run's set, so a shortfall is entities Home Assistant is about to
  // delete -- the loss in issue #212 was visible only to an external monitor.
  if (this->cleanup_completed_) {
    [[maybe_unused]] const uint32_t published =
        ha_discovery_manager_total_published(this->ha_discovery_manager_);
    [[maybe_unused]] const uint32_t removed = this->cleanup_removed_;
    [[maybe_unused]] const char* reason = this->next_valid_erds_republishes_ != 0 ? "valid-ERD change" : trigger_kind;
    if (published < removed) {
      ESP_LOGI(TAG, "%s republish: %" PRIu32 " configs published, %" PRIu32
                    " removed by the cleanup; %" PRIu32 " fewer than before",
               reason, published, removed, removed - published);
    } else {
      ESP_LOGI(TAG, "%s republish: %" PRIu32 " configs published, %" PRIu32
                    " removed by the cleanup",
               reason, published, removed);
    }
  }
  this->cleanup_completed_ = false;

  DiscoveryRecord record{};
  record.version = kRecordVersion;
  record.hash = ha_discovery_manager_data_hash(this->ha_discovery_manager_);
  strncpy(record.device_id,
          this->device_identity_manager_->get_device_id(),
          sizeof(record.device_id) - 1);
  record.device_id[sizeof(record.device_id) - 1] = '\0';
  record.appliance_api_parsing = this->appliance_api_parsing_;
  record.filter_config_topics = this->filter_config_topics_;
  record.valid_erds_fingerprint = this->valid_erds_fingerprint_;
  record.valid_erds_republishes = refresh_run ? 0 : this->next_valid_erds_republishes_;
  record.valid_erds_stable_checks = 0;
  this->next_valid_erds_republishes_ = 0;
  this->hooks_.save_discovery_record(this->hooks_.context, record);

  // The teardown has been republished, so the marker is no longer needed.
  // Clearing it after the record is saved means a reset between the two costs
  // one extra republish on the next boot; clearing it before would risk a boot
  // with no configs and no retry.
  if (!this->hooks_.write_publish_pending(this->hooks_.context, false)) {
    ESP_LOGW(TAG, "Could not clear the pending-publish marker; the next boot will republish "
                  "discovery once more");
  }

  // The reboot below pays for whatever the run did to the heap, so the abort
  // budget is spent for a different reason now; clearing it gives a later
  // transient failure its full set of attempts.
  if (this->hooks_.read_abort_reboot_count(this->hooks_.context) != 0) {
    this->hooks_.write_abort_reboot_count(this->hooks_.context, 0);
  }

  ESP_LOGI(TAG, "%s HA discovery publish complete; rebooting once MQTT has sent everything", trigger_kind);

  this->arm_reboot_();
}
// Failed-run contract shared by the publish-timeout abort and a FAILED run: the
// run's allocations are released and no record is saved, so the next boot's
// change check retries. The caller has already confirmed the firmware (it is
// confirmed on success too) and logged the reason.
//
// Releasing the ~52 KB does not release the fragmentation it caused. Measured on
// hardware, the largest free block after an aborted run stays at 102 400-143 360
// B for the rest of the boot against 237 568 B after a clean one: the region is
// bounded by other survivors while the publisher churns, so nothing re-coalesces
// it short of a reset. Hence the reboot -- bounded, because a failed run never
// saves the record and the next boot retries, so a permanently failing payload
// would otherwise reboot on every boot forever.
void DiscoveryLifecycleManager::abort_publish_run_() {
  ha_discovery_manager_init(this->ha_discovery_manager_);
  this->trigger_ = kTriggerNone;
  this->cleanup_completed_ = false;

  const uint8_t armed = this->hooks_.read_abort_reboot_count(this->hooks_.context);
  if (armed >= kMaxAbortReboots) {
    ESP_LOGE(TAG, "HA discovery aborted and the reboot budget (%" PRIu8
             ") is spent, staying up. Press Discovery Refresh to retry.",
             static_cast<uint8_t>(kMaxAbortReboots));
    this->set_phase_(kPhaseIdle);
    return;
  }
  if (!this->hooks_.write_abort_reboot_count(this->hooks_.context,
                                             static_cast<uint8_t>(armed + 1))) {
    // Rebooting without remembering that we rebooted is an unbounded retry
    // loop with nothing to stop it, so an unwritable counter stops recovery.
    ESP_LOGE(TAG, "HA discovery aborted but the reboot count could not be stored; not rebooting");
    this->set_phase_(kPhaseIdle);
    return;
  }
  ESP_LOGW(TAG, "HA discovery aborted; rebooting to recover the heap (attempt %" PRIu8
           " of %" PRIu8 ")",
           static_cast<uint8_t>(armed + 1), static_cast<uint8_t>(kMaxAbortReboots));
  this->arm_reboot_();
}

void DiscoveryLifecycleManager::arm_reboot_() {
  this->reboot_start_ms_ = this->get_time_ms_();
  this->reboot_barrier_subscribed_ = false;
  this->reboot_barrier_seq_ = 0;
  this->reboot_barrier_sent_ms_ = 0;
  this->reboot_barrier_echoed_.store(false, std::memory_order_release);
  const char* device_id = this->device_identity_manager_ != nullptr
      ? this->device_identity_manager_->get_device_id() : nullptr;
  const int len = snprintf(this->reboot_barrier_topic_, sizeof(this->reboot_barrier_topic_),
                           kRebootBarrierTopicFormat, device_id != nullptr ? device_id : "");
  if (device_id == nullptr || device_id[0] == '\0' || len <= 0 ||
      static_cast<size_t>(len) >= sizeof(this->reboot_barrier_topic_)) {
    // No usable topic: the drain timeout still bounds the wait
    this->reboot_barrier_topic_[0] = '\0';
  }
  this->set_phase_(kPhaseRebootPending);
}

void DiscoveryLifecycleManager::on_reboot_barrier_(const char*, const char* payload,
                                                   size_t payload_len, void* arg) {
  auto* self = static_cast<DiscoveryLifecycleManager*>(arg);
  if (self == nullptr || payload == nullptr) return;
  // Only a barrier of this reboot: "<reboot_start_ms_>:<sequence>"
  char prefix[16];
  const int n = snprintf(prefix, sizeof(prefix), "%" PRIu32 ":", self->reboot_start_ms_);
  if (n <= 0 || payload_len <= static_cast<size_t>(n) ||
      memcmp(payload, prefix, static_cast<size_t>(n)) != 0) {
    return;
  }
  self->reboot_barrier_echoed_.store(true, std::memory_order_release);
}

void DiscoveryLifecycleManager::reboot_now_([[maybe_unused]] const char* why) {
  ESP_LOGI(TAG, "Rebooting after discovery cleanup + republish (%s)...", why);
  if (this->reboot_barrier_subscribed_) {
    mqtt_client_unsubscribe(&this->mqtt_client_adapter_->interface, this->reboot_barrier_topic_);
    this->reboot_barrier_subscribed_ = false;
  }
  this->set_phase_(kPhaseIdle);
  this->hooks_.reboot(this->hooks_.context);
}

void DiscoveryLifecycleManager::run_reboot_pending_() {
  this->hooks_.feed_watchdog(this->hooks_.context);
  const uint32_t now = this->get_time_ms_();
  const uint32_t elapsed = now - this->reboot_start_ms_;

  if (this->reboot_barrier_echoed_.load(std::memory_order_acquire)) {
    ESP_LOGI(TAG, "MQTT has sent everything queued (barrier back after %" PRIu32 " ms)", elapsed);
    this->reboot_now_("MQTT drained");
    return;
  }
  if (elapsed >= kRebootDrainTimeoutMs) {
    ESP_LOGW(TAG, "MQTT did not drain within %" PRIu32 " ms (no barrier came back); rebooting anyway",
             kRebootDrainTimeoutMs);
    this->reboot_now_("drain timeout");
    return;
  }

  i_mqtt_client_t* mqtt = this->mqtt_client_adapter_ != nullptr
      ? &this->mqtt_client_adapter_->interface : nullptr;
  if (mqtt == nullptr || this->reboot_barrier_topic_[0] == '\0' || !mqtt_client_is_connected(mqtt)) {
    return;  // the drain timeout bounds the wait
  }
  if (!this->reboot_barrier_subscribed_) {
    mqtt_client_subscribe(mqtt, this->reboot_barrier_topic_, &DiscoveryLifecycleManager::on_reboot_barrier_, this);
    this->reboot_barrier_subscribed_ = true;
  }
  if (this->reboot_barrier_seq_ != 0 && now - this->reboot_barrier_sent_ms_ < kRebootBarrierRetryMs) {
    return;
  }
  char payload[24];
  const int len = snprintf(payload, sizeof(payload), "%" PRIu32 ":%" PRIu32, this->reboot_start_ms_,
                           this->reboot_barrier_seq_ + 1);
  if (len <= 0) return;
  // A dropped barrier (full queue) is retried after kRebootBarrierRetryMs like a lost one
  mqtt_client_publish_raw(mqtt, this->reboot_barrier_topic_, payload, static_cast<size_t>(len), false);
  this->reboot_barrier_seq_++;
  this->reboot_barrier_sent_ms_ = now;
}

void DiscoveryLifecycleManager::loop() {
  switch (this->phase()) {
    case kPhaseIdle:
      return;

    case kPhaseClaimed:
      // A trigger is between the claim and publishing its queued phase; the
      // next iteration will see QueuedInitial/QueuedCleanup.
      return;

    case kPhaseQueuedInitial:
      if (!this->generate_device_config_ || !is_ready()) {
        return;
      }
      ESP_LOGI(TAG, "Starting initial HA discovery publish...");
      this->begin_publish_();
      return;

    case kPhaseQueuedCleanup:
      this->begin_cleanup_();
      return;

    case kPhaseCleaning: {
      // Idle timeout on topics removed: a congested broker makes removal
      // publishes drop and retry through the cleanup module's backoff, one
      // topic per main-loop iteration, so a large cleanup can exceed any fixed
      // entry-based bound while still working. Only a run that stops removing
      // is wedged (e.g. the broker connection dropped mid-run).
      const uint32_t removed =
        ha_discovery_cleanup_total_removed(&this->ha_discovery_manager_->cleanup);
      if (removed != this->progress_snapshot_) {
        this->progress_snapshot_ = removed;
        this->progress_ms_ = this->get_time_ms_();
      }
      if (this->get_time_ms_() - this->progress_ms_ >= kPhaseTimeoutMs) {
        // Aborting is the only way the machine can accept another request in
        // this boot; the record was never saved, so the next boot's change
        // check retries too.
        ESP_LOGE(TAG, "HA discovery cleanup made no removal progress for %" PRIu32
                 " ms; aborting. Discovery Refresh or a reboot will retry.",
                 kPhaseTimeoutMs);
        ha_discovery_cleanup_destroy(&this->ha_discovery_manager_->cleanup);
        this->trigger_ = kTriggerNone;
        this->set_phase_(kPhaseIdle);
        return;
      }
      ha_discovery_cleanup_run(&this->ha_discovery_manager_->cleanup);
      if (!ha_discovery_cleanup_is_done(&this->ha_discovery_manager_->cleanup)) {
        return;
      }
      ESP_LOGI(TAG, "HA discovery cleanup complete, publishing fresh discovery...");
      // Kept for finish_publish_(): begin_publish_() re-inits the manager,
      // which zeroes the cleanup module's count.
      this->cleanup_removed_ =
        ha_discovery_cleanup_total_removed(&this->ha_discovery_manager_->cleanup);
      this->cleanup_completed_ = true;
      ha_discovery_cleanup_destroy(&this->ha_discovery_manager_->cleanup);
      this->begin_publish_();
      return;
    }

    case kPhasePublishing:
      if (ha_discovery_manager_is_processing(this->ha_discovery_manager_)) {
        // Idle timeout, not a wall-clock bound on the run: a congested broker
        // makes entities drop and retry through the manager's publish backoff,
        // and the largest runs can exceed any fixed entry-based bound while
        // still publishing. Only a run that stops publishing is wedged.
        const uint32_t published =
          ha_discovery_manager_total_published(this->ha_discovery_manager_);
        if (published != this->progress_snapshot_) {
          this->progress_snapshot_ = published;
          this->progress_ms_ = this->get_time_ms_();
        }
        if (this->get_time_ms_() - this->progress_ms_ >= kPhaseTimeoutMs) {
          ESP_LOGE(TAG, "HA discovery publish made no progress for %" PRIu32
                   " ms; aborting. Discovery Refresh or a reboot will retry.",
                   kPhaseTimeoutMs);
          // Same contract as the failed-run path: the firmware is confirmed
          // regardless of the discovery outcome, the run's allocations are
          // released, and no record is saved so the next boot retries.
          this->hooks_.confirm_firmware(this->hooks_.context);
          this->abort_publish_run_();
          return;
        }
        ha_discovery_manager_run(this->ha_discovery_manager_);
        return;
      }
      this->finish_publish_();
      return;

    case kPhaseRebootPending:
      this->run_reboot_pending_();
      return;
  }
}

}  // namespace geappliances_bridge
}  // namespace esphome
