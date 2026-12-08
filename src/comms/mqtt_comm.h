/**
 * GrihaSetu Voice-Integration — MQTT comms (AWS IoT Core)
 *
 * Same API shape as esp32_master_aws/comms/mqtt_comm.h: latching init,
 * a loop hook driven by main, connection query, and a response callback
 * registered by the application. Uses the IDF esp-mqtt client (its own
 * FreeRTOS task) with the AWS IoT custom authorizer flow:
 *   - clientId  = device_id (identity — the authorizer matches it to the
 *                 DynamoDB credential row)
 *   - username  = "?x-amz-customauthorizer-name=grihasetu-custom-auth"
 *                 (selects the authorizer; leading '?' because the value
 *                 must ride in the username as a query string on an empty
 *                 username — identical to the master firmware)
 *   - password  = per-device mqtt_password issued by validateHome
 *   - ALPN "mqtt" over TLS 443 (websocket-free MQTT)
 *
 * Topics (all under grihasetu/v1/<device_id>/self/):
 *   voice/request  — publish: registry.sync + command.batch requests
 *   voice/response — subscribe: gateway replies (registry chunks, acks)
 *   status         — publish retained: online/offline presence (LWT)
 */

#ifndef VOICE_MQTT_COMM_H
#define VOICE_MQTT_COMM_H

#include <stddef.h>
#include "config/device_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Fired when a message arrives on voice/response. Payload is NUL-terminated. */
typedef void (*mqtt_voice_response_cb_t)(const char* payload, size_t length);

/**
 * Initialise and start the client. Latches: safe (and intended) to call on
 * every state-machine pass until it succeeds, mirroring
 * mqtt_comm_init_12f().
 */
bool mqtt_voice_init(const char* broker_host, const char* device_id,
                     const char* mqtt_password);

/** Driven from main loop; esp-mqtt owns its own task, so currently a no-op. */
void mqtt_voice_loop(void);

bool mqtt_voice_connected(void);

/** Publish a request on voice/request (QoS 1, not retained). */
bool mqtt_voice_publish_request(const char* payload);

/** Publish a presence message on status (QoS 1, retained). */
bool mqtt_voice_publish_status(const char* status);

void mqtt_voice_set_response_callback(mqtt_voice_response_cb_t callback);

#ifdef __cplusplus
}
#endif

#endif // VOICE_MQTT_COMM_H
