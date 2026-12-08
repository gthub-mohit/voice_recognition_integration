/**
 * GrihaSetu Voice-Integration — I2S microphone (INMP441)
 */

#ifndef VOICE_I2S_MIC_H
#define VOICE_I2S_MIC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "intent/command_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Install the I2S RX driver with the pins from device_config.h. */
bool i2s_mic_init(void);

/** Start the capture task that feeds WakeWord. Safe to re-call. */
bool i2s_mic_start(void);

/** Stop the capture task (before direct capture). Blocks up to 500 ms. */
void i2s_mic_stop(void);

/** Clear DMA buffers to flush out stale audio. */
void i2s_mic_flush(void);

/**
 * Read `seconds` of 16 kHz mono PCM directly into output (caller-owned
 * buffer, e.g. PSRAM). Returns the number of samples actually captured.
 */
size_t i2s_mic_capture_seconds(float seconds, int16_t* output);

/**
 * Read a single chunk of PCM samples directly from I2S RX.
 * Returns number of samples read (e.g. 512).
 */
size_t i2s_mic_read_chunk(int16_t* output, size_t max_samples, uint32_t timeout_ms);

/**
 * Audio pre-processing: removes DC offset and applies software gain with clipping.
 */
void i2s_mic_preprocess(int16_t* samples, size_t n, float gain);

/**
 * Non-blocking check for a recognized voice intent from the unified pipeline.
 * Returns true if an intent was detected and copies it into `out`.
 */
bool voice_pipeline_take_intent(voice_intent_t* out);

#ifdef __cplusplus
}
#endif

#endif // VOICE_I2S_MIC_H
