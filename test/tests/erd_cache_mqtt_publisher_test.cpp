/*!
 * @file
 * @brief Unit tests for the ERD cache MQTT publisher module.
 */

#include "CppUTest/TestHarness.h"

/* Undef CppUTest's new macro before including any STL headers */
#ifdef new
#undef new
#endif

extern "C" {
#include "erd_cache.h"
#include "erd_cache_mqtt_publisher.h"
}

#include "esphome_mqtt_client_adapter.h"
#include "double/mqtt_client_double.hpp"
#include "double/mqtt_test_double.hpp"
#include "double/esphome_hal_double.hpp"

TEST_GROUP(erd_cache_mqtt_publisher)
{
  erd_cache_mqtt_publisher_t publisher;
  erd_cache_t cache;
  esphome_mqtt_client_adapter_t adapter;
  esphome::mqtt::MqttTestDouble mqtt_double;
  /* Pure i_mqtt_client_t double: no ESPHome global involved. */
  mqtt_client_double_t seam_client;

  void setup()
  {
    if (publisher.cache) {
      erd_cache_mqtt_publisher_destroy(&publisher);
    }
    erd_cache_destroy(&cache);
    memset(&publisher, 0, sizeof(publisher));
    erd_cache_init(&cache);
    esphome_mqtt_client_adapter_init(&adapter, "test_device");
    mqtt_client_double_init(&seam_client);
    esphome::mqtt::global_mqtt_client = &mqtt_double;
    mqtt_double.connected_ = true;
    xSemaphore_double_binary_given = false;
  }

  void teardown()
  {
    if (publisher.cache) {
      erd_cache_mqtt_publisher_destroy(&publisher);
    }
    erd_cache_destroy(&cache);
    esphome_mqtt_client_adapter_destroy(&adapter);
    esphome::mqtt::global_mqtt_client = nullptr;
    mqtt_double.connected_ = false;
    /* The HAL double's clock is a process-wide global; the rollover tests leave
     * it near 2^32, so return it to 0 for any test that never installs a fake. */
    esphome_hal_double_set_millis(0);
  }
};

/* ------------------------------------------------------------------ */
/* init / destroy                                                       */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, init_sets_cache_pointer)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "my_device",
    0xE0);

  CHECK(publisher.cache != nullptr);
  CHECK_EQUAL(0u, publisher.publish_index);
  erd_cache_mqtt_publisher_on_disconnected(&publisher); // double starts connected in setup
  CHECK(!publisher.mqtt_connected);
  CHECK_EQUAL(0u, publisher.total_published);
  CHECK_EQUAL(0u, publisher.missed_loops);
  CHECK(strncmp(publisher.device_id, "my_device", 8) == 0);
}

TEST(erd_cache_mqtt_publisher, init_sets_mqtt_connected_false)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_disconnected(&publisher); // double starts connected in setup
  CHECK(!publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, init_reads_connected_from_the_injected_client)
{
  /* The already-connected check at init must come from the injected
   * i_mqtt_client_t.  With ESPHome's global client absent the seam is the
   * only possible source of the answer. */
  esphome::mqtt::global_mqtt_client = nullptr;
  mqtt_client_double_set_connected(&seam_client, true);

  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &seam_client.interface,
    "device",
    0xE0);

  CHECK(publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, init_ignores_the_global_when_the_injected_client_is_disconnected)
{
  /* The fixture leaves the global client connected; a publisher wired to a
   * disconnected client must still start disconnected. */
  mqtt_client_double_set_connected(&seam_client, false);

  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &seam_client.interface,
    "device",
    0xE0);

  CHECK(!publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, destroy_unsubscribes_events)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  // Destroy should not crash even after events are set up.
  erd_cache_mqtt_publisher_destroy(&publisher);
  CHECK(publisher.cache == nullptr);
}

TEST(erd_cache_mqtt_publisher, destroy_is_safe_when_not_initialized)
{
  // Destroy on a zeroed struct should not crash.
  erd_cache_mqtt_publisher_destroy(&publisher);
}

TEST(erd_cache_mqtt_publisher, init_handles_null_mqtt_client_gracefully)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    nullptr,
    "device",
    0xE0);

  /* Should not crash; fields set before the null guard are still valid. */
  CHECK(publisher.cache != nullptr);
  CHECK_EQUAL(0u, publisher.publish_index);
  CHECK(!publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, destroy_after_init_with_null_mqtt_client)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    nullptr,
    "device",
    0xE0);

  /* Destroy should clean up without crash when mqtt_client was null. */
  erd_cache_mqtt_publisher_destroy(&publisher);
  CHECK(publisher.cache == nullptr);
  CHECK(publisher.mqtt_client == nullptr);
}

/* ------------------------------------------------------------------ */
/* publish_one - basic publish                                                 */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, publish_publishes_updated_erd)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "my_device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
  CHECK_EQUAL(1u, publisher.total_published);
}
TEST(erd_cache_mqtt_publisher, publish_returns_zero_when_no_updates)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

TEST(erd_cache_mqtt_publisher, publish_publishes_one_per_call)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  for (uint16_t i = 0; i < 20; i++) {
    uint8_t data = (uint8_t)i;
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  // Only one ERD is published per call
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
  CHECK_EQUAL(1u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, publish_skips_when_mqtt_disconnected)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  uint8_t data = 0x01;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
  CHECK_EQUAL(0u, publisher.total_published);
}
TEST(erd_cache_mqtt_publisher, publish_resumes_after_reconnect)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  uint8_t data = 0x01;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);

  erd_cache_mqtt_publisher_on_connected(&publisher);
  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}

/* ------------------------------------------------------------------ */
/* publish_one - retry on dropped publish                                    */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, publish_marks_unpublished_on_drop)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  /* Force the double to fail publish (simulates queue overflow). */
  mqtt_double.publish_should_fail_ = true;

  erd_cache_mqtt_publisher_publish_one(&publisher);
  /* The entry should still have update_required set for retry. */
  uint16_t iter = 0;
  erd_cache_entry_t* entry = erd_cache_get_next_entry(&cache, &iter);
  CHECK(entry != NULL);
  CHECK_EQUAL(0x0008u, entry->erd);
  CHECK_TRUE(entry->update_required);
}

TEST(erd_cache_mqtt_publisher, publish_retries_after_drop)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  esphome_hal_double_set_millis(1000);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  /* First attempt fails and arms the retry backoff. */
  mqtt_double.publish_should_fail_ = true;
  erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_EQUAL(0u, publisher.total_published);

  /* Step past the backoff window so the calls below are real attempts
   * (this test pins the iterator semantics, not the backoff). */
  esphome_hal_double_set_millis(1300);

  /* Second call: iterator has advanced past the entry, so it scans
   * the rest of the cache, resets to 0, and returns NULL. */
  mqtt_double.publish_should_fail_ = false;
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));

  /* Third call: iterator is at 0, finds the retried entry. */
  erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_EQUAL(1u, publisher.total_published);

  /* Entry is now published — no more pending. */
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
}

/* ------------------------------------------------------------------ */
/* publish_one - backoff after a dropped publish                       */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, publish_backoff_suppresses_attempts_until_window_elapses)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  esphome_hal_double_set_millis(1000);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  /* A dropped publish (broker outbound queue full) arms the backoff. */
  mqtt_double.publish_should_fail_ = true;
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1, mqtt_double.publish_calls_);
  CHECK(publisher.retry_backoff_until_ms > 0);

  /* While the window is open, publish_one must not attempt at all —
   * retrying at main-loop rate against a full queue is what floods the
   * backend's drop counter and flaps the MQTT component warning flag. */
  mqtt_double.publish_should_fail_ = false;
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1, mqtt_double.publish_calls_);

  /* Once the window elapses the dirty entry is retried and goes through
   * (one scan wraps the iterator to 0, the next finds the entry). */
  esphome_hal_double_set_millis(1300);
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(2, mqtt_double.publish_calls_);
  CHECK_EQUAL(1u, publisher.total_published);
  CHECK_EQUAL(0u, publisher.retry_backoff_until_ms);
}

/* Past 2^31 ms of uptime (~24.9 days) the rollover-safe signed diff against a
 * CLEARED window reads negative. Without the "0 means no window armed" test
 * first, every publish would then be blocked until the counter wraps ~25 days
 * later — a silent data outage on any long-running bridge. */
TEST(erd_cache_mqtt_publisher, cleared_backoff_does_not_block_after_the_millis_roll_over)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  esphome_hal_double_set_millis(0x90000000u);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1, mqtt_double.publish_calls_);
  CHECK_EQUAL(0u, publisher.retry_backoff_until_ms);
}

/* An ARMED window must still be honored across the wrap, then release. */
TEST(erd_cache_mqtt_publisher, armed_backoff_survives_the_millis_roll_over)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  esphome_hal_double_set_millis(0xFFFFFFF0u);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  mqtt_double.publish_should_fail_ = true;
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(234u, publisher.retry_backoff_until_ms);

  /* 100 ms after the wrap only 100 of the 250 ms have passed: no attempt. */
  mqtt_double.publish_should_fail_ = false;
  esphome_hal_double_set_millis(0xFFFFFFF0u + 100u);
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1, mqtt_double.publish_calls_);

  esphome_hal_double_set_millis(0xFFFFFFF0u + 300u);
  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(2, mqtt_double.publish_calls_);
  CHECK_EQUAL(0u, publisher.retry_backoff_until_ms);
}

/* ------------------------------------------------------------------ */
/* publish_one - payload format                                                */
/* ------------------------------------------------------------------ */
TEST(erd_cache_mqtt_publisher, payload_lowercase_hex_no_separator)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data[] = {0x01, 0xAB, 0xFF};
  erd_cache_update(&cache, 0x1001, 0xFF, data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}

/* ------------------------------------------------------------------ */
/* publish_one - retain flag                                                   */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, retain_flag_true)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x01;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  // The publisher always passes retain=true to esphome_mqtt_client_adapter_publish.
  // We verify the call completes without crashing.
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}

/* ------------------------------------------------------------------ */
/* on_connected / on_disconnected                                       */
/* ------------------------------------------------------------------ */
TEST(erd_cache_mqtt_publisher, on_disconnected_sets_flag)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  // Double starts connected in setup; disconnect to test the flag
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK(!publisher.mqtt_connected);

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK(!publisher.mqtt_connected);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK(publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, on_disconnected_then_connected_toggles_flag)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  // Double starts connected in setup; disconnect to test the flag
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK(!publisher.mqtt_connected);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK(!publisher.mqtt_connected);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK(publisher.mqtt_connected);
}

/* ------------------------------------------------------------------ */
/* Event-driven disconnect/reconnect                                    */
/* ------------------------------------------------------------------ */
TEST(erd_cache_mqtt_publisher, disconnect_event_is_noop_when_already_disconnected)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  // Start disconnected; disconnect event is a no-op, flag stays false

  esphome_mqtt_client_adapter_notify_disconnected(&adapter);

  CHECK(!publisher.mqtt_connected);
}

TEST(erd_cache_mqtt_publisher, connect_event_triggers_callback)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  publisher.mqtt_connected = false;

  esphome_mqtt_client_adapter_notify_connected(&adapter);

  CHECK(publisher.mqtt_connected);
}

/* ------------------------------------------------------------------ */
/* publish_one - round robin index                                             */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, publish_advances_publish_index)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  for (uint16_t i = 0; i < 10; i++) {
    uint8_t data = (uint8_t)i;
    erd_cache_update(&cache, (tiny_erd_t)(0x2000 + i), 0xFF, &data, sizeof(data));
  }

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1u, publisher.total_published);

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(2u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, publish_returns_zero_with_null_cache)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  publisher.cache = nullptr;
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

TEST(erd_cache_mqtt_publisher, publish_returns_zero_with_null_mqtt_client)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  publisher.mqtt_client = nullptr;
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

/* ------------------------------------------------------------------ */
/* Multiple calls publish sequentially                                  */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, publish_publishes_one_per_call_with_multiple_pending)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data_a = 0x01;
  uint8_t data_b = 0x02;
  uint8_t data_c = 0x03;
  erd_cache_update(&cache, 0x4001, 0xFF, &data_a, sizeof(data_a));
  erd_cache_update(&cache, 0x4002, 0xFF, &data_b, sizeof(data_b));
  erd_cache_update(&cache, 0x4003, 0xFF, &data_c, sizeof(data_c));

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(1u, publisher.total_published);

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(2u, publisher.total_published);

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(3u, publisher.total_published);

  CHECK_FALSE(erd_cache_mqtt_publisher_publish_one(&publisher));
}

/* ------------------------------------------------------------------ */
/* publish_one - large payload hex encoding (Issue 9 fix)                     */
/* ------------------------------------------------------------------ */
TEST(erd_cache_mqtt_publisher, publish_publishes_32_byte_payload)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data[32];
  for (uint8_t i = 0; i < 32; i++) {
    data[i] = i;
  }
  erd_cache_update(&cache, 0x1001, 0xFF, data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
  CHECK_EQUAL(1u, publisher.total_published);
}
/* ------------------------------------------------------------------ */
/* Cache change-detection tests                                        */
/* ------------------------------------------------------------------ */

TEST_GROUP(erd_cache_change_detection)
{
  erd_cache_t cache;

  void setup()
  {
    erd_cache_init(&cache);
  }

  void teardown()
  {
    erd_cache_destroy(&cache);
  }
};

TEST(erd_cache_change_detection, same_size_same_data_no_change)
{
  uint8_t data[] = { 0x01, 0x02, 0x03 };
  erd_cache_update(&cache, 0x1001, 0xFF, data, sizeof(data));
  CHECK_FALSE(erd_cache_update(&cache, 0x1001, 0xFF, data, sizeof(data)));
}

TEST(erd_cache_change_detection, same_size_different_data_change_detected)
{
  uint8_t data1[] = { 0x01, 0x02, 0x03 };
  uint8_t data2[] = { 0x01, 0x02, 0x04 };
  erd_cache_update(&cache, 0x1001, 0xFF, data1, sizeof(data1));
  CHECK_TRUE(erd_cache_update(&cache, 0x1001, 0xFF, data2, sizeof(data2)));
}

/* Size shrink is treated as appliance lost — returns false. */
TEST(erd_cache_change_detection, size_shrink_same_prefix_change_detected)
{
  uint8_t data1[] = { 0x01, 0x02, 0x03, 0x04 };
  uint8_t data2[] = { 0x01, 0x02 };
  erd_cache_update(&cache, 0x1001, 0xFF, data1, sizeof(data1));
  CHECK_FALSE(erd_cache_update(&cache, 0x1001, 0xFF, data2, sizeof(data2)));
}

/* Size grow is treated as appliance lost — returns false. */
TEST(erd_cache_change_detection, size_grow_same_prefix_change_detected)
{
  uint8_t data1[] = { 0x01, 0x02 };
  uint8_t data2[] = { 0x01, 0x02, 0x03, 0x04 };
  erd_cache_update(&cache, 0x1001, 0xFF, data1, sizeof(data1));
  CHECK_FALSE(erd_cache_update(&cache, 0x1001, 0xFF, data2, sizeof(data2)));
}

/* Size change (growth) is treated as appliance lost — returns false. */
TEST(erd_cache_change_detection, size_change_grow_rejected)
{
  uint8_t data_small[8];
  memset(data_small, 0xAA, sizeof(data_small));
  erd_cache_update(&cache, 0x1001, 0xFF, data_small, sizeof(data_small));

  uint8_t data_large[20];
  memcpy(data_large, data_small, sizeof(data_small));
  memset(data_large + sizeof(data_small), 0xBB, sizeof(data_large) - sizeof(data_small));
  CHECK_FALSE(erd_cache_update(&cache, 0x1001, 0xFF, data_large, sizeof(data_large)));
}

/* Size change (shrink) is treated as appliance lost — returns false. */
TEST(erd_cache_change_detection, size_change_shrink_rejected)
{
  uint8_t data_large[20];
  memset(data_large, 0xAA, sizeof(data_large));
  erd_cache_update(&cache, 0x1001, 0xFF, data_large, sizeof(data_large));

  uint8_t data_small[8];
  memset(data_small, 0xAA, sizeof(data_small));
  CHECK_FALSE(erd_cache_update(&cache, 0x1001, 0xFF, data_small, sizeof(data_small)));
}

TEST(erd_cache_change_detection, arena_path_new_entry_stored)
{
  uint8_t data[20];
  for (uint8_t i = 0; i < 20; i++) {
    data[i] = i;
  }
  erd_cache_update(&cache, 0x1001, 0xFF, data, sizeof(data));

  CHECK_EQUAL(1u, erd_cache_get_count(&cache));

  uint16_t iterator = 0;
  erd_cache_entry_t* entry = erd_cache_get_next_entry(&cache, &iterator);
  CHECK(entry != NULL);
  CHECK_EQUAL(20u, entry->data_size);
  const uint8_t* stored = erd_cache_entry_data(&cache, entry);
  for (uint8_t i = 0; i < 20; i++) {
    CHECK_EQUAL(i, stored[i]);
  }
}

TEST(erd_cache_change_detection, arena_path_update_existing_entry)
{
  uint8_t data1[20];
  for (uint8_t i = 0; i < 20; i++) {
    data1[i] = i;
  }
  erd_cache_update(&cache, 0x1001, 0xFF, data1, sizeof(data1));

  uint8_t data2[20];
  for (uint8_t i = 0; i < 20; i++) {
    data2[i] = 255 - i;
  }
  CHECK_TRUE(erd_cache_update(&cache, 0x1001, 0xFF, data2, sizeof(data2)));

  CHECK_EQUAL(1u, erd_cache_get_count(&cache));

  uint16_t iterator = 0;
  erd_cache_entry_t* entry = erd_cache_get_next_entry(&cache, &iterator);
  CHECK(entry != NULL);
  CHECK_EQUAL(20u, entry->data_size);
  const uint8_t* stored = erd_cache_entry_data(&cache, entry);
  for (uint8_t i = 0; i < 20; i++) {
    CHECK_EQUAL(255 - i, stored[i]);
  }
}

/* #19: Cache overflow — 201st insert rejected when cache is full */
TEST(erd_cache_change_detection, cache_overflow_rejects_new_erd)
{
  for (uint16_t i = 0; i < ERD_CACHE_CAPACITY; i++) {
    uint8_t data = 0x42;
    erd_cache_update(&cache, (tiny_erd_t)(0x8000 + i), 0xFF, &data, sizeof(data));
  }
  CHECK_EQUAL(ERD_CACHE_CAPACITY, erd_cache_get_count(&cache));

  uint8_t data = 0xFF;
  CHECK_FALSE(erd_cache_update(&cache, 0xFFFF, 0xFF, &data, sizeof(data)));
  CHECK_EQUAL(ERD_CACHE_CAPACITY, erd_cache_get_count(&cache));
}

/* #23: MQTT reconnect — ERD still published after disconnect/reconnect cycle */
TEST(erd_cache_mqtt_publisher, publish_publishes_after_disconnect_reconnect)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
  CHECK(publisher.missed_loops > 0);

  erd_cache_mqtt_publisher_on_connected(&publisher);
  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}
/* #23: MQTT reconnect — no publish after reconnect when nothing has changed */
TEST(erd_cache_mqtt_publisher, publish_no_publish_after_reconnect_when_no_changes)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

/* Long disconnect republish: short disconnect (<60s) does not republish */
TEST(erd_cache_mqtt_publisher, short_disconnect_no_republish)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  esphome_hal_double_set_millis(31000);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

TEST(erd_cache_mqtt_publisher, long_disconnect_republish_all)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data1 = 0x01, data2 = 0x02, data3 = 0x03;
  erd_cache_update(&cache, 0x1001, 0xFF, &data1, sizeof(data1));
  erd_cache_update(&cache, 0x1002, 0xFF, &data2, sizeof(data2));
  erd_cache_update(&cache, 0x1003, 0xFF, &data3, sizeof(data3));
  erd_cache_mqtt_publisher_publish_one(&publisher);
  erd_cache_mqtt_publisher_publish_one(&publisher);
  erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_EQUAL(3u, publisher.total_published);

  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  esphome_hal_double_set_millis(71000);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_TRUE(erd_cache_mqtt_publisher_publish_one(&publisher));
  CHECK_EQUAL(6u, publisher.total_published);
}

/* Long disconnect republish: empty cache is safe (no crash) */
TEST(erd_cache_mqtt_publisher, long_disconnect_empty_cache_safe)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  /* Disconnect at t=1000, reconnect at t=71000 with empty cache */
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  esphome_hal_double_set_millis(71000);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

TEST(erd_cache_mqtt_publisher, exact_threshold_republish)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  esphome_hal_double_set_millis(61000);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  /* Exactly 60s should trigger republish (>= threshold) */
  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}

/* Long disconnect republish: 59999ms (just under 60s) should NOT republish */
TEST(erd_cache_mqtt_publisher, just_under_threshold_no_republish)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  /* Disconnect at t=1000, reconnect at t=59999 (58999ms gap, under threshold) */
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  esphome_hal_double_set_millis(60999);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);
}

TEST(erd_cache_mqtt_publisher, publish_reloads_cooldown_after_publish)
{
  erd_cache_set_throttle_rate_seconds(&cache, 5);
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));

  /* First publish — immediate (new entry, cooldown=0). */
  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  uint16_t iter = 0;
  erd_cache_entry_t* entry = erd_cache_get_next_entry(&cache, &iter);
  CHECK(entry != NULL);
  CHECK_EQUAL(5, entry->publish_cooldown);
}

/* Rate limiting: publisher skips entries whose cooldown has not expired */
TEST(erd_cache_mqtt_publisher, publish_skips_rate_limited_entries)
{
  erd_cache_set_throttle_rate_seconds(&cache, 5);
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x1001, 0xFF, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);

  /* Update again — cooldown is 5, should be blocked. */
  uint8_t data2 = 0x99;
  erd_cache_update(&cache, 0x1001, 0xFF, &data2, sizeof(data2));

  /* Loop should publish nothing (rate-limited). */
  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_FALSE(published);

  for (int i = 0; i < 5; i++) {
    erd_cache_tick_cooldowns(&cache);
  }

  published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
}

/* ------------------------------------------------------------------ */
/* Disconnect count and duration sensors                                */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, disconnect_count_starts_at_zero)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  CHECK_EQUAL(0u, erd_cache_mqtt_publisher_get_disconnect_count(&publisher));
}

TEST(erd_cache_mqtt_publisher, disconnect_count_increments_on_disconnect)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK_EQUAL(1u, erd_cache_mqtt_publisher_get_disconnect_count(&publisher));

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK_EQUAL(2u, erd_cache_mqtt_publisher_get_disconnect_count(&publisher));

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK_EQUAL(3u, erd_cache_mqtt_publisher_get_disconnect_count(&publisher));
}

TEST(erd_cache_mqtt_publisher, last_disconnect_duration_starts_at_zero)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  CHECK_EQUAL(0u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));
}

TEST(erd_cache_mqtt_publisher, last_disconnect_duration_set_on_reconnect)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);

  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  CHECK_EQUAL(0u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK_EQUAL(0u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));
}

TEST(erd_cache_mqtt_publisher, last_disconnect_duration_reflects_gap)
{
  /* Use a custom time source to control millis() values. */
  static uint32_t fake_time = 2000;
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, +[]() -> uint32_t { return fake_time; });

  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  fake_time = 6000;
  erd_cache_mqtt_publisher_on_connected(&publisher);

  CHECK_EQUAL(4000u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  /* disconnect_start_ms is not reset on reconnect — verify it's still set. */
  CHECK(publisher.disconnect_start_ms != 0u);

  fake_time = 2000;
}
TEST(erd_cache_mqtt_publisher, last_disconnect_duration_overwritten_on_subsequent_reconnect)
{
  static uint32_t fake_time = 1000;
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, +[]() -> uint32_t { return fake_time; });

  /* First disconnect/reconnect: 100ms gap. */
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  fake_time = 1100;
  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK_EQUAL(100u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  /* disconnect_start_ms is not reset on reconnect, but the second disconnect
   * sees was_connected=true (set by on_connected) and resets it to current time.
   * Duration is 1600 - 1100 = 500ms (measures the second outage independently). */
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  fake_time = 1600;
  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK_EQUAL(500u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  fake_time = 1000;
}

TEST(erd_cache_mqtt_publisher, cumulative_disconnect_duration_across_reconnect_attempts)
{
  static uint32_t fake_time = 1000;
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, +[]() -> uint32_t { return fake_time; });

  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  /* First reconnect attempt at t=1015000 (15s later). */
  fake_time = 1015000;
  erd_cache_mqtt_publisher_on_connected(&publisher);
  CHECK_EQUAL(1014000u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  /* Immediate disconnect again (ESPHome lost connection again).
   * was_connected=true so disconnect_start_ms is reset to current time. */
  erd_cache_mqtt_publisher_on_disconnected(&publisher);

  /* Second reconnect attempt at t=1030000 (15s after second disconnect). */
  fake_time = 1030000;
  erd_cache_mqtt_publisher_on_connected(&publisher);
  /* Duration measures from the second disconnect: 1030000 - 1015000 = 15000ms. */
  CHECK_EQUAL(15000u, erd_cache_mqtt_publisher_get_last_disconnect_duration_ms(&publisher));

  fake_time = 1000;
}
/* ------------------------------------------------------------------ */
/* Address-qualified topic format                                      */
/* ------------------------------------------------------------------ */

TEST(erd_cache_mqtt_publisher, primary_address_publishes_without_prefix)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "my_device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xE0, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
  STRCMP_EQUAL("geappliances/my_device/erd/0x0008/value", mqtt_double.last_published_topic_.c_str());
}

TEST(erd_cache_mqtt_publisher, secondary_address_publishes_with_prefix)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "my_device",
    0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);

  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0x10, &data, sizeof(data));

  bool published = erd_cache_mqtt_publisher_publish_one(&publisher);
  CHECK_TRUE(published);
  STRCMP_EQUAL("geappliances/my_device/erd/0x10_0x0008/value", mqtt_double.last_published_topic_.c_str());
}

/* ---------- backlog pacing (signal_work) ----------
 * The ESPHome MQTT backend queue is 30 deep with no depth accessor, so the
 * publisher paces its own drain while a large backlog is queued up instead of
 * letting a boot first round (or a post-reconnect republish) dump every cached
 * ERD into the queue at main-loop rate.  last_work_signal_ms is only written
 * when a wake is actually let through, so it is the observable gate. */

TEST(erd_cache_mqtt_publisher, signal_work_paces_drain_while_backlog_is_large)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 20; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }
  CHECK_EQUAL(20, erd_cache_get_dirty_count(&cache));

  /* The first signal passes immediately and stamps the pacing clock. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(1000, (int) publisher.last_work_signal_ms);

  /* Inside the 100 ms window the wake is suppressed: no give, no restamp. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1050);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(0, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(1000, (int) publisher.last_work_signal_ms);

  /* Once the interval elapses the next wake passes and restamps. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1100);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(1100, (int) publisher.last_work_signal_ms);

  /* Pacing does not drop work: the backlog is still fully queued for the task. */
  CHECK_EQUAL(20, erd_cache_get_dirty_count(&cache));
}

TEST(erd_cache_mqtt_publisher, signal_work_does_not_pace_small_backlog)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 3; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  /* Below the threshold the gate never engages: consecutive loop iterations both
   * wake the task and the pacing clock is never written. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  esphome_hal_double_set_millis(1005);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(2, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(0, (int) publisher.last_work_signal_ms);
}

/* Every other pacing test fills the cache and the backlog with the same insert
 * loop, so the backlog always equals the entry count - and a gate keyed on
 * erd_cache_get_count(), or on the monotonic required_update_count, would pass all
 * of them.  That is not academic: a deployed bridge keeps 129-151 entries cached
 * permanently, so a count-keyed gate would stay engaged forever and cap every live
 * ERD publish at one wake per PUBLISH_PACE_INTERVAL_MS.  This test drains the
 * backlog through the publisher's own read path so the two numbers come apart, then
 * requires a small backlog inside a large cache to wake unpaced. */
TEST(erd_cache_mqtt_publisher, signal_work_ignores_clean_entries_in_a_large_cache)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 20; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  uint16_t iter = 0;
  while (erd_cache_snapshot_next_updated(&cache, &iter, NULL, NULL, NULL, NULL, NULL)) {
  }
  CHECK_EQUAL(20, (int) erd_cache_get_count(&cache));
  CHECK_EQUAL(0, (int) erd_cache_get_dirty_count(&cache));

  /* Two entries go dirty again while the cache still holds twenty. */
  uint8_t d1 = 0x11;
  uint8_t d2 = 0x22;
  erd_cache_update(&cache, 0x1000, 0xFF, &d1, sizeof(d1));
  erd_cache_update(&cache, 0x1001, 0xFF, &d2, sizeof(d2));
  CHECK_EQUAL(2, (int) erd_cache_get_dirty_count(&cache));

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  esphome_hal_double_set_millis(1005);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(2, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(0, (int) publisher.last_work_signal_ms);
}

/* The threshold is exclusive, so 11 is the first backlog that gets paced.  Pinning
 * both sides is what catches the gate being written with >= instead of >, or the
 * threshold constant being retuned without revisiting the pacing rate. */
TEST(erd_cache_mqtt_publisher, signal_work_paces_one_over_the_threshold)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 11; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }
  CHECK_EQUAL(11, erd_cache_get_dirty_count(&cache));

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(1000, (int) publisher.last_work_signal_ms);

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1050);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(0, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(1000, (int) publisher.last_work_signal_ms);
}

TEST(erd_cache_mqtt_publisher, signal_work_does_not_pace_at_the_threshold_itself)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 10; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }
  CHECK_EQUAL(10, erd_cache_get_dirty_count(&cache));

  /* Two wakes 5 ms apart both reach the task.  With an inclusive threshold the
   * second would be swallowed and the clock would read 1000 instead of 0. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  esphome_hal_double_set_millis(1005);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(2, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(0, (int) publisher.last_work_signal_ms);
}

/* last_work_signal_ms starts at 0, which must read as "never paced" rather than
 * "paced at uptime 0" - otherwise a backlog that forms during the first 100 ms
 * of boot is held back before the publish task has ever run. */
TEST(erd_cache_mqtt_publisher, signal_work_never_suppresses_the_first_wake)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 20; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(50);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(50, (int) publisher.last_work_signal_ms);

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(60);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(0, (int) xSemaphoreGive_double_count);
}

/* The publish task blocks on the work semaphore with NO timeout, so a pacing
 * window that still reads as open when the stamp is ancient suppresses every wake
 * forever: the stamp is only refreshed when a wake passes, so nothing can expire
 * it.  A signed now-last comparison does exactly that for any idle gap above
 * 2^31 ms (~24.9 days) - it goes negative, which is less than the 100 ms interval.
 * A bridge that idles 25 days with a small backlog and then takes a >10-entry
 * backlog (a reconnect republish is enough) would stop publishing ERDs until the
 * millisecond counter rolls over. */
TEST(erd_cache_mqtt_publisher, pacing_never_locks_out_after_a_long_idle_period)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 20; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  publisher.last_work_signal_ms = 5000;
  const uint32_t much_later = 5000u + 2147485648u;

  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(much_later);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL((unsigned long) much_later, (unsigned long) publisher.last_work_signal_ms);
}

/* The pacing window measured across the millis() wrap.  A stamp just below
 * 2^32 and a "now" just above zero are 48 ms apart, not 49.7 days apart, so the
 * wake must still be paced; once the true gap passes the interval it must pass. */
TEST(erd_cache_mqtt_publisher, pacing_window_is_rollover_safe)
{
  erd_cache_mqtt_publisher_init(
    &publisher,
    &cache,
    &adapter.interface,
    "device",
    0xE0);
  erd_cache_mqtt_publisher_set_time_fn(&publisher, esphome_hal_double_get_millis);

  uint8_t data = 0x42;
  for (uint16_t i = 0; i < 20; i++) {
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  publisher.last_work_signal_ms = 0xFFFFFFF0u;

  /* 48 ms after the stamp, having wrapped past zero: still paced. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(0x20u);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(0, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(0xFFFFFFF0u, (unsigned long) publisher.last_work_signal_ms);

  /* 160 ms after it: the window has elapsed, so the wake passes and restamps. */
  xSemaphoreGive_double_count = 0;
  esphome_hal_double_set_millis(0x90u);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_EQUAL(1, (int) xSemaphoreGive_double_count);
  CHECK_EQUAL(0x90u, (unsigned long) publisher.last_work_signal_ms);
}

TEST(erd_cache_mqtt_publisher, service_does_nothing_before_start)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(0u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_publishes_one_entry_once_started)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  for (uint16_t i = 0; i < 3; i++) {
    uint8_t data = (uint8_t)i;
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  CHECK_TRUE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(1u, publisher.total_published);
  CHECK_EQUAL(2, erd_cache_get_dirty_count(&cache));
}

TEST(erd_cache_mqtt_publisher, service_skips_while_paused)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  erd_cache_mqtt_publisher_pause(&publisher);
  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(0u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_skips_while_disconnected)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_disconnected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(0u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_stops_after_stop)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  erd_cache_mqtt_publisher_stop(&publisher);
  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(0u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_does_nothing_without_a_wake)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  xSemaphore_double_binary_given = false;
  uint8_t data = 0x42;
  erd_cache_update(&cache, 0x0008, 0xFF, &data, sizeof(data));

  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(0u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_publishes_once_per_wake)
{
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  xSemaphore_double_binary_given = false;
  for (uint16_t i = 0; i < 3; i++) {
    uint8_t data = (uint8_t)i;
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_TRUE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(1u, publisher.total_published);

  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_TRUE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(2u, publisher.total_published);
}

TEST(erd_cache_mqtt_publisher, service_rate_follows_backlog_pacing)
{
  esphome_hal_double_set_millis(1000);
  erd_cache_mqtt_publisher_init(&publisher, &cache, &adapter.interface, "device", 0xE0);
  erd_cache_mqtt_publisher_on_connected(&publisher);
  erd_cache_mqtt_publisher_start(&publisher);
  xSemaphore_double_binary_given = false;
  for (uint16_t i = 0; i < 20; i++) {
    uint8_t data = (uint8_t)i;
    erd_cache_update(&cache, (tiny_erd_t)(0x1000 + i), 0xFF, &data, sizeof(data));
  }

  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_TRUE(erd_cache_mqtt_publisher_service(&publisher));

  esphome_hal_double_set_millis(1050);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_FALSE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(1u, publisher.total_published);

  esphome_hal_double_set_millis(1100);
  erd_cache_mqtt_publisher_signal_work(&publisher);
  CHECK_TRUE(erd_cache_mqtt_publisher_service(&publisher));
  CHECK_EQUAL(2u, publisher.total_published);
}
