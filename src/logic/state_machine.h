/**
 * GrihaSetu Voice-Integration — State Machine
 *
 * Ported from esp32_master_aws/logic/state_machine.h. Same states and
 * semantics (provision states, NTP-before-TLS, latching MQTT init), minus
 * the master-only machinery (mesh manager, relays, local control server,
 * fallback hotspot — a voice remote has no local control plane to serve).
 *
 * Voice additions: NORMAL_OPERATION arms the audio pipeline and requests a
 * registry sync from the gateway so command parsing has targets.
 */

#ifndef VOICE_STATE_MACHINE_H
#define VOICE_STATE_MACHINE_H

#include "config/device_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_STATE_BOOT = 0,
    VOICE_STATE_READ_CONFIG,
    VOICE_STATE_PROVISION_AP,
    VOICE_STATE_PROVISION_AP_LISTEN,
    VOICE_STATE_WIFI_CONNECTING,
    VOICE_STATE_NTP_SYNC,
    VOICE_STATE_VALIDATE,
    VOICE_STATE_MQTT_CONNECTING,
    VOICE_STATE_NORMAL_OPERATION,
    VOICE_STATE_OFFLINE_MODE,
    VOICE_STATE_ERROR
} voice_state_t;

// Shared config instance — defined in state_machine.cpp, extern'd here so
// main.cpp can read device_id etc. without a second load.
extern voice_config_t g_voice_config;

void sm_init_voice(void);
void sm_run_voice(void);

voice_state_t sm_get_state_voice(void);
const char*  sm_get_state_name_voice(voice_state_t state);

void sm_enter_provision_voice(void);

#ifdef __cplusplus
}
#endif

#endif // VOICE_STATE_MACHINE_H
