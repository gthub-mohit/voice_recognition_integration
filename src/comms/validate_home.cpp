/**
 * GrihaSetu Voice-Integration — validateHome client (implementation)
 *
 * Flow ported from GrihaSetu-v1's FirebaseRemote::validateHome (the proven
 * provisioning client) onto the v2 backend contract:
 *   - payload: home_id, login_id, password, auth_key, device_id,
 *              device_type="voice_remote", num_channels=0, channels={},
 *              device_label, room, floor, hw_family
 *   - response: success, mqtt_password, mqtt_broker_host (filtered parse)
 *
 * The endpoint is the same Cloud Function the master firmware calls; the
 * Firebase project id has been "grihasetu-v1" since v1 (see .firebaserc).
 */

#include "validate_home.h"
#include "../config/nvs_config.h"
#include "google_roots.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

static const char* TAG = "validate_home";

#define VALIDATE_HOME_URL "https://us-central1-grihasetu-v1.cloudfunctions.net/validateHome"

bool validate_home_parse_response(const char* body,
                                  char* mqtt_password_buf, size_t pw_max,
                                  char* mqtt_broker_host_buf, size_t host_max) {
    if (!body || !mqtt_password_buf || !mqtt_broker_host_buf) return false;
    mqtt_password_buf[0]    = '\0';
    mqtt_broker_host_buf[0] = '\0';

    // Filter the response down to the fields we actually read — the body also
    // echoes registry data and grows as the Cloud Function gains fields.
    StaticJsonDocument<128> filter;
    filter["success"]          = true;
    filter["error"]            = true;
    filter["mqtt_password"]    = true;
    filter["mqtt_broker_host"] = true;

    DynamicJsonDocument doc(512);
    DeserializationError err = deserializeJson(doc, body,
                                               DeserializationOption::Filter(filter));
    if (err) return false;
    if (!(doc["success"] | false)) return false;

    const char* pw   = doc["mqtt_password"]    | "";
    const char* host = doc["mqtt_broker_host"] | "";
    if (!pw[0] || !host[0]) return false;

    strlcpy(mqtt_password_buf,    pw,   pw_max);
    strlcpy(mqtt_broker_host_buf, host, host_max);
    return true;
}

bool validate_home_run(voice_config_t* config) {
    if (!config) return false;
    if (WiFi.status() != WL_CONNECTED) {
        ESP_LOGE(TAG, "WiFi not connected");
        return false;
    }

    // ── Build JSON payload ──
    // num_channels=0 + device_type=voice_remote: the Cloud Function's
    // allowlisted voice path registers zero channels, stores home_id and
    // device_type in the DynamoDB credential row (which the AWS IoT custom
    // authorizer keys the voice topics on), and never seeds relay state.
    DynamicJsonDocument payload(512);
    payload["home_id"]      = config->home_id;
    payload["login_id"]     = config->login_id;
    payload["password"]     = config->auth_password;
    payload["auth_key"]     = config->auth_key;
    payload["device_id"]    = config->device_id;
    payload["device_type"]  = "voice_remote";
    payload["device_label"] = config->device_label;
    payload["room"]         = config->room;
    payload["floor"]        = config->floor;
    payload["hw_family"]    = HW_FAMILY;
    payload["num_channels"] = 0;
    payload.createNestedObject("channels");

    String body;
    serializeJson(payload, body);

    // Free any retained WiFi scan buffer before the handshake.
    WiFi.scanDelete();

    // ── HTTPS request — mbedTLS with the pinned GTS root. The system clock
    // is synced first (state machine NTP_SYNC), so notBefore/notAfter
    // validation has a wall clock to read. No BearSSL calls exist on ESP32.
    WiFiClientSecure tls;
    tls.setCACert(GOOGLE_GTS_ROOT_R1_PEM);

    ESP_LOGI(TAG, "POST validateHome (home=%s device=%s heap %u)",
             config->home_id, config->device_id, (unsigned)ESP.getFreeHeap());

    HTTPClient http;
    if (!http.begin(tls, VALIDATE_HOME_URL)) {
        ESP_LOGE(TAG, "http.begin failed");
        return false;
    }
    http.addHeader("Content-Type", "application/json");
    http.setTimeout(15000);   // 15 s, same as the master firmware
    const int status = http.POST(body);
    if (status != HTTP_CODE_OK) {
        String e = (status > 0) ? http.getString() : http.errorToString(status);
        ESP_LOGE(TAG, "validateHome HTTP %d: %s", status, e.c_str());
        http.end();
        return false;
    }
    const String response = http.getString();
    http.end();

    // SECURITY: do NOT log the raw response — it carries mqtt_password.
    ESP_LOGI(TAG, "validateHome OK (%d bytes, parsing...)", response.length());

    char mqtt_password[sizeof(config->mqtt_password)];
    char mqtt_broker_host[sizeof(config->mqtt_broker_host)];
    if (!validate_home_parse_response(response.c_str(),
                                      mqtt_password, sizeof(mqtt_password),
                                      mqtt_broker_host, sizeof(mqtt_broker_host))) {
        ESP_LOGE(TAG, "Validation rejected or fields missing");
        return false;
    }

    strlcpy(config->mqtt_password,    mqtt_password,    sizeof(config->mqtt_password));
    strlcpy(config->mqtt_broker_host, mqtt_broker_host, sizeof(config->mqtt_broker_host));
    config->provision_state = PROVISION_STATE_COMPLETE;

    config_set_provision_state(PROVISION_STATE_COMPLETE);
    config_save_mqtt_creds(mqtt_password, mqtt_broker_host);
    if (!config_save(config)) {
        ESP_LOGE(TAG, "Config save failed after validation");
        return false;
    }
    return true;
}
