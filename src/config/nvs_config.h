/**
 * GrihaSetu Voice-Integration — Configuration Storage (NVS/Preferences)
 *
 * Same API surface as esp32_master_aws/config/nvs_config.h, implemented over
 * the ESP32 NVS (Preferences) partition instead of LittleFS — the voice remote
 * stores only short strings and has no relay-state files to persist, so a
 * filesystem would be dead weight on the 4 MB layout.
 *
 * Provision-state semantics match the master firmware exactly:
 *   0 = never provisioned  -> PROVISION_AP
 *   1 = WiFi saved         -> WIFI_CONNECTING, then validate
 *   2 = validated (creds)  -> WIFI_CONNECTING, then MQTT
 */

#ifndef VOICE_NVS_CONFIG_H
#define VOICE_NVS_CONFIG_H

#include <stddef.h>
#include <stdint.h>
#include "device_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Open the NVS namespace. Call once from setup(). */
void config_storage_init(void);

/** True once any provisioning data has been written. */
bool config_exists(void);

/** Load the full config. Returns false (and zeroes the struct) if absent. */
bool config_load(voice_config_t* config);

/** Persist the full config. */
bool config_save(const voice_config_t* config);

/** Wipe every stored value (factory reset). */
void config_clear(void);

uint8_t config_get_provision_state(void);
bool    config_set_provision_state(uint8_t state);

/**
 * Save MQTT credentials separately from the main config, mirroring the
 * master's mqtt_creds.json split — the validate TLS session leaves the heap
 * tight, so credential writes must stay small and independent.
 * Either pointer may be NULL to skip that field.
 */
void config_save_mqtt_creds(const char* mqtt_password, const char* mqtt_broker_host);

/**
 * Load MQTT credentials into the provided buffers (zero-terminated on
 * failure). Either buffer may be NULL to skip it.
 */
void config_load_mqtt_creds(char* mqtt_password_buf, size_t pw_max,
                            char* mqtt_broker_host_buf, size_t host_max);

/** Ensure the config has a device id ("vr" + MAC suffix), generating one if absent. */
void config_ensure_device_id(voice_config_t* config);

#ifdef __cplusplus
}
#endif

#endif // VOICE_NVS_CONFIG_H
