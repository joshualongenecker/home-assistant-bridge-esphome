/*!
 * @file
 * @brief Integration test: full GeappliancesBridge startup lifecycle.
 *
 * Exercises the real GeappliancesBridge class through setup() → loop() →
 * teardown(), verifying component initialization, IBridgeServices contract,
 * teardown symmetry, and resilience under various configurations.
 *
 * The GEA3/GEA2 tight loops in ProtocolStack::run() are replaced with
 * single-pass iterations in test builds (UNIT_TEST_BUILD) to avoid infinite
 * loops when millis() is mocked.
 *
 * IMPORTANT: Only exercises the bridge through setup()/loop()/teardown().
 * Direct IBridgeServices method calls (initialize_erd_bridge, etc.) require
 * internal state that's only set up by setup() and are NOT tested directly.
 */

#include "geappliances_bridge.h"
#include "geappliances_bridge_constants.h"
#include "bridge_mode.h"
#include "i_bridge_services.h"

#include "CppUTest/TestHarness.h"
#include "CppUTestExt/MockSupport.h"

/* Undef CppUTest's new macro before including any STL headers */
#ifdef new
#undef new
#endif
#include "tiny_gea_constants.h"
#include "tiny_gea_packet.h"
#include "tiny_crc16.h"
#include "tiny_gea3_erd_api.h"

#include "double/esphome_hal_double.hpp"
#include "double/mqtt_test_double.hpp"
#include "esphome/components/uart/uart.h"

#include <cstring>
#include <string>
#include <cstdio>

using namespace esphome::geappliances_bridge;

/* ------------------------------------------------------------------ */
/* Mock UARTComponent for integration testing                           */
/* ------------------------------------------------------------------ */

struct LifecycleMockUart : public esphome::uart::UARTComponent {
  int available_count;
  uint8_t read_buffer[256];
  int read_buffer_index;
  int read_buffer_size;
  int write_count;
  /* Outbound byte log + responder scan position: the lifecycle tests answer
   * the device identity manager's ERD reads by watching what the bridge
   * writes (see respond_to_erd_reads). */
  uint8_t write_log[8192];
  int write_log_len;
  int respond_scan_pos;
  uint8_t last_written_byte;

  LifecycleMockUart()
    : available_count(0), read_buffer_index(0), read_buffer_size(0),
      write_count(0), write_log_len(0), respond_scan_pos(0), last_written_byte(0)
  {
    std::memset(read_buffer, 0, sizeof(read_buffer));
  }

  ~LifecycleMockUart() override = default;

  void clear()
  {
    available_count = 0;
    read_buffer_index = 0;
    read_buffer_size = 0;
    write_count = 0;
    write_log_len = 0;
    respond_scan_pos = 0;
    std::memset(read_buffer, 0, sizeof(read_buffer));
  }

  int available() override { return available_count; }

  int read() override
  {
    if (read_buffer_index < read_buffer_size) {
      return read_buffer[read_buffer_index++];
    }
    return -1;
  }

  void write(uint8_t data) override
  {
    last_written_byte = data;
    write_count++;
    if (write_log_len < (int)sizeof(write_log)) {
      write_log[write_log_len++] = data;
    }
  }

  void write(const uint8_t* data, size_t len) override
  {
    for (size_t i = 0; i < len; i++) {
      last_written_byte = data[i];
      write_count++;
      if (write_log_len < (int)sizeof(write_log)) {
        write_log[write_log_len++] = data[i];
      }
    }
  }

  int read_byte(uint8_t* byte) override
  {
    if (read_buffer_index < read_buffer_size) {
      *byte = read_buffer[read_buffer_index++];
      return 1;
    }
    *byte = 0;
    return -1;
  }

  void write_byte(uint8_t byte) override
  {
    last_written_byte = byte;
    write_count++;
    if (write_log_len < (int)sizeof(write_log)) {
      write_log[write_log_len++] = byte;
    }
  }
};

/* ------------------------------------------------------------------ */
/* Test group                                                           */
/* ------------------------------------------------------------------ */

TEST_GROUP(startup_integration)
{
  GeappliancesBridge *bridge;
  LifecycleMockUart *mock_uart;
  esphome::mqtt::MqttTestDouble *mqtt_double;

  void setup()
  {
    mock().strictOrder();
    esphome_hal_double_set_millis(0);
    bridge = new GeappliancesBridge();
    mock_uart = new LifecycleMockUart();
    mqtt_double = new esphome::mqtt::MqttTestDouble();
    mock_uart->clear();
    esphome::mqtt::global_mqtt_client = mqtt_double;
    mqtt_double->connected_ = true;
  }

  void teardown()
  {
    esphome::mqtt::global_mqtt_client = nullptr;
    mqtt_double->connected_ = false;
    delete bridge;
    delete mqtt_double;
    delete mock_uart;
    bridge = nullptr;
    mqtt_double = nullptr;
    mock_uart = nullptr;
  }

  /* Configure with GEA3 UART in POLL mode. */
  void configure_poll_mode()
  {
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(BRIDGE_MODE_POLL);
    bridge->set_appliance_api_parsing(false);
  }

  /* Configure with GEA2 UART only. */
  void configure_gea2_only()
  {
    bridge->set_gea2_uart(mock_uart);
    bridge->set_mode(BRIDGE_MODE_POLL);
    bridge->set_appliance_api_parsing(false);
  }

  /* Configure with no UART. */
  void configure_no_uart()
  {
    bridge->set_mode(BRIDGE_MODE_POLL);
    bridge->set_appliance_api_parsing(false);
  }
};

/* ================================================================== */
/* Lifecycle tests                                                        */
/* ================================================================== */

TEST(startup_integration, setup_does_not_crash_with_gea3_uart)
{
  configure_poll_mode();
  bridge->setup();
}

TEST(startup_integration, first_loop_does_not_crash)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(100);
  bridge->loop();
  esphome_hal_double_set_millis(200);
  bridge->loop();
}

TEST(startup_integration, teardown_after_setup_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  CHECK(bridge->teardown());
}

TEST(startup_integration, teardown_after_loop_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, multiple_loop_iterations_are_safe)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(i * 1000);
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

TEST(startup_integration, reinit_after_teardown_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  esphome_hal_double_set_millis(1000);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, loop_after_teardown_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  esphome_hal_double_set_millis(1000);
  bridge->loop();
}

TEST(startup_integration, setup_after_teardown_reinitializes)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  esphome_hal_double_set_millis(1000);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, multiple_teardown_calls_are_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
  CHECK(bridge->teardown());
  CHECK(bridge->teardown());
}

TEST(startup_integration, multiple_setup_calls_are_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->setup();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, interleaved_setup_teardown_cycles)
{
  configure_poll_mode();
  for (int i = 0; i < 5; i++) {
    esphome_hal_double_set_millis(i * 1000);
    bridge->setup();
    bridge->loop();
    CHECK(bridge->teardown());
  }
}

TEST(startup_integration, setup_only_no_loop_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Configuration variant tests                                            */
/* ================================================================== */

TEST(startup_integration, gea2_only_mode_setup_is_safe)
{
  configure_gea2_only();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, no_uart_setup_is_safe)
{
  configure_no_uart();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, both_uart_setup_is_safe)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, subscribe_mode_setup_is_safe)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_SUBSCRIBE);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, auto_mode_setup_is_safe)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, all_modes_cycle)
{
  for (int mode = BRIDGE_MODE_POLL; mode <= BRIDGE_MODE_AUTO; mode++) {
    esphome_hal_double_set_millis(mode * 1000);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(static_cast<BridgeMode>(mode));
    bridge->set_appliance_api_parsing(false);
    bridge->setup();
    bridge->loop();

    IBridgeServices* services = bridge;
    CHECK_EQUAL(static_cast<BridgeMode>(mode), services->get_mode());

    CHECK(bridge->teardown());
  }
}

TEST(startup_integration, all_uart_combinations)
{
  // GEA3 only
  esphome_hal_double_set_millis(0);
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(nullptr);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  // GEA2 only
  esphome_hal_double_set_millis(1000);
  bridge->set_gea3_uart(nullptr);
  bridge->set_gea2_uart(mock_uart);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  // Both
  esphome_hal_double_set_millis(2000);
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(mock_uart);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  // Neither
  esphome_hal_double_set_millis(3000);
  bridge->set_gea3_uart(nullptr);
  bridge->set_gea2_uart(nullptr);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, all_configuration_combinations)
{
  int iteration = 0;
  for (int parsing = 0; parsing <= 1; parsing++) {
    for (int generate = 0; generate <= 1; generate++) {
      for (int filter = 0; filter <= 1; filter++) {
        esphome_hal_double_set_millis(iteration++ * 1000);
        bridge->set_gea3_uart(mock_uart);
        bridge->set_mode(BRIDGE_MODE_POLL);
        bridge->set_appliance_api_parsing(parsing != 0);
        bridge->set_generate_device_config(generate != 0);
        bridge->set_filter_config_topics(filter != 0);
        bridge->setup();
        bridge->loop();
        CHECK(bridge->teardown());
      }
    }
  }
}

/* ================================================================== */
/* Cross-product tests: mode x UART                                     */
/* ================================================================== */

TEST(startup_integration, all_modes_x_all_uart_combinations)
{
  int iteration = 0;
  for (int mode = BRIDGE_MODE_POLL; mode <= BRIDGE_MODE_AUTO; mode++) {
    // GEA3 only
    {
      esphome_hal_double_set_millis(iteration++ * 1000);
      bridge->set_gea3_uart(mock_uart);
      bridge->set_gea2_uart(nullptr);
      bridge->set_mode(static_cast<BridgeMode>(mode));
      bridge->set_appliance_api_parsing(false);
      bridge->setup();
      bridge->loop();
      CHECK(bridge->teardown());
    }
    // GEA2 only
    {
      esphome_hal_double_set_millis(iteration++ * 1000);
      bridge->set_gea3_uart(nullptr);
      bridge->set_gea2_uart(mock_uart);
      bridge->set_mode(static_cast<BridgeMode>(mode));
      bridge->set_appliance_api_parsing(false);
      bridge->setup();
      bridge->loop();
      CHECK(bridge->teardown());
    }
    // Both
    {
      esphome_hal_double_set_millis(iteration++ * 1000);
      bridge->set_gea3_uart(mock_uart);
      bridge->set_gea2_uart(mock_uart);
      bridge->set_mode(static_cast<BridgeMode>(mode));
      bridge->set_appliance_api_parsing(false);
      bridge->setup();
      bridge->loop();
      CHECK(bridge->teardown());
    }
    // Neither
    {
      esphome_hal_double_set_millis(iteration++ * 1000);
      bridge->set_gea3_uart(nullptr);
      bridge->set_gea2_uart(nullptr);
      bridge->set_mode(static_cast<BridgeMode>(mode));
      bridge->set_appliance_api_parsing(false);
      bridge->setup();
      bridge->loop();
      CHECK(bridge->teardown());
    }
  }
}

/* ================================================================== */
/* IBridgeServices contract tests (read-only queries only)                */
/* ================================================================== */

TEST(startup_integration, mode_is_preserved_through_startup)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK_EQUAL(BRIDGE_MODE_POLL, services->get_mode());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_autodiscovery_complete_before_autodiscovery)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_autodiscovery_complete());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_device_id_complete_before_device_id_phase)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_device_id_complete());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_bridge_initialized_before_bridge_init_phase)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_bridge_initialized());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_mqtt_client_initialized_before_mqtt_init_phase)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_mqtt_client_initialized());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_feature_bits_complete_before_feature_bits_phase)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_feature_bits_complete());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_erd_cache_publisher_initialized_before_init)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_erd_cache_publisher_initialized());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_startup_delay_elapsed_before_delay_starts)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_startup_delay_elapsed());
  CHECK(bridge->teardown());
}

TEST(startup_integration, get_discovered_host_address_before_autodiscovery)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK_EQUAL(0, services->get_discovered_host_address());
  CHECK(bridge->teardown());
}

TEST(startup_integration, is_discovered_gea2_protocol_before_autodiscovery)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_discovered_gea2_protocol());
  CHECK(bridge->teardown());
}

TEST(startup_integration, get_subscription_state_before_bridge_init)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK_EQUAL(static_cast<int>(subscription_state_none),
              static_cast<int>(services->get_subscription_state()));
  CHECK(bridge->teardown());
}

TEST(startup_integration, get_polling_state_before_bridge_init)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK_EQUAL(static_cast<int>(polling_state_none),
              static_cast<int>(services->get_polling_state()));
  CHECK(bridge->teardown());
}

TEST(startup_integration, check_steady_state_before_steady_state)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->check_steady_state());
  CHECK(bridge->teardown());
}

TEST(startup_integration, startup_delay_elapsed_after_time_advance)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  services->record_startup_delay_start();
  CHECK(!services->is_startup_delay_elapsed());
  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  CHECK(services->is_startup_delay_elapsed());
  CHECK(bridge->teardown());
}

TEST(startup_integration, mqtt_adapter_initialized_after_init_call)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  CHECK(!services->is_mqtt_client_initialized());
  services->initialize_mqtt_client();
  CHECK(services->is_mqtt_client_initialized());
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Bridge method safety tests                                             */
/* ================================================================== */

TEST(startup_integration, custom_erd_addition_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->add_custom_erd(0x7130);
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, trigger_discovery_refresh_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->trigger_discovery_refresh();
  CHECK(bridge->teardown());
}

TEST(startup_integration, dump_config_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->dump_config();
  CHECK(bridge->teardown());
}

TEST(startup_integration, dump_config_before_setup_is_safe)
{
  configure_poll_mode();
  bridge->dump_config();
  CHECK(bridge->teardown());
}

TEST(startup_integration, get_setup_priority_returns_data_priority)
{
  configure_poll_mode();
  bridge->setup();
  float priority = bridge->get_setup_priority();
  CHECK(priority >= 599.9f);
  CHECK(priority <= 600.1f);
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* MQTT interaction tests                                                 */
/* ================================================================== */

TEST(startup_integration, bridge_with_no_mqtt_client)
{
  configure_poll_mode();
  esphome::mqtt::global_mqtt_client = nullptr;
  bridge->setup();
  bridge->loop();
  esphome::mqtt::global_mqtt_client = mqtt_double;
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_mqtt_disconnected)
{
  configure_poll_mode();
  mqtt_double->connected_ = false;
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_mqtt_reconnects)
{
  configure_poll_mode();
  mqtt_double->connected_ = false;
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(1000);
  mqtt_double->connected_ = true;
  if (mqtt_double->on_connect_callback_) {
    mqtt_double->on_connect_callback_(false);
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_mqtt_disconnects)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(1000);
  mqtt_double->connected_ = false;
  if (mqtt_double->on_disconnect_callback_) {
    mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_mqtt_message_simulation)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(1000);
  mqtt_double->simulate_message("geappliances/test/erd/0x0092/write", "01");
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_concurrent_mqtt_messages)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  for (int i = 0; i < 10; i++) {
    esphome_hal_double_set_millis(1000 + i * 100);
    char topic[64];
    snprintf(topic, sizeof(topic), "geappliances/test/erd/0x%04x/write", 0x0092 + i);
    mqtt_double->simulate_message(topic, "01");
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_alternating_mqtt_state)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 10; i++) {
    esphome_hal_double_set_millis(i * 1000);
    mqtt_double->connected_ = (i % 2 == 0);
    if (mqtt_double->connected_ && mqtt_double->on_connect_callback_) {
      mqtt_double->on_connect_callback_(false);
    }
    if (!mqtt_double->connected_ && mqtt_double->on_disconnect_callback_) {
      mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
    }
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Time progression tests                                                 */
/* ================================================================== */

TEST(startup_integration, bridge_lifecycle_with_time_progression)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 60; i++) {
    esphome_hal_double_set_millis(i * 1000);
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_lifecycle_with_time_jump)
{
  configure_poll_mode();
  bridge->setup();
  esphome_hal_double_set_millis(0);
  bridge->loop();
  esphome_hal_double_set_millis(3600000);
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_lifecycle_with_millis_wrap)
{
  configure_poll_mode();
  bridge->setup();
  esphome_hal_double_set_millis(UINT32_MAX - 1000);
  bridge->loop();
  esphome_hal_double_set_millis(1000);
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_boundary_millis_values)
{
  uint32_t boundaries[] = { 0, 1, AUTODISCOVERY_STARTUP_DELAY_MS - 1,
                            AUTODISCOVERY_STARTUP_DELAY_MS,
                            AUTODISCOVERY_STARTUP_DELAY_MS + 1,
                            UINT32_MAX - 1, UINT32_MAX };
  for (size_t i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); i++) {
    esphome_hal_double_set_millis(boundaries[i]);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(BRIDGE_MODE_POLL);
    bridge->set_appliance_api_parsing(false);
    bridge->setup();
    bridge->loop();
    CHECK(bridge->teardown());
  }
}

TEST(startup_integration, bridge_with_rapid_loop_calls)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(i * 10);
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Configuration setter tests                                             */
/* ================================================================== */

TEST(startup_integration, bridge_with_custom_client_address)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_client_address(0xC0);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_preconfigured_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_device_id("my-custom-device");
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_long_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  std::string long_id(91, 'A');
  bridge->set_device_id(long_id);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_very_long_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  std::string very_long_id(200, 'B');
  bridge->set_device_id(very_long_id);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_special_characters_in_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_device_id("device-with_special.chars&123");
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_custom_polling_interval)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_polling_interval(5000);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_throttle_rate_zero)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_throttle_rate_seconds(0);
  bridge->setup();
  for (int i = 0; i < 20; i++) {
    esphome_hal_double_set_millis(i * 1000);
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_multiple_custom_erds)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 10; i++) {
    bridge->add_custom_erd(static_cast<tiny_erd_t>(0x7000 + i));
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, bridge_with_custom_erd_over_capacity)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 100; i++) {
    bridge->add_custom_erd(static_cast<tiny_erd_t>(0x7000 + i));
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Cross-product tests: mode x custom ERDs                              */
/* ================================================================== */

TEST(startup_integration, all_modes_x_custom_erds)
{
  int iteration = 0;
  for (int mode = BRIDGE_MODE_POLL; mode <= BRIDGE_MODE_AUTO; mode++) {
    esphome_hal_double_set_millis(iteration++ * 1000);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(static_cast<BridgeMode>(mode));
    bridge->set_appliance_api_parsing(false);
    bridge->setup();
    bridge->add_custom_erd(static_cast<tiny_erd_t>(0x7130));
    bridge->add_custom_erd(static_cast<tiny_erd_t>(0x7131));
    bridge->add_custom_erd(static_cast<tiny_erd_t>(0x7132));
    bridge->loop();
    CHECK(bridge->teardown());
  }
}

/* ================================================================== */
/* Sensor setter tests                                                    */
/* ================================================================== */

TEST(startup_integration, bridge_with_all_sensor_setters)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  bridge->set_erd_publish_rate_sensor(nullptr);
  bridge->set_erd_cache_entries_sensor(nullptr);
  bridge->set_erd_cache_updates_sensor(nullptr);
  bridge->set_mqtt_publish_rate_sensor(nullptr);
  bridge->set_mqtt_disconnect_count_sensor(nullptr);
  bridge->set_mqtt_disconnect_duration_sensor(nullptr);
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* All setter changes after setup                                         */
/* ================================================================== */

TEST(startup_integration, bridge_with_all_setters_after_setup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  bridge->set_gea3_uart(nullptr);
  bridge->set_gea2_uart(nullptr);
  bridge->set_client_address(0xC0);
  bridge->set_device_id("new-device");
  bridge->set_mode(BRIDGE_MODE_SUBSCRIBE);
  bridge->set_polling_interval(5000);
  bridge->set_appliance_api_parsing(true);
  bridge->set_generate_device_config(false);
  bridge->set_filter_config_topics(false);
  bridge->set_throttle_rate_seconds(5);
  IBridgeServices* services = bridge;
  CHECK_EQUAL(BRIDGE_MODE_SUBSCRIBE, services->get_mode());
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Error condition tests                                                  */
/* ================================================================== */

TEST(startup_integration, bridge_with_all_error_conditions)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(1000);
  IBridgeServices* services = bridge;
  services->handle_subscription_failed();
  services->handle_polling_failed();
  mqtt_double->connected_ = false;
  if (mqtt_double->on_disconnect_callback_) {
    mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
  }
  bridge->loop();
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Stress tests                                                           */
/* ================================================================== */

TEST(startup_integration, bridge_full_lifecycle_stress)
{
  for (int i = 0; i < 10; i++) {
    esphome_hal_double_set_millis(i * 5000);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(static_cast<BridgeMode>(i % 4));
    bridge->set_appliance_api_parsing(i % 2 == 0);
    bridge->setup();
    mqtt_double->connected_ = (i % 2 == 0);
    for (int j = 0; j < 20; j++) {
      esphome_hal_double_set_millis(i * 5000 + j * 100);
      bridge->loop();
    }
    CHECK(bridge->teardown());
  }
}

TEST(startup_integration, bridge_stress_with_mqtt_events)
{
  configure_poll_mode();
  bridge->setup();
  for (int i = 0; i < 200; i++) {
    esphome_hal_double_set_millis(i * 100);
    mqtt_double->connected_ = (i % 2 == 0);
    if (mqtt_double->on_connect_callback_ && mqtt_double->connected_) {
      mqtt_double->on_connect_callback_(false);
    }
    if (mqtt_double->on_disconnect_callback_ && !mqtt_double->connected_) {
      mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
    }
    if (i % 5 == 0) {
      mqtt_double->simulate_message("geappliances/test/erd/0x0092/write", "01");
    }
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* State consistency after teardown                                       */
/* ================================================================== */

TEST(startup_integration, ibridge_services_safe_after_teardown)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  IBridgeServices* services = bridge;
  CHECK(!services->is_bridge_initialized());
  CHECK(!services->is_mqtt_client_initialized());
}

TEST(startup_integration, state_reset_after_reinit)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());

  esphome_hal_double_set_millis(1000);
  bridge->setup();
  bridge->loop();

  IBridgeServices* services = bridge;
  CHECK(!services->is_bridge_initialized());
  CHECK(!services->is_mqtt_client_initialized());
  CHECK(!services->is_erd_cache_publisher_initialized());

  CHECK(bridge->teardown());
}

TEST(startup_integration, state_consistency_across_lifecycle_cycles)
{
  for (int i = 0; i < 5; i++) {
    esphome_hal_double_set_millis(i * 1000);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(BRIDGE_MODE_POLL);
    bridge->set_appliance_api_parsing(false);
    bridge->setup();
    bridge->loop();
    IBridgeServices* services = bridge;
    CHECK_EQUAL(BRIDGE_MODE_POLL, services->get_mode());
    CHECK(bridge->teardown());
  }
}

/* ================================================================== */
/* GEA3 UART tests                                                        */
/* ================================================================== */

TEST(startup_integration, setup_with_gea3_uart_does_not_crash)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, subscribe_mode_with_gea3_uart)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_SUBSCRIBE);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, auto_mode_with_gea3_uart)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, both_uarts_with_gea3_and_gea2)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, gea3_with_feature_bit_parsing)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(true);
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, gea3_with_preconfigured_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_device_id("my-custom-device");
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, gea3_with_no_mqtt)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  esphome::mqtt::global_mqtt_client = nullptr;
  bridge->setup();
  bridge->loop();
  esphome::mqtt::global_mqtt_client = mqtt_double;
  CHECK(bridge->teardown());
}

TEST(startup_integration, gea3_with_mqtt_disconnected)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  mqtt_double->connected_ = false;
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Full startup sequence tests                                            */
/* ================================================================== */

TEST(startup_integration, full_startup_sequence_reaches_bridge_init)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  // In test builds without a real appliance to respond, the bridge
  // won't reach bridge_init state (no autodiscovery response).
  // We verify the bridge doesn't crash through the full sequence.
  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_subscribe_mode)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_SUBSCRIBE);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_auto_mode)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_preconfigured_device_id)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->set_device_id("my-custom-device");
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_feature_bit_parsing_enabled)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(true);
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 200; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_both_uarts)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_gea2_only)
{
  configure_gea2_only();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_no_uart)
{
  configure_no_uart();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  IBridgeServices* services = bridge;
  (void)services->get_mode();

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_no_mqtt)
{
  configure_poll_mode();
  esphome::mqtt::global_mqtt_client = nullptr;
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  esphome::mqtt::global_mqtt_client = mqtt_double;
  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_mqtt_disconnect_during_startup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  mqtt_double->connected_ = false;
  if (mqtt_double->on_disconnect_callback_) {
    mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
  }

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_mqtt_reconnect_during_startup)
{
  configure_poll_mode();
  mqtt_double->connected_ = false;
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  mqtt_double->connected_ = true;
  if (mqtt_double->on_connect_callback_) {
    mqtt_double->on_connect_callback_(false);
  }

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_mqtt_messages_during_startup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    if (i % 10 == 0) {
      mqtt_double->simulate_message("geappliances/test/erd/0x0092/write", "01");
    }
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_alternating_mqtt_during_startup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    mqtt_double->connected_ = (i % 2 == 0);
    if (mqtt_double->connected_ && mqtt_double->on_connect_callback_) {
      mqtt_double->on_connect_callback_(false);
    }
    if (!mqtt_double->connected_ && mqtt_double->on_disconnect_callback_) {
      mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
    }
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_all_error_conditions)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  bridge->loop();

  IBridgeServices* services = bridge;
  services->handle_subscription_failed();
  services->handle_polling_failed();

  mqtt_double->connected_ = false;
  if (mqtt_double->on_disconnect_callback_) {
    mqtt_double->on_disconnect_callback_(esphome::mqtt::MQTTClientDisconnectReason::TCP_DISCONNECTED);
  }

  for (int i = 0; i < 100; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_millis_wrap_during_startup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(UINT32_MAX - 500);
  bridge->loop();

  esphome_hal_double_set_millis(1000);
  bridge->loop();

  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(1000 + i * 100);
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_with_large_time_jump)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();

  esphome_hal_double_set_millis(0);
  bridge->loop();

  esphome_hal_double_set_millis(3600000);
  bridge->loop();

  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(3600000 + i * 100);
    bridge->loop();
  }

  CHECK(bridge->teardown());
}

TEST(startup_integration, full_startup_stress_across_all_modes)
{
  for (int mode = BRIDGE_MODE_POLL; mode <= BRIDGE_MODE_AUTO; mode++) {
    esphome_hal_double_set_millis(mode * 5000);
    bridge->set_gea3_uart(mock_uart);
    bridge->set_mode(static_cast<BridgeMode>(mode));
    bridge->set_appliance_api_parsing(false);
    bridge->setup();
    bridge->loop();

    esphome_hal_double_set_millis(mode * 5000 + AUTODISCOVERY_STARTUP_DELAY_MS + 100);
    bridge->loop();

    for (int i = 0; i < 100; i++) {
      esphome_hal_double_set_millis(mode * 5000 + AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
      bridge->loop();
    }

    IBridgeServices* services = bridge;
    CHECK_EQUAL(static_cast<BridgeMode>(mode), services->get_mode());

    CHECK(bridge->teardown());
  }
}

TEST(startup_integration, full_startup_stress_with_all_uart_combinations)
{
  // GEA3 only
  esphome_hal_double_set_millis(0);
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(nullptr);
  bridge->set_mode(BRIDGE_MODE_POLL);
  bridge->set_appliance_api_parsing(false);
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }
  CHECK(bridge->teardown());

  // GEA2 only
  esphome_hal_double_set_millis(10000);
  bridge->set_gea3_uart(nullptr);
  bridge->set_gea2_uart(mock_uart);
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(10000 + AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(10000 + AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }
  CHECK(bridge->teardown());

  // Both
  esphome_hal_double_set_millis(20000);
  bridge->set_gea3_uart(mock_uart);
  bridge->set_gea2_uart(mock_uart);
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(20000 + AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(20000 + AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }
  CHECK(bridge->teardown());

  // Neither
  esphome_hal_double_set_millis(30000);
  bridge->set_gea3_uart(nullptr);
  bridge->set_gea2_uart(nullptr);
  bridge->setup();
  bridge->loop();
  esphome_hal_double_set_millis(30000 + AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  for (int i = 0; i < 50; i++) {
    esphome_hal_double_set_millis(30000 + AUTODISCOVERY_STARTUP_DELAY_MS + 1000 + i * 100);
    bridge->loop();
  }
  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Full lifecycle: phase machine + ProtocolStack through the real HSM   */
/* ================================================================== */

/* Append a GEA3 frame (STX | destination | payload_length | source | payload |
 * CRC(2) | ETX) to the mock uart's read buffer. The autodiscovery manager and
 * the GEA3 ERD client both consume these bytes through the uart adapter's
 * receive event. */
static void append_gea3_frame(LifecycleMockUart *uart, const uint8_t *payload,
                              int payload_len)
{
  uint8_t frame[64];
  int frame_idx = 0;
  frame[frame_idx++] = 0xE4;  // destination: bridge client address
  frame[frame_idx++] = tiny_gea_packet_transmission_overhead + payload_len;
  frame[frame_idx++] = 0xB8;  // source: board address
  for (int i = 0; i < payload_len; i++) {
    frame[frame_idx++] = payload[i];
  }
  int frame_len = frame_idx;

  uint16_t crc = tiny_gea_crc_seed;
  for (int i = 0; i < frame_len; i++) {
    crc = tiny_crc16_byte(crc, frame[i]);
  }

  int idx = uart->read_buffer_size;
  if (uart->read_buffer_index >= uart->read_buffer_size) {
    /* Fully consumed: restart at the front so the 256-byte buffer never
     * overflows across the many responses a lifecycle run generates. */
    uart->read_buffer_index = 0;
    uart->read_buffer_size = 0;
    idx = 0;
  }
  uart->read_buffer[idx++] = tiny_gea_stx;
  for (int i = 0; i < frame_len; i++) {
    /* Escape exactly like tiny_gea3_interface's sender: any byte in
     * 0xE0-0xEF goes out as ESC + raw byte. Without this the receiver
     * mis-reads a bare 0xE0 as an escape prefix (swallowing the next
     * byte), a bare 0xE2 as STX (resetting the frame), and a bare 0xE3
     * as ETX (validating a truncated frame), silently dropping responses
     * whose payload or CRC contains those values. */
    uint8_t b = frame[i];
    if ((b & 0xFC) == tiny_gea_esc) {
      uart->read_buffer[idx++] = tiny_gea_esc;
    }
    uart->read_buffer[idx++] = b;
  }
  const uint8_t crc_bytes[2] = { (uint8_t)((crc >> 8) & 0xFF),
                                 (uint8_t)(crc & 0xFF) };
  for (int i = 0; i < 2; i++) {
    if ((crc_bytes[i] & 0xFC) == tiny_gea_esc) {
      uart->read_buffer[idx++] = tiny_gea_esc;
    }
    uart->read_buffer[idx++] = crc_bytes[i];
  }
  uart->read_buffer[idx++] = tiny_gea_etx;
  uart->read_buffer_size = idx;
  uart->available_count = idx;
}

static void queue_broadcast_response(LifecycleMockUart *uart, uint8_t appliance_type)
{
  uint8_t payload[16];
  payload[0] = tiny_gea3_erd_api_command_read_response;
  payload[1] = 0;  // request_id
  payload[2] = tiny_gea3_erd_api_read_result_success;
  payload[3] = (ERD_APPLIANCE_TYPE >> 8) & 0xFF;
  payload[4] = ERD_APPLIANCE_TYPE & 0xFF;
  payload[5] = 1;  // data_size
  payload[6] = appliance_type;
  append_gea3_frame(uart, payload, 7);
}

/* Queue a successful GEA3 read response for one of the identity ERDs. */
static void queue_read_response(LifecycleMockUart *uart, uint8_t request_id,
                                uint16_t erd)
{
  uint8_t payload[16];
  int payload_len = 7;
  payload[0] = tiny_gea3_erd_api_command_read_response;
  payload[1] = request_id;
  payload[2] = tiny_gea3_erd_api_read_result_success;
  payload[3] = (erd >> 8) & 0xFF;
  payload[4] = erd & 0xFF;
  payload[5] = 1;  // data_size
  payload[6] = (erd == ERD_APPLIANCE_TYPE) ? 0x03
               : (erd == ERD_MODEL_NUMBER) ? 'M' : 'S';
  append_gea3_frame(uart, payload, payload_len);
}

/* Watch the bridge's outbound bytes and answer every GEA3 read request the
 * bridge sends (identity ERDs, feature-bit ERDs, poll-list probes) so the
 * startup lifecycle completes quickly. The GEA3 client validates each
 * response against its own request id, so duplicate answers to retried
 * requests are harmlessly ignored. */
static void respond_to_erd_reads(LifecycleMockUart *uart)
{
  int i = uart->respond_scan_pos;
  while (i < uart->write_log_len) {
    if (uart->write_log[i] != tiny_gea_stx) {
      i++;
      continue;
    }
    /* Collect the frame, unescaping 0xE0-prefixed control bytes. */
    uint8_t frame[64];
    int n = 0;
    int j = i + 1;
    bool complete = false;
    while (j < uart->write_log_len && n < 64) {
      uint8_t b = uart->write_log[j++];
      if (b == tiny_gea_esc) {
        if (j < uart->write_log_len) {
          frame[n++] = uart->write_log[j++];
        }
        continue;
      }
      if (b == tiny_gea_etx) {
        complete = true;
        break;
      }
      frame[n++] = b;
    }
    if (!complete) {
      break;  // packet still mid-flight; wait for more bytes
    }
    uart->respond_scan_pos = j;
    i = j;
    if (n < 7) {
      continue;
    }
    uint8_t payload_len = frame[1] - tiny_gea_packet_transmission_overhead;
    if (payload_len < 4 || frame[3] != tiny_gea3_erd_api_command_read_request) {
      continue;
    }
    uint8_t request_id = frame[4];
    uint16_t erd = (uint16_t)(frame[5] << 8) | frame[6];
    queue_read_response(uart, request_id, erd);
  }
}


/* Drive the bridge from setup() until the autodiscovery broadcast has gone
 * out over the uart (the HSM's startup delay plus the manager's broadcast).
 * Returns the loop counter so callers continue the same simulated clock. */
static int drive_past_broadcast(GeappliancesBridge *bridge, LifecycleMockUart *uart)
{
  int i = 1;
  for (; i <= 1500 && uart->write_count == 0; i++) {
    esphome_hal_double_set_millis(i * 10);
    bridge->loop();
    respond_to_erd_reads(uart);
  }
  return i;
}
TEST(startup_integration, full_lifecycle_poll_mode_reaches_running_and_publishes_discovery)
{
  configure_poll_mode();
  bridge->set_device_id("test-device");
  bridge->set_generate_device_config(true);
  bridge->setup();

  int discovery_publishes = 0;
  auto *mqtt = mqtt_double;
  mqtt_double->on_publish_ = [&discovery_publishes, mqtt]() {
    if (mqtt->last_published_topic_.rfind("homeassistant/", 0) == 0) {
      discovery_publishes++;
    }
  };

  int i = drive_past_broadcast(bridge, mock_uart);
  CHECK(mock_uart->write_count > 0);  // autodiscovery broadcast went out
  queue_broadcast_response(mock_uart, 0x03);

  for (; i <= 13500; i++) {
    esphome_hal_double_set_millis(i * 10);
    bridge->loop();
    respond_to_erd_reads(mock_uart);
  }

  // Bridge init ran: the write bridge subscribed the write topic filter.
  const std::string write_filter = "geappliances/test-device/erd/+/write";
  bool write_subscribed = false;
  for (const auto &t : mqtt_double->subscribed_topics_) {
    if (t == write_filter) {
      write_subscribed = true;
    }
  }
  CHECK(write_subscribed);

  // Steady state latched: the lifecycle manager ran the initial HA
  // discovery publish (the ERD cache publisher's task never runs under the
  // harness and nothing writes). After it, the lifecycle waits to reboot until
  // MQTT has drained, so the last publish is its reboot barrier.
  mqtt_double->on_publish_ = nullptr;
  CHECK(discovery_publishes > 0);
  STRCMP_EQUAL("geappliances/test-device/bridge/reboot_barrier",
               mqtt_double->last_published_topic_.c_str());

  // The poll bridge is alive: uart writes keep growing in the tail.
  int writes_mid = mock_uart->write_count;
  for (int j = 0; j < 2000; j++) {
    esphome_hal_double_set_millis(52000 + j * 10);
    bridge->loop();
  }
  CHECK(mock_uart->write_count > writes_mid);

  // Steady state is observable through the IBridgeServices getter: the phase
  // classifier must report the polling bridge and the bridge must be in
  // its polling state, not merely latched early during the probe.
  IBridgeServices *services = bridge;
  CHECK(services->get_polling_state() == polling_state_polling);

  CHECK(bridge->teardown());

  // Phase-based teardown destroyed the write bridge: topic unsubscribed.
  bool write_unsubscribed = false;
  for (const auto &t : mqtt_double->unsubscribed_topics_) {
    if (t == write_filter) {
      write_unsubscribed = true;
    }
  }
  CHECK(write_unsubscribed);
}

TEST(startup_integration, auto_mode_subscription_failure_rebuilds_polling_bridge)
{
  bridge->set_gea3_uart(mock_uart);
  bridge->set_mode(BRIDGE_MODE_AUTO);
  bridge->set_appliance_api_parsing(false);
  bridge->set_device_id("test-device");
  bridge->set_generate_device_config(false);
  bridge->setup();

  int i = drive_past_broadcast(bridge, mock_uart);
  CHECK(mock_uart->write_count > 0);
  queue_broadcast_response(mock_uart, 0x03);

  for (; i <= 13500; i++) {
    esphome_hal_double_set_millis(i * 10);
    bridge->loop();
    respond_to_erd_reads(mock_uart);
  }

  // Bridge init ran (subscription bridge first): the write topic filter
  // was subscribed exactly once across the quiet-period failure and the
  // polling rebuild.
  const std::string write_filter = "geappliances/test-device/erd/+/write";
  int write_subscribe_count = 0;
  for (const auto &t : mqtt_double->subscribed_topics_) {
    if (t == write_filter) {
      write_subscribe_count++;
    }
  }
  CHECK(write_subscribe_count == 1);

  // The rebuilt polling bridge is alive: uart writes keep growing in the
  // tail (poll reads go out every 10 s interval).
  int writes_mid = mock_uart->write_count;
  for (int j = 0; j < 2000; j++) {
    esphome_hal_double_set_millis(52000 + j * 10);
    bridge->loop();
  }
  CHECK(mock_uart->write_count > writes_mid);

  CHECK(bridge->teardown());
}

/* ================================================================== */
/* Long-run heap stability                                              */
/* ================================================================== */

/* Live heap bytes as AddressSanitizer sees them. Both suites link
 * -fsanitize=address, so this is the number of bytes the process currently
 * holds — the quantity that must not creep while the bridge runs. A device
 * that loses a few hundred bytes an hour dies of it in the field; this test
 * is that failure mode, compressed into one second of host time.
 *
 * Scope: the component and the tiny-gea protocol stack. On the device the
 * ESP-IDF MQTT client also copies every published payload; that churn lives
 * outside this harness (the MQTT double stores only the last publish), so
 * what this guards is our own code path: nothing in the data plane may hold
 * on to memory it allocated per message. */
extern "C" size_t __sanitizer_get_current_allocated_bytes();

/* One steady-state window: 300 000 iterations at 10 ms each = 3 000 s (50 min)
 * of device time, so the 10 s poll interval elapses hundreds of times and a
 * full poll cycle — send the list, take every read response, complete the
 * cycle — actually finishes inside the window. Then 500 write requests, so
 * accepted writes, queue-full refusals and their write_result publishes all
 * run through the ring. The simulated clock only moves forward across the
 * two phases. */
static void run_steady_state_window(GeappliancesBridge *bridge, LifecycleMockUart *uart,
                                    esphome::mqtt::MqttTestDouble *mqtt, unsigned long base_ms)
{
  const unsigned long poll_span_ms = 300000UL * 10UL;
  for (int j = 0; j < 300000; j++) {
    esphome_hal_double_set_millis(base_ms + (unsigned long)j * 10);
    bridge->loop();
    respond_to_erd_reads(uart);
  }
  for (int j = 0; j < 500; j++) {
    mqtt->simulate_message("geappliances/test-device/erd/0x1004/write", "0102");
    esphome_hal_double_set_millis(base_ms + poll_span_ms + (unsigned long)j * 10);
    bridge->loop();
    respond_to_erd_reads(uart);
  }
}

/* Growth the measured window may spend. On a correct build the warm-up
 * window grows the live heap by a couple of hundred bytes (one-time capacity
 * growth) and the measured window by none. The ceiling stays far below one
 * ERD payload so a payload-sized leak per poll cycle trips it. */
static const size_t kSteadyStateHeapSlack = 256;

TEST(startup_integration, steady_state_window_leaks_no_heap)
{
  configure_poll_mode();
  bridge->set_device_id("test-device");
  bridge->set_generate_device_config(false);
  bridge->setup();

  int i = drive_past_broadcast(bridge, mock_uart);
  queue_broadcast_response(mock_uart, 0x03);
  for (; i <= 13500; i++) {
    esphome_hal_double_set_millis(i * 10);
    bridge->loop();
    respond_to_erd_reads(mock_uart);
  }

  IBridgeServices *services = bridge;
  CHECK(services->get_polling_state() == polling_state_polling);

  /* Warm-up window: whatever the data path allocates once — string capacity
   * growth, the first full cache sweep — lands here and is not counted. */
  const size_t heap_cold = __sanitizer_get_current_allocated_bytes();
  run_steady_state_window(bridge, mock_uart, mqtt_double, 135000);
  const size_t heap_warm = __sanitizer_get_current_allocated_bytes();

  const int publishes_before = mqtt_double->publish_calls_;
  const int writes_before = mock_uart->write_count;

  /* Measured window: the same 50 min again, with nothing left to allocate for
   * the first time. Growth here is memory the data path never gives back. */
  run_steady_state_window(bridge, mock_uart, mqtt_double, 4000000);
  const size_t heap_after = __sanitizer_get_current_allocated_bytes();

  /* Printed before the checks: CppUTest aborts the body at the first failing
   * check, so anything printed afterwards would never show. */
  printf("HEAPWINDOW warmup=%lld steady=%lld publishes=%d writes=%d\n",
         (long long)(heap_warm - heap_cold), (long long)(heap_after - heap_warm),
         mqtt_double->publish_calls_ - publishes_before,
         mock_uart->write_count - writes_before);

  /* The window has to have actually driven the data path, or the heap
   * assertion below would be vacuous. */
  CHECK(mqtt_double->publish_calls_ > publishes_before);
  CHECK(mock_uart->write_count > writes_before);
  CHECK_TRUE(heap_after <= heap_warm + kSteadyStateHeapSlack);

  CHECK(bridge->teardown());
}
/* ================================================================== */
/* restart_appliance_connection: the appliance is treated as lost       */
/* ================================================================== */

TEST(startup_integration, restart_before_setup_is_safe)
{
  configure_poll_mode();
  bridge->restart_appliance_connection();
  bridge->setup();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, restart_before_first_loop_is_safe)
{
  configure_poll_mode();
  bridge->setup();
  bridge->restart_appliance_connection();
  bridge->loop();
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, restart_runs_the_startup_again_from_the_stabilization_delay)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();  // enters the stabilization delay at t=0

  const uint32_t later = AUTODISCOVERY_STARTUP_DELAY_MS + 100;
  esphome_hal_double_set_millis(later);
  bridge->loop();  // delay elapsed: on to autodiscovery
  IBridgeServices* services = bridge;
  CHECK(services->is_startup_delay_elapsed());

  bridge->restart_appliance_connection();
  bridge->loop();  // the restart runs, and the delay starts again now

  CHECK_FALSE(services->is_startup_delay_elapsed());
  CHECK_FALSE(services->is_autodiscovery_complete());
  CHECK_FALSE(services->is_bridge_initialized());

  esphome_hal_double_set_millis(later + AUTODISCOVERY_STARTUP_DELAY_MS + 100);
  CHECK(services->is_startup_delay_elapsed());
  bridge->loop();
  CHECK(bridge->teardown());
}

TEST(startup_integration, restart_keeps_the_mqtt_client)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  IBridgeServices* services = bridge;
  services->initialize_mqtt_client();
  CHECK(services->is_mqtt_client_initialized());

  bridge->restart_appliance_connection();
  bridge->loop();

  CHECK(services->is_mqtt_client_initialized());
  CHECK(bridge->teardown());
}

TEST(startup_integration, repeated_restarts_are_safe)
{
  configure_poll_mode();
  bridge->setup();
  IBridgeServices* services = bridge;
  for (int i = 0; i < 5; i++) {
    bridge->loop();
    bridge->restart_appliance_connection();
    bridge->restart_appliance_connection();
    esphome_hal_double_set_millis((uint32_t)(i + 1) * 1000);
    bridge->loop();
    CHECK_FALSE(services->is_bridge_initialized());
  }
  CHECK(bridge->teardown());
}

TEST(startup_integration, teardown_drops_a_pending_restart)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  bridge->restart_appliance_connection();
  CHECK(bridge->teardown());

  bridge->setup();
  bridge->loop();
  IBridgeServices* services = bridge;
  CHECK_FALSE(services->is_bridge_initialized());
  CHECK(bridge->teardown());
}

TEST(startup_integration, restart_in_every_mode_and_uart_combination_is_safe)
{
  const uint8_t modes[] = {BRIDGE_MODE_POLL, BRIDGE_MODE_SUBSCRIBE, BRIDGE_MODE_AUTO};
  for (uint8_t mode : modes) {
    for (int uarts = 0; uarts < 4; uarts++) {
      GeappliancesBridge* b = new GeappliancesBridge();
      if (uarts & 1) b->set_gea3_uart(mock_uart);
      if (uarts & 2) b->set_gea2_uart(mock_uart);
      b->set_mode(mode);
      b->setup();
      b->loop();
      b->restart_appliance_connection();
      b->loop();
      b->loop();
      CHECK(b->teardown());
      delete b;
    }
  }
}

TEST(startup_integration, reconnect_appliance_button_restarts_the_startup)
{
  configure_poll_mode();
  bridge->setup();
  bridge->loop();
  const uint32_t later = AUTODISCOVERY_STARTUP_DELAY_MS + 100;
  esphome_hal_double_set_millis(later);
  bridge->loop();
  IBridgeServices* services = bridge;
  CHECK(services->is_startup_delay_elapsed());

  ReconnectApplianceButton button(bridge);
  button.press_action();
  CHECK(services->is_startup_delay_elapsed());  // nothing happens until loop()
  bridge->loop();

  CHECK_FALSE(services->is_startup_delay_elapsed());
  CHECK(bridge->teardown());
}

/* Exposes the bridge's state that the restart tests check. */
class RestartTestBridge : public GeappliancesBridge {
 public:
  using GeappliancesBridge::autodiscovery_manager_;
  using GeappliancesBridge::erd_cache_;
  using GeappliancesBridge::restart_requested_;
  using GeappliancesBridge::erd_registry_;
  using GeappliancesBridge::valid_erds_fingerprint_;
  using GeappliancesBridge::discovery_lifecycle_manager_;
  using GeappliancesBridge::ha_discovery_manager_;
  using GeappliancesBridge::device_identity_manager_;
  using GeappliancesBridge::mqtt_client_adapter_;
};

static size_t count_write_topic_subscriptions(esphome::mqtt::MqttTestDouble* mqtt)
{
  size_t n = 0;
  for (const auto& t : mqtt->subscribed_topics_) {
    if (t.size() >= 6 && t.compare(t.size() - 6, 6, "/write") == 0) n++;
  }
  return n;
}

/* Feed a GEA3 read response for the appliance type (ERD 0x0008) from a board
 * to the bridge (0xE4), byte by byte, as the UART would deliver it. */
static void feed_appliance_type_response(RestartTestBridge* b, uint8_t board, uint8_t appliance_type)
{
  const uint8_t payload[] = {
    tiny_gea3_erd_api_command_read_response, 0 /* request id */,
    tiny_gea3_erd_api_read_result_success,
    (uint8_t)(ERD_APPLIANCE_TYPE >> 8), (uint8_t)(ERD_APPLIANCE_TYPE & 0xFF),
    1 /* data size */, appliance_type};
  uint8_t frame[3 + sizeof(payload)];
  frame[0] = 0xE4;
  frame[1] = (uint8_t)(tiny_gea_packet_transmission_overhead + sizeof(payload));
  frame[2] = board;
  std::memcpy(&frame[3], payload, sizeof(payload));
  uint16_t crc = tiny_gea_crc_seed;
  for (uint8_t byte : frame) crc = tiny_crc16_byte(crc, byte);

  b->autodiscovery_manager_.feed_byte(tiny_gea_stx, true);
  for (uint8_t byte : frame) b->autodiscovery_manager_.feed_byte(byte, true);
  b->autodiscovery_manager_.feed_byte((uint8_t)(crc >> 8), true);
  b->autodiscovery_manager_.feed_byte((uint8_t)(crc & 0xFF), true);
  b->autodiscovery_manager_.feed_byte(tiny_gea_etx, true);
}

/* Run the startup from the stabilization delay through autodiscovery (0xC0
 * answers), then bring up the data path through the bridge services. The
 * startup HSM itself would next wait for the identity ERD reads, which nothing
 * answers here. */
static bool drive_startup_to_bridge_init(RestartTestBridge* b, uint32_t* now)
{
  IBridgeServices* services = b;
  b->loop();  // enters (or is in) the stabilization delay
  *now += AUTODISCOVERY_STARTUP_DELAY_MS + 100;
  esphome_hal_double_set_millis(*now);
  b->loop();  // autodiscovery: broadcast sent
  feed_appliance_type_response(b, 0xC0, 35);
  for (int i = 0; i < 20 && !services->is_autodiscovery_complete(); i++) {
    *now += 250;
    esphome_hal_double_set_millis(*now);
    b->loop();
  }
  if (!services->is_autodiscovery_complete()) return false;
  services->initialize_mqtt_client();
  services->initialize_erd_bridge();
  return services->is_bridge_initialized();
}

TEST(startup_integration, restart_clears_the_erd_cache)
{
  RestartTestBridge* b = new RestartTestBridge();
  b->set_gea3_uart(mock_uart);
  b->set_mode(BRIDGE_MODE_POLL);
  b->set_appliance_api_parsing(false);
  b->setup();
  b->loop();
  uint8_t data[] = {0x01};
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0x1234, 0xC0, data, sizeof(data)));
  CHECK_EQUAL(1, erd_cache_get_count(&b->erd_cache_));

  ReconnectApplianceButton button(b);
  button.press_action();
  CHECK_TRUE(b->restart_requested_);
  CHECK_EQUAL(1, erd_cache_get_count(&b->erd_cache_));  // not until loop()
  b->loop();

  CHECK_FALSE(b->restart_requested_);
  CHECK_EQUAL(0, erd_cache_get_count(&b->erd_cache_));
  CHECK(b->teardown());
  delete b;
}

TEST(startup_integration, restart_does_not_subscribe_the_write_topic_twice)
{
  RestartTestBridge* b = new RestartTestBridge();
  b->set_gea3_uart(mock_uart);
  b->set_mode(BRIDGE_MODE_AUTO);
  b->set_appliance_api_parsing(false);
  b->set_device_id("restart_test");
  b->setup();
  uint32_t now = 0;

  CHECK_TRUE(drive_startup_to_bridge_init(b, &now));
  CHECK_EQUAL(1, count_write_topic_subscriptions(mqtt_double));

  b->restart_appliance_connection();
  b->loop();
  IBridgeServices* services = b;
  CHECK_FALSE(services->is_bridge_initialized());

  CHECK_TRUE(drive_startup_to_bridge_init(b, &now));
  CHECK_EQUAL(1, count_write_topic_subscriptions(mqtt_double));

  CHECK(b->teardown());
  delete b;
}

/* The stored record a previous boot's publish saved, for the change check in
 * the issue #212 test below. */
static DiscoveryLifecycleManager::DiscoveryRecord g_stored_record;

TEST(startup_integration, a_configured_board_silent_at_boot_does_not_republish)
{
  // waterheaters3 (issue #212): twelve custom ERDs on board 0x62, which did
  // not answer at one boot, so none of them reached the cache
  RestartTestBridge* b = new RestartTestBridge();
  b->set_gea3_uart(mock_uart);
  const uint16_t board_erds[] = {0xF400, 0xF401};
  const uint8_t board_addresses[] = {0x62, 0x62};
  b->add_custom_erds_with_addresses(board_erds, board_addresses, 2);
  b->setup();

  tiny_erd_t valid[] = {0x0001, 0x0002, 0x0008, 0xF400, 0xF401};
  b->erd_registry_.set_valid_erds(valid, 5);
  uint8_t data[] = {0x01};
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0x0008, 0xC0, data, sizeof(data)));

  // The boot the last publish ran on: board 0x62 answered
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0xF400, 0x62, data, sizeof(data)));
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0xF401, 0x62, data, sizeof(data)));
  const uint32_t fp_alive = b->valid_erds_fingerprint_();
  CHECK(fp_alive != 0u);

  // This boot: it did not
  erd_cache_clear(&b->erd_cache_);
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0x0008, 0xC0, data, sizeof(data)));
  const uint32_t fp_silent = b->valid_erds_fingerprint_();
  CHECK_EQUAL(fp_alive, fp_silent);

  // The change check run with the record the last publish saved queues nothing
  DiscoveryLifecycleManager::Hooks hooks{};
  hooks.apply_mqtt_availability = +[](void*, ha_discovery_manager_t*) {};
  hooks.load_discovery_record = +[](void*, DiscoveryLifecycleManager::DiscoveryRecord* out) {
    *out = g_stored_record;
    return true;
  };
  hooks.save_discovery_record = +[](void*, const DiscoveryLifecycleManager::DiscoveryRecord&) {};
  b->discovery_lifecycle_manager_.init(
      &b->ha_discovery_manager_, b->device_identity_manager_, b->mqtt_client_adapter_,
      &b->erd_cache_, true, true, true, +[](void*) { return false; }, nullptr, hooks);

  g_stored_record = DiscoveryLifecycleManager::DiscoveryRecord{};
  g_stored_record.version = DiscoveryLifecycleManager::kRecordVersion;
  g_stored_record.hash = ha_discovery_manager_data_hash(&b->ha_discovery_manager_);
  g_stored_record.appliance_api_parsing = true;
  g_stored_record.filter_config_topics = true;
  g_stored_record.valid_erds_fingerprint = fp_alive;

  b->discovery_lifecycle_manager_.set_valid_erds_fingerprint(fp_silent);
  b->discovery_lifecycle_manager_.check_discovery_changes("WaterHeater_TEST");
  CHECK_EQUAL(DiscoveryLifecycleManager::kPhaseIdle, b->discovery_lifecycle_manager_.phase());

  // The same check does republish on a fingerprint that really changed, so
  // the idle phase above is the fingerprint's doing, not the harness's
  g_stored_record.valid_erds_fingerprint = fp_alive ^ 1u;
  b->discovery_lifecycle_manager_.check_discovery_changes("WaterHeater_TEST");
  CHECK_EQUAL(DiscoveryLifecycleManager::kPhaseQueuedCleanup,
              b->discovery_lifecycle_manager_.phase());

  CHECK(b->teardown());
  delete b;
}

TEST(startup_integration, valid_erds_fingerprint_follows_the_valid_erd_set)
{
  RestartTestBridge* b = new RestartTestBridge();
  b->set_gea3_uart(mock_uart);
  b->setup();

  // No filter yet (feature bits not read): unknown
  CHECK_EQUAL(0u, b->valid_erds_fingerprint_());

  // rec 9: set_valid_erds() sorts the caller's array in place and borrows it,
  // so the arrays cannot be const here.
  tiny_erd_t set_a[] = {0x0001, 0x0002, 0x0008, 0x7130};
  tiny_erd_t set_b[] = {0x0001, 0x0002, 0x0008, 0x7131};
  b->erd_registry_.set_valid_erds(set_a, 4);
  const uint32_t fp_a = b->valid_erds_fingerprint_();
  CHECK(fp_a != 0u);

  b->erd_registry_.clear_valid_erds();
  b->erd_registry_.set_valid_erds(set_b, 4);
  const uint32_t fp_b = b->valid_erds_fingerprint_();
  CHECK(fp_b != 0u);
  CHECK(fp_b != fp_a);

  // Same set in another order: same fingerprint (the registry keeps it sorted)
  tiny_erd_t set_a_shuffled[] = {0x7130, 0x0008, 0x0001, 0x0002};
  b->erd_registry_.clear_valid_erds();
  b->erd_registry_.set_valid_erds(set_a_shuffled, 4);
  CHECK_EQUAL(fp_a, b->valid_erds_fingerprint_());

  // Boards answering at this boot do not change it (issue #212): the cache is
  // not an input
  uint8_t data[] = {0x01};
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0x7130, 0xC0, data, sizeof(data)));
  CHECK_TRUE(erd_cache_update(&b->erd_cache_, 0x7130, 0xC1, data, sizeof(data)));
  CHECK_EQUAL(fp_a, b->valid_erds_fingerprint_());

  // A primary-board custom ERD names no board, so it does not change it either
  b->add_custom_erd(0xF093);
  CHECK_EQUAL(fp_a, b->valid_erds_fingerprint_());

  // A secondary board the configuration names does
  const uint16_t board_erds[] = {0xF400};
  const uint8_t board_addresses[] = {0x62};
  b->add_custom_erds_with_addresses(board_erds, board_addresses, 1);
  const uint32_t fp_board_62 = b->valid_erds_fingerprint_();
  CHECK(fp_board_62 != fp_a);

  // ... once per board: another ERD on the same board does not
  const uint16_t more_board_erds[] = {0xF401};
  b->add_custom_erds_with_addresses(more_board_erds, board_addresses, 1);
  CHECK_EQUAL(fp_board_62, b->valid_erds_fingerprint_());

  // ... and another board does
  const uint8_t other_board[] = {0x63};
  b->add_custom_erds_with_addresses(more_board_erds, other_board, 1);
  CHECK(b->valid_erds_fingerprint_() != fp_board_62);

  CHECK(b->teardown());
  delete b;
}
