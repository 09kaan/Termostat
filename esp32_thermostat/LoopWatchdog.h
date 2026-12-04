#pragma once
#include <Arduino.h>
#include <esp_idf_version.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

// This is a loop-progress watchdog, NOT a WiFi/Firebase-success watchdog.
// TWDT is a shared ESP-IDF facility: its timeout/panic policy is global.
// Existing task subscriptions are left in place; IDF5 idle defaults preserved.
namespace LoopWatchdog {
static const uint32_t kTimeoutSeconds = 120;
static bool armed = false;
static bool feedErrorLogged = false;
#if ESP_IDF_VERSION_MAJOR >= 5
static esp_task_wdt_user_handle_t loopUser = nullptr;
#endif

static void reportBoot() {
  const esp_reset_reason_t reason = esp_reset_reason();
  if (reason == ESP_RST_TASK_WDT || reason == ESP_RST_INT_WDT || reason == ESP_RST_WDT) {
    Serial.println("[WDT] Previous reset was watchdog-related; inspect preceding logs");
  }
}

// Call once at the END of setup(), from the same task as loop().
// Startup hangs before this point are intentionally not covered by this patch.
static bool begin() {
  if (armed) return true;
  esp_err_t result;
#if ESP_IDF_VERSION_MAJOR >= 5
  esp_task_wdt_config_t config = {};
  config.timeout_ms = kTimeoutSeconds * 1000UL;
  config.trigger_panic = true;
  // Preserve the SDK-configured idle-task monitoring, rather than disabling it.
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0) && CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
  config.idle_core_mask |= 1U;
#endif
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1) && CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
  config.idle_core_mask |= 2U;
#endif
  result = esp_task_wdt_init(&config);
  if (result == ESP_ERR_INVALID_STATE) result = esp_task_wdt_reconfigure(&config);
  if (result == ESP_OK) {
    // A named user cannot be fed by Arduino's automatic loop-task watchdog feed.
    result = esp_task_wdt_add_user("thermostat_loop_completed", &loopUser);
  }
#else
  // Arduino-ESP32 2.x / ESP-IDF 4.x uses seconds, not milliseconds.
  // Re-initialization updates the shared timeout without deleting subscribers.
  result = esp_task_wdt_init(kTimeoutSeconds, true);
  if (result == ESP_OK && esp_task_wdt_status(nullptr) != ESP_OK) {
    result = esp_task_wdt_add(nullptr);
  }
#endif
  if (result != ESP_OK) {
    Serial.printf("[WDT] NOT ARMED: init/subscribe error=%d\n", (int)result);
    return false;
  }
  armed = true;
  Serial.printf("[WDT] Armed: loop progress, timeout=%lu s, IDF=%d\n",
                (unsigned long)kTimeoutSeconds, ESP_IDF_VERSION_MAJOR);
  return true;
}

// Feed only after a complete pass through the actual thermostat loop.
// Never feed from a timer, another task, a retry loop, or each HTTP call.
static void completedCycle() {
  if (!armed) return;
#if ESP_IDF_VERSION_MAJOR >= 5
  const esp_err_t result = esp_task_wdt_reset_user(loopUser);
#else
  const esp_err_t result = esp_task_wdt_reset();
#endif
  if (result != ESP_OK && !feedErrorLogged) {
    feedErrorLogged = true;
    Serial.printf("[WDT] Feed failed: error=%d\n", (int)result);
  }
}
} // namespace LoopWatchdog
