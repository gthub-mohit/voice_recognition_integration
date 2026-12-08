/**
 * GrihaSetu Voice-Integration — local home device registry (implementation)
 *
 * The gateway answers registry.sync with one entry per controllable channel
 * (device_id, channel, name, label, room, floor, type), chunked 12 at a
 * time. We accumulate the chunks in a PSRAM table so command parsing stays
 * fully local: "bedroom lights on" resolves to device+channel without a
 * cloud round-trip per utterance.
 */

#include "device_registry.h"
#include "../comms/mqtt_comm.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <esp_log.h>

static const char* TAG = "registry";

static voice_device_t* s_devices = nullptr;
static size_t s_count = 0;
static volatile bool s_loaded = false;

bool registry_begin(void) {
    if (!s_devices) {
        s_devices = static_cast<voice_device_t*>(
            heap_caps_calloc(VOICE_MAX_DEVICES, sizeof(voice_device_t), MALLOC_CAP_SPIRAM));
        if (!s_devices) {
            ESP_LOGE(TAG, "PSRAM alloc failed");
            return false;
        }
    }
    return true;
}

bool registry_loaded(void) { return s_loaded; }

size_t registry_count(void) { return s_count; }

const voice_device_t* registry_at(size_t index) {
    return (s_devices && index < s_count) ? &s_devices[index] : nullptr;
}

bool registry_request_sync(void) {
    if (!mqtt_voice_connected()) return false;
    char request[128];
    char request_id[13];
    uint32_t now = millis();
    snprintf(request_id, sizeof(request_id), "rs%08lx", (unsigned long)now);
    snprintf(request, sizeof(request),
             "{\"v\":1,\"request_id\":\"%s\",\"ts\":%lu,\"op\":\"registry.sync\"}",
             request_id, (unsigned long)(now / 1000));
    return mqtt_voice_publish_request(request);
}

void registry_handle_response(const char* payload) {
    if (!s_devices || !payload) return;
    // One chunk is 12 entries; 12 * ~300 bytes of JSON fits comfortably.
    DynamicJsonDocument doc(8192);
    if (deserializeJson(doc, payload) != DeserializationError::Ok) {
        ESP_LOGW(TAG, "bad registry payload");
        return;
    }
    JsonArrayConst devices = doc["devices"].as<JsonArrayConst>();
    if (devices.isNull()) return;

    // The gateway re-sends the whole registry in fresh chunks; chunk 0 of a
    // new sync resets the table so stale entries don't linger.
    int chunk = doc["chunk"] | -1;
    if (chunk == 0) s_count = 0;

    for (JsonObjectConst dev : devices) {
        if (s_count >= VOICE_MAX_DEVICES) break;
        voice_device_t* slot = &s_devices[s_count];
        strlcpy(slot->device_id, dev["device_id"] | "", sizeof(slot->device_id));
        strlcpy(slot->channel, dev["channel"] | "", sizeof(slot->channel));
        strlcpy(slot->name, dev["name"] | "", sizeof(slot->name));
        strlcpy(slot->label, dev["label"] | "", sizeof(slot->label));
        strlcpy(slot->room, dev["room"] | "", sizeof(slot->room));
        strlcpy(slot->floor, dev["floor"] | "", sizeof(slot->floor));
        strlcpy(slot->type, dev["type"] | "", sizeof(slot->type));
        if (slot->device_id[0] && slot->channel[0]) s_count++;
    }
    s_loaded = true;
    ESP_LOGI(TAG, "registry chunk %d/%d: %u entries total",
             chunk, doc["chunks"] | 0, (unsigned)s_count);
}
