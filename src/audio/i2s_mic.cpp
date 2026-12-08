/**
 * GrihaSetu Voice-Integration — I2S microphone (implementation)
 *
 * INMP441 on I2S0 RX: 16 kHz, 32-bit slot (24-bit left-justified), left
 * channel only. A dedicated FreeRTOS task (Core 1) reads 256-sample DMA
 * frames, applies a continuous IIR DC-blocking high-pass filter (~39 Hz),
 * and feeds WakeNet (480 samples) or MultiNet (512 samples) scaled with
 * WakeNet's calibrated -6 dBFS speaker gain.
 */

#include "i2s_mic.h"
#include "wake_word.h"
#include "../config/device_config.h"
#include "intent/command_parser.h"
#include "led/led_status.h"

#include <Arduino.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <esp_mn_iface.h>
#include <math.h>

static const char* TAG = "i2s_mic";

static constexpr i2s_port_t PORT = I2S_NUM_0;
static constexpr int SAMPLE_RATE = 16000;
static constexpr int DMA_LEN = 256;     // samples per DMA read chunk (16 ms)

static constexpr int CMD_TIMEOUT_MS   = 6500;  // safety guard above MultiNet's 6000 ms window
static constexpr int WAKE_FLUSH_MS    = 80;    // brief 80 ms flush for trailing "Lily" tail
static constexpr int WAKE_COOLDOWN_MS = 1500;  // 1.5 s cooldown after command session
static constexpr int32_t ENERGY_GATE_THR = 180; // WakeNet RMS gate threshold

typedef enum {
    PIPE_STATE_WAKE = 0,
    PIPE_STATE_CMD
} pipe_state_t;

static volatile pipe_state_t s_pipe_state = PIPE_STATE_WAKE;
static uint32_t s_cmd_deadline = 0;
static uint32_t s_flush_until = 0;
static uint32_t s_wake_cooldown_until = 0;
static bool s_session_primed = false;
static float s_cmd_gain = 1.5f;

// Continuous single-pole IIR DC blocker (~39 Hz cutoff @ 16 kHz)
static float s_hp_x1 = 0.0f;
static float s_hp_y1 = 0.0f;

static portMUX_TYPE s_intent_mux = portMUX_INITIALIZER_UNLOCKED;
static voice_intent_t s_pending_intent = {};
static volatile bool s_has_intent = false;

static TaskHandle_t s_task = nullptr;
static volatile bool s_running = false;

bool voice_pipeline_take_intent(voice_intent_t* out) {
    if (!out) return false;
    bool taken = false;
    portENTER_CRITICAL(&s_intent_mux);
    if (s_has_intent) {
        *out = s_pending_intent;
        s_has_intent = false;
        taken = true;
    }
    portEXIT_CRITICAL(&s_intent_mux);
    return taken;
}

static inline int16_t clamp_pcm(int32_t v) {
    if (v >  32767) return  32767;
    if (v < -32768) return -32768;
    return static_cast<int16_t>(v);
}

static inline int16_t extract_pcm(int32_t raw32) {
    return clamp_pcm(raw32 >> 15);
}

static void dc_block_stream(int16_t* s, int n) {
    constexpr float ALPHA = 0.985f;
    float x1 = s_hp_x1;
    float y1 = s_hp_y1;
    for (int i = 0; i < n; i++) {
        float x = static_cast<float>(s[i]);
        float y = x - x1 + ALPHA * y1;
        x1 = x;
        y1 = y;
        s[i] = clamp_pcm(static_cast<int32_t>(lroundf(y)));
    }
    s_hp_x1 = x1;
    s_hp_y1 = y1;
}

void i2s_mic_preprocess(int16_t* s, size_t n, float gain) {
    if (!s || n == 0) return;
    int64_t sum = 0;
    for (size_t i = 0; i < n; i++) sum += s[i];
    int32_t dc = static_cast<int32_t>(sum / static_cast<int64_t>(n));
    for (size_t i = 0; i < n; i++) {
        s[i] = clamp_pcm(static_cast<int32_t>((s[i] - dc) * gain));
    }
}

static int32_t calculate_rms(const int16_t* s, int n) {
    if (n <= 0) return 0;
    int64_t sumsq = 0;
    for (int i = 0; i < n; i++) {
        int32_t x = s[i];
        sumsq += (int64_t)x * x;
    }
    return static_cast<int32_t>(sqrt(static_cast<double>(sumsq) / static_cast<double>(n)) + 0.5);
}

static void enter_wake_mode(uint32_t now) {
    s_pipe_state = PIPE_STATE_WAKE;
    s_wake_cooldown_until = now + WAKE_COOLDOWN_MS;
    s_session_primed = false;
}

static void capture_task(void*) {
    int32_t* raw_dma = static_cast<int32_t*>(heap_caps_malloc(DMA_LEN * sizeof(int32_t), MALLOC_CAP_INTERNAL));
    int16_t* pcm_chunk = static_cast<int16_t*>(heap_caps_malloc(DMA_LEN * sizeof(int16_t), MALLOC_CAP_INTERNAL));
    int16_t* wn_buf = static_cast<int16_t*>(heap_caps_malloc(480 * sizeof(int16_t), MALLOC_CAP_INTERNAL));
    int16_t* mn_buf = static_cast<int16_t*>(heap_caps_malloc(512 * sizeof(int16_t), MALLOC_CAP_INTERNAL));
    int wn_idx = 0;
    int mn_idx = 0;

    if (!raw_dma || !pcm_chunk || !wn_buf || !mn_buf) {
        ESP_LOGE(TAG, "capture task alloc failed");
        free(raw_dma);
        free(pcm_chunk);
        free(wn_buf);
        free(mn_buf);
        s_running = false;
        s_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    s_hp_x1 = 0.0f;
    s_hp_y1 = 0.0f;
    s_running = true;

    while (s_running) {
        size_t bytes = 0;
        if (i2s_read(PORT, raw_dma, DMA_LEN * sizeof(int32_t), &bytes, portMAX_DELAY) != ESP_OK) continue;
        int n = static_cast<int>(bytes / sizeof(int32_t));
        if (n <= 0) continue;

        // Extract 24-bit audio in 32-bit slot down to 16-bit PCM and apply smooth DC-blocker
        for (int i = 0; i < n; i++) {
            pcm_chunk[i] = extract_pcm(raw_dma[i]);
        }
        dc_block_stream(pcm_chunk, n);

        uint32_t now = millis();

        if (s_pipe_state == PIPE_STATE_WAKE) {
            if (now < s_wake_cooldown_until) {
                continue;
            }
            int32_t rms = calculate_rms(pcm_chunk, n);
            bool energy_open = (rms > ENERGY_GATE_THR);
            for (int i = 0; i < n; i++) {
                wn_buf[wn_idx++] = pcm_chunk[i];
                if (wn_idx >= 480) {
                    if (energy_open && wake_word_process(wn_buf)) {
                        s_cmd_gain = wake_word_get_cmd_gain(-6.0f);
                        ESP_LOGI(TAG, ">>> WAKE WORD DETECTED ('Hi, Lily') (rms=%ld, agc_gain=%.2fx) <<<",
                                 (long)rms, s_cmd_gain);
                        s_pipe_state = PIPE_STATE_CMD;
                        s_cmd_deadline = now + CMD_TIMEOUT_MS;
                        s_flush_until  = now + WAKE_FLUSH_MS;
                        s_session_primed = false;
                        mn_idx = 0;
                        led_set_state(VOICE_LED_LISTENING);
                        ESP_LOGI(TAG, "=== CMD MODE === flushing %dms then listening...", WAKE_FLUSH_MS);
                        wn_idx = 0;
                        break;
                    }
                    wn_idx = 0;
                }
            }
        } else {
            // PIPE_STATE_CMD
            if (now >= s_cmd_deadline) {
                ESP_LOGW(TAG, "CMD safety timeout (%dms)", CMD_TIMEOUT_MS);
                led_set_state(VOICE_LED_ERROR);
                enter_wake_mode(now);
                wn_idx = 0;
                mn_idx = 0;
                continue;
            }

            if (now < s_flush_until) {
                continue; // discard brief trailing wake-word audio
            }

            if (!s_session_primed) {
                parser_start_session();
                s_session_primed = true;
                mn_idx = 0;
            }

            for (int i = 0; i < n; i++) {
                mn_buf[mn_idx++] = clamp_pcm(static_cast<int32_t>(lroundf(pcm_chunk[i] * s_cmd_gain)));
                if (mn_idx >= 512) {
                    voice_intent_t intent = {};
                    int st = parser_process_chunk_state(mn_buf, &intent);
                    mn_idx = 0;
                    if (st == ESP_MN_STATE_DETECTED) {
                        ESP_LOGI(TAG, "=== COMMAND ACCEPTED ===: \"%s\"", intent.phrase);
                        portENTER_CRITICAL(&s_intent_mux);
                        s_pending_intent = intent;
                        s_has_intent = true;
                        portEXIT_CRITICAL(&s_intent_mux);
                        led_set_state(VOICE_LED_SUCCESS);
                        enter_wake_mode(now);
                        wn_idx = 0;
                        break;
                    } else if (st == ESP_MN_STATE_TIMEOUT) {
                        led_set_state(VOICE_LED_ERROR);
                        enter_wake_mode(now);
                        wn_idx = 0;
                        break;
                    }
                }
            }
        }
    }

    free(raw_dma);
    free(pcm_chunk);
    free(wn_buf);
    free(mn_buf);
    s_task = nullptr;
    vTaskDelete(nullptr);
}

bool i2s_mic_init(void) {
    i2s_config_t config = {};
    config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_RX);
    config.sample_rate = SAMPLE_RATE;
    config.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT; // 32-bit slot for clean INMP441 24-bit alignment
    config.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
    config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
    config.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
    config.dma_buf_count = 8;
    config.dma_buf_len = DMA_LEN;
    config.use_apll = false;
    config.tx_desc_auto_clear = false;
    config.fixed_mclk = 0;
    if (i2s_driver_install(PORT, &config, 0, nullptr) != ESP_OK) return false;

    i2s_pin_config_t pins = {};
    pins.mck_io_num = I2S_PIN_NO_CHANGE;
    pins.bck_io_num = I2S_SCK_PIN;
    pins.ws_io_num = I2S_WS_PIN;
    pins.data_out_num = I2S_PIN_NO_CHANGE;
    pins.data_in_num = I2S_SD_PIN;
    if (i2s_set_pin(PORT, &pins) != ESP_OK) return false;
    i2s_zero_dma_buffer(PORT);

    ESP_LOGI(TAG, "INMP441 32-bit ready: WS=GPIO%d SCK=GPIO%d SD=GPIO%d",
             I2S_WS_PIN, I2S_SCK_PIN, I2S_SD_PIN);
    return true;
}

bool i2s_mic_start(void) {
    if (s_running) return true;
    return xTaskCreatePinnedToCore(capture_task, "voice_i2s", 8192, nullptr, 3,
                                   &s_task, 1) == pdPASS;
}

void i2s_mic_stop(void) {
    s_running = false;
    uint32_t start = millis();
    while (s_task && millis() - start < 500) delay(1);
}

void i2s_mic_flush(void) {
    i2s_zero_dma_buffer(PORT);
}

size_t i2s_mic_capture_seconds(float seconds, int16_t* output) {
    if (!output || seconds <= 0) return 0;
    const size_t total = static_cast<size_t>(seconds * SAMPLE_RATE);
    size_t captured = 0;
    int32_t raw[DMA_LEN];
    while (captured < total) {
        size_t bytes = 0;
        size_t wanted = min(static_cast<size_t>(DMA_LEN), total - captured);
        if (i2s_read(PORT, raw, wanted * sizeof(int32_t), &bytes, pdMS_TO_TICKS(250)) != ESP_OK) break;
        size_t samples = bytes / sizeof(int32_t);
        for (size_t i = 0; i < samples; i++) {
            output[captured + i] = extract_pcm(raw[i]);
        }
        captured += samples;
    }
    return captured;
}

size_t i2s_mic_read_chunk(int16_t* output, size_t max_samples, uint32_t timeout_ms) {
    if (!output || max_samples == 0) return 0;
    size_t to_read = min(max_samples, static_cast<size_t>(512));
    int32_t raw[512];
    size_t bytes_read = 0;
    if (i2s_read(PORT, raw, to_read * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(timeout_ms)) != ESP_OK) {
        return 0;
    }
    size_t count = bytes_read / sizeof(int32_t);
    for (size_t i = 0; i < count; i++) {
        output[i] = extract_pcm(raw[i]);
    }
    return count;
}
