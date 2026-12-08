/**
 * GrihaSetu Voice-Integration — local home device registry
 */

#ifndef VOICE_DEVICE_REGISTRY_H
#define VOICE_DEVICE_REGISTRY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum channel entries held from registry.sync (gateway chunks of 12). */
#define VOICE_MAX_DEVICES 96
/** Longest id / label / name / room / type string kept. */
#define VOICE_DEV_STR 64

/** One controllable channel, as reported by the gateway's registry.sync. */
typedef struct {
    char device_id[VOICE_DEV_STR];
    char channel[8];    // "ch0".."ch7"
    char name[VOICE_DEV_STR];  // channel name, e.g. "Light"
    char label[VOICE_DEV_STR]; // device label
    char room[VOICE_DEV_STR];
    char floor[VOICE_DEV_STR];
    char type[VOICE_DEV_STR];  // device_type, e.g. "relay_controller"
} voice_device_t;

/** Init (allocates the table in PSRAM). Call once at boot. */
bool registry_begin(void);

/** True when a registry.sync chunk has populated the table. */
bool registry_loaded(void);

/** Number of channel entries currently held. */
size_t registry_count(void);

/** Pointer to entry at index, or NULL when out of range. */
const voice_device_t* registry_at(size_t index);

/** Publish a registry.sync request over MQTT. Returns false when not connected. */
bool registry_request_sync(void);

/** Handle one `registry.sync` chunk (JSON with `chunk`, `chunks`, `devices`). */
void registry_handle_response(const char* payload);

#ifdef __cplusplus
}
#endif

#endif // VOICE_DEVICE_REGISTRY_H
