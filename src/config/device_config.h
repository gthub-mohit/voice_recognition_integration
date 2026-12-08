/**
 * GrihaSetu Voice-Integration — Device Configuration
 *
 * Single source of truth for deployment-specific settings, mirroring
 * esp32_master_aws/config/device_config.h.
 *
 * Hardware: ESP32-S3 N4R8 voice remote (4 MB flash, 8 MB octal PSRAM)
 *   - INMP441 I2S microphone  — WS=GPIO4, SCK=GPIO5, SD=GPIO6
 *   - Touch-to-talk input     — GPIO1, active high
 *   - Factory reset button    — GPIO0, active low, hold 5 s
 *   - WS2812 status LED       — GPIO48 (optional)
 *
 * Pin assignments live here (not scattered in modules) exactly as the master
 * firmware does it. Strapping pins 3, 45, 46 are deliberately unassigned.
 */

#ifndef VOICE_DEVICE_CONFIG_H
#define VOICE_DEVICE_CONFIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ═══════════════════════════════════════════════════════════════════════
//  PIN ASSIGNMENTS (hardcoded — do NOT change unless the PCB changes)
// ═══════════════════════════════════════════════════════════════════════

#define TOUCH_PIN       1   // GPIO1  — touch-to-talk, active HIGH
#define RESET_PIN       0   // GPIO0  — factory reset, active LOW, hold 5 s
#define LED_PIN        48   // GPIO48 — WS2812 status LED data
#define I2S_WS_PIN      4   // GPIO4  — INMP441 word select
#define I2S_SCK_PIN     5   // GPIO5  — INMP441 serial clock
#define I2S_SD_PIN      6   // GPIO6  — INMP441 serial data

#define RESET_HOLD_MS        5000UL  // hold RESET_PIN low this long to wipe
#define TOUCH_DEBOUNCE_MS      250UL

// ═══════════════════════════════════════════════════════════════════════
//  IDENTITY
// ═══════════════════════════════════════════════════════════════════════

/** Device hardware family reported to validateHome and /status. */
#define HW_FAMILY          "esp32s3_voice_remote"
/** Firmware version reported on /status and MQTT presence. */
#define FIRMWARE_VERSION   "2.0.0-voice"

/** Max WiFi slots, matching the master firmware (slot 1 = wifi_ssid). */
#define MAX_WIFI_NETWORKS  5

/** Provision states, identical semantics to the master firmware. */
#define PROVISION_STATE_NONE       0
#define PROVISION_STATE_WIFI_DONE  1
#define PROVISION_STATE_COMPLETE   2

// ═══════════════════════════════════════════════════════════════════════
//  CONFIG STRUCT
// ═══════════════════════════════════════════════════════════════════════

/**
 * Voice remote configuration. Plain char buffers (no Arduino String) so the
 * struct is POD, memcpy-able, and shares nothing with the heap — the same
 * discipline as the master's device_config_12f_t.
 *
 * mqtt_password/mqtt_broker_host are issued by validateHome (v2 contract)
 * and are what the AWS IoT custom authorizer checks at connect.
 */
typedef struct {
    char device_id[24];                       // "vr" + MAC suffix, set at first boot
    char wifi_ssid[MAX_WIFI_NETWORKS][33];
    char wifi_password[MAX_WIFI_NETWORKS][65];
    char home_id[65];
    char login_id[65];
    char auth_password[65];                   // home credential password
    char auth_key[65];                        // home credential auth key
    char device_label[65];
    char room[33];
    char floor[33];
    char mqtt_password[129];                  // issued by validateHome
    char mqtt_broker_host[129];               // AWS IoT ATS endpoint
    uint8_t provision_state;                  // PROVISION_STATE_*
} voice_config_t;

#ifdef __cplusplus
}
#endif

#endif // VOICE_DEVICE_CONFIG_H
