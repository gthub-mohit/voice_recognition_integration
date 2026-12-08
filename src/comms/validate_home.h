/**
 * GrihaSetu Voice-Integration — validateHome client
 *
 * v1-style client (single function: check WiFi → build JSON payload →
 * HTTPS POST → filtered parse → persist credentials), adapted to the v2
 * contract: the remote identifies itself as device_type="voice_remote",
 * registers zero channels, and consumes mqtt_password + mqtt_broker_host.
 *
 * The same invariants as the master firmware's VALIDATE_MASTER path:
 *   - Pin the Google Trust Services root (setInsecure() is banned in v2).
 *     NTP sync runs BEFORE this call, so TLS chain validation has a clock.
 *   - 15 s HTTP timeout.
 *   - Never log the response body — it carries mqtt_password.
 */

#ifndef VOICE_VALIDATE_HOME_H
#define VOICE_VALIDATE_HOME_H

#include <stddef.h>
#include "config/device_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Parse a validateHome response body (v2 contract) into the provided
 * buffers. Kept separate from validate_home_run() so the contract test can
 * exercise it without a network stack.
 * @return true when success=true and both mqtt fields are non-empty.
 */
bool validate_home_parse_response(const char* body,
                                  char* mqtt_password_buf, size_t pw_max,
                                  char* mqtt_broker_host_buf, size_t host_max);

/**
 * Call the validateHome Cloud Function with the config's credentials.
 * On success, copies the issued credentials into *config, marks the
 * provision state COMPLETE, persists everything, and returns true.
 * @return true on success (config updated + saved); false leaves config
 *         untouched apart from a possible provision-state rollback.
 */
bool validate_home_run(voice_config_t* config);

#ifdef __cplusplus
}
#endif

#endif // VOICE_VALIDATE_HOME_H
