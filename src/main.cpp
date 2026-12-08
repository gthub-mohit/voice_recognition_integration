/**
 * GrihaSetu Voice-Integration — main
 *
 * Boot wiring for the voice remote:
 *   setup: pins, LED, NVS, registry/parser init, state machine, MQTT callback
 *   loop:  factory-reset hold, state machine, MQTT, LED, and — once in
 *          NORMAL_OPERATION — the voice pipeline (wake word / touch-to-talk
 *          -> 4 s capture -> MultiNet parse -> command.batch publish).
 *
 * Serial console accepts typed commands (e.g. "turn on bedroom light") and
 * runs them through the same parser — the fastest way to test the full
 * MQTT -> gateway -> Firebase -> device path without speaking.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#include "config/device_config.h"
#include "config/nvs_config.h"
#include "logic/state_machine.h"
#include "comms/mqtt_comm.h"
#include "led/led_status.h"
#include "audio/i2s_mic.h"
#include "audio/wake_word.h"
#include "intent/device_registry.h"
#include "intent/command_parser.h"

static const char* TAG = "main";

static bool s_audio_ready    = false; // models + mic task up
static uint32_t s_touch_last = 0;

// Registry re-sync cadence once online.
static const uint32_t REGISTRY_SYNC_MS = 300000UL;
static uint32_t s_last_sync_ms = 0;

// MQTT responses arrive on the esp-mqtt task; heavy work (registry table
// update, MultiNet phrase rebuild) is deferred to loop() via this slot.
static char s_response_buf[4096];
static volatile size_t s_response_len = 0;
static volatile bool s_response_pending = false;

static void on_mqtt_response(const char* payload, size_t length) {
    if (length >= sizeof(s_response_buf)) {
        ESP_LOGW(TAG, "response too large (%u) — dropped", (unsigned)length);
        return;
    }
    if (s_response_pending) return; // previous one not consumed yet — drop
    memcpy(s_response_buf, payload, length);
    s_response_buf[length] = '\0';
    s_response_len = length;
    s_response_pending = true;
}

static void handle_response(void) {
    if (!s_response_pending) return;
    s_response_pending = false;

    // registry.sync chunks carry a "devices" array; everything else
    // (command.batch acks) is just logged — the LED already gave feedback.
    if (strstr(s_response_buf, "\"devices\"")) {
        registry_handle_response(s_response_buf);
        if (!parser_refresh()) {
            ESP_LOGW(TAG, "phrase rebuild pending (parser not ready)");
        }
        return;
    }
    ESP_LOGI(TAG, "gateway: %s", s_response_buf);
}

// ── Voice pipeline ────────────────────────────────────────────────────────

static bool audio_start(void) {
    if (s_audio_ready) return true;
    if (!wake_word_init()) {
        ESP_LOGE(TAG, "WakeNet init failed");
        return false;
    }
    if (!i2s_mic_init()) {
        ESP_LOGE(TAG, "I2S mic init failed");
        return false;
    }
    if (!i2s_mic_start()) {
        ESP_LOGE(TAG, "mic task start failed");
        return false;
    }
    s_audio_ready = true;
    ESP_LOGI(TAG, "audio pipeline up (heap %u, PSRAM %u)",
             (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    return true;
}

static void dispatch_intent(const voice_intent_t* intent) {
    if (!intent || !intent->matched) return;
    char request[2048];
    if (!parser_intent_to_request(intent, request, sizeof(request))) {
        ESP_LOGW(TAG, "intent matched but no registry target");
        led_set_state(VOICE_LED_ERROR);
        return;
    }
    if (!mqtt_voice_publish_request(request)) {
        ESP_LOGW(TAG, "mqtt publish failed");
        led_set_state(VOICE_LED_ERROR);
        return;
    }
    ESP_LOGI(TAG, "dispatched: \"%s\" (%s %s)",
             intent->phrase[0] ? intent->phrase : "direct",
             intent->state ? "ON" : "OFF",
             intent->kind == VOICE_INTENT_SINGLE ? intent->channel : intent->type);
    led_set_state(VOICE_LED_SUCCESS);
}

// ── Serial console (typed commands) ───────────────────────────────────────

static void handle_serial(void) {
    static char line[192];
    static size_t len = 0;
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\r' || c == '\n') {
            if (len == 0) continue;
            line[len] = '\0';
            len = 0;
            if (strcmp(line, "sync") == 0) {
                registry_request_sync();
                continue;
            }
            voice_intent_t intent = parser_from_text(line);
            if (intent.error[0]) {
                Serial.printf("[intent] error: %s\n", intent.error);
                continue;
            }
            char request[2048];
            if (parser_intent_to_request(&intent, request, sizeof(request))) {
                if (mqtt_voice_publish_request(request)) {
                    Serial.printf("[intent] sent: %s\n", request);
                    led_set_state(VOICE_LED_SUCCESS);
                } else {
                    Serial.println("[intent] mqtt publish failed");
                    led_set_state(VOICE_LED_ERROR);
                }
            } else {
                Serial.println("[intent] not publishable");
                led_set_state(VOICE_LED_ERROR);
            }
            continue;
        }
        if (len < sizeof(line) - 1) line[len++] = c;
    }
}

// ── Factory reset hold ────────────────────────────────────────────────────

static void check_factory_reset(void) {
    static uint32_t hold_start = 0;
    if (digitalRead(RESET_PIN) == LOW) {
        if (hold_start == 0) hold_start = millis();
        else if (millis() - hold_start > 2000) led_set_state(VOICE_LED_FACTORY_RESET);
        if (millis() - hold_start >= RESET_HOLD_MS) {
            ESP_LOGW(TAG, "Factory reset!");
            led_set_state(VOICE_LED_FACTORY_RESET);
            config_clear();
            delay(1000);
            ESP.restart();
        }
    } else {
        hold_start = 0;
    }
}

// ── Arduino entry points ──────────────────────────────────────────────────

void setup() {
    setCpuFrequencyMhz(80); // Match 80MHz sdkconfig to stay safely within USB LDO current limits
    Serial.begin(115200);
    delay(200);
    ESP_LOGI(TAG, "GrihaSetu Voice Remote %s (%s)", FIRMWARE_VERSION, HW_FAMILY);

    pinMode(TOUCH_PIN, INPUT_PULLDOWN);
    pinMode(RESET_PIN, INPUT_PULLUP);

    led_init();
    led_set_state(VOICE_LED_CONNECTING);

    config_storage_init();
    if (config_exists()) config_load(&g_voice_config);
    config_ensure_device_id(&g_voice_config);
    ESP_LOGI(TAG, "device id: %s", g_voice_config.device_id);

    registry_begin();
    parser_init();

    mqtt_voice_set_response_callback(on_mqtt_response);
    sm_init_voice();
}

void loop() {
    check_factory_reset();
    sm_run_voice();
    mqtt_voice_loop();
    led_update();
    handle_serial();
    handle_response();

    if (sm_get_state_voice() == VOICE_STATE_NORMAL_OPERATION) {
        if (!s_audio_ready) {
            // Models are big; bring them up only once the cloud path is live.
            audio_start();
        } else if (mqtt_voice_connected()) {
            if (s_last_sync_ms == 0 || millis() - s_last_sync_ms >= REGISTRY_SYNC_MS) {
                if (registry_request_sync()) {
                    s_last_sync_ms = millis();
                }
            }
            voice_intent_t intent = {};
            if (voice_pipeline_take_intent(&intent)) {
                dispatch_intent(&intent);
            }
        }
    }
    delay(5); // Yield to FreeRTOS so IDLE1 task can feed the watchdog
}
