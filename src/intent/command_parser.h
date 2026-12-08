/**
 * GrihaSetu Voice-Integration — command parsing (MultiNet + text)
 */

#ifndef VOICE_COMMAND_PARSER_H
#define VOICE_COMMAND_PARSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest device id / name string carried in an intent. */
#define VOICE_INTENT_STR 64
/** Command batches match the gateway's MAX_BATCH (default 32). */
#define VOICE_MAX_COMMANDS 32

typedef enum {
  VOICE_INTENT_NONE = 0,
  VOICE_INTENT_SINGLE,    // one device channel
  VOICE_INTENT_TYPE_WIDE, // every channel of a type ("all lights")
  VOICE_INTENT_ROOM_TYPE, // every channel in a room ("all bedroom fans")
  VOICE_INTENT_ALL,       // everything
} voice_intent_kind_t;

typedef struct {
  bool matched;
  voice_intent_kind_t kind;
  bool state;                   // true = ON, false = OFF
  char device_id[VOICE_INTENT_STR];
  char channel[8];              // "ch0".."ch7"
  char room[32];
  char type[16];                // "light" | "fan" | "switch" | "socket"
  char phrase[64];              // Exact matched phrase: "turn off bedroom light"
  char error[48];
} voice_intent_t;

/** Load the MultiNet model (mn5q8_en) from the model partition. */
bool parser_init(void);

/** Rebuild the MultiNet phrase list from the current device registry. */
bool parser_refresh(void);

/** Recognize a command from recorded PCM. */
voice_intent_t parser_from_pcm(int16_t* samples, size_t sample_count);

/** Prepare MultiNet for a new command listening session (cleans state). */
void parser_start_session(void);

/** Process one 512-sample chunk through MultiNet. Returns true if intent matched. */
bool parser_process_chunk(const int16_t* chunk, voice_intent_t* out_intent);

/**
 * Process one 512-sample chunk through MultiNet and return raw MultiNet state:
 *   0 = ESP_MN_STATE_DETECTING, 1 = ESP_MN_STATE_DETECTED, 2 = ESP_MN_STATE_TIMEOUT.
 */
int parser_process_chunk_state(const int16_t* chunk, voice_intent_t* out_intent);

/**
 * Listen and detect command in real-time streaming mode directly from I2S mic.
 * Reads chunk by chunk, pre-processes, feeds MultiNet, and returns IMMEDIATELY on detection or timeout.
 * timeout_ms: max listening time (e.g. 6000ms).
 */
voice_intent_t parser_listen_stream(uint32_t timeout_ms);

/** Recognize a command from a text string (serial / test path). */
voice_intent_t parser_from_text(const char* raw);

/** Map a MultiNet command id back to its intent. */
voice_intent_t parser_from_multinet_id(int command_id);

/**
 * Expand a matched intent against the registry and build a command.batch
 * request payload. Returns false when nothing in the registry matches.
 */
bool parser_intent_to_request(const voice_intent_t* intent, char* out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif // VOICE_COMMAND_PARSER_H
