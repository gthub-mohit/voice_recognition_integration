/**
 * GrihaSetu Voice-Integration — Wake word (WakeNet "Hi, Lily")
 */

#ifndef VOICE_WAKE_WORD_H
#define VOICE_WAKE_WORD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Load the WakeNet model. Returns false when no wake model is present. */
bool wake_word_init(void);

/** Feed one frame of samples (frame size = model chunk size). */
bool wake_word_process(int16_t* samples);

/** Compute recommended linear AGC gain to bring wake speaker level to target_db (e.g. -6.0f). */
float wake_word_get_cmd_gain(float target_db);

/** Latching detector: true once per detection, then auto-clears. */
bool wake_word_take_detected(void);

#ifdef __cplusplus
}
#endif

#endif // VOICE_WAKE_WORD_H
