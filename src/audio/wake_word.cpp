/**
 * GrihaSetu Voice-Integration — Wake word (implementation)
 *
 * WakeNet "hilili" ("Hi, Lily"), DET_MODE_90. A 2.5 s refractory window
 * stops one utterance re-triggering across consecutive frames.
 */

#include "wake_word.h"
#include "sr_models.h"

#include <Arduino.h>
#include <model_path.h>
#include <esp_wn_iface.h>
#include <esp_wn_models.h>

static const char* TAG = "wake_word";

static const esp_wn_iface_t* s_wake = nullptr;
static model_iface_data_t* s_wake_data = nullptr;
static volatile bool s_detected = false;
static uint32_t s_last_detection = 0;

bool wake_word_init(void) {
    srmodel_list_t* models = sr_models_get();
    if (!models) return false;

    char* name = esp_srmodel_filter(models, ESP_WN_PREFIX, "hilili");
    if (!name) name = const_cast<char*>("wn9_hilili_tts");
    s_wake = esp_wn_handle_from_name(name);
    if (!s_wake) return false;
    s_wake_data = s_wake->create(name, DET_MODE_90);
    if (!s_wake_data) return false;

    ESP_LOGI(TAG, "%s ready: chunk=%d rate=%dHz", name,
             s_wake->get_samp_chunksize(s_wake_data),
             s_wake->get_samp_rate(s_wake_data));
    return true;
}

bool wake_word_process(int16_t* samples) {
    if (!s_wake || !s_wake_data || !samples) return false;
    if (millis() - s_last_detection < 2500) return false;
    if (s_wake->detect(s_wake_data, samples) == WAKENET_DETECTED) {
        s_detected = true;
        s_last_detection = millis();
        return true;
    }
    return false;
}

float wake_word_get_cmd_gain(float target_db) {
    if (!s_wake || !s_wake_data || !s_wake->get_vol_gain) return 1.5f;
    float gain = s_wake->get_vol_gain(s_wake_data, target_db);
    if (!(gain > 0.0f && gain <= 100.0f)) return 1.5f;
    if (gain < 0.5f) return 0.5f;
    if (gain > 6.0f) return 6.0f;
    return gain;
}

bool wake_word_take_detected(void) {
    bool result = s_detected;
    s_detected = false;
    return result;
}
