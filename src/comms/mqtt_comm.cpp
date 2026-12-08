/**
 * GrihaSetu Voice-Integration — MQTT comms (implementation)
 *
 * See mqtt_comm.h for the wire contract. The client config is rebuilt on
 * every mqtt_voice_init() call (latched via s_client != nullptr), and the
 * topic buffers are owned here because esp-mqtt keeps raw pointers into
 * the config for the lifetime of the client.
 */

#include "mqtt_comm.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_event.h>
#include <mqtt_client.h>

static const char* TAG = "mqtt_voice";

// MQTT username — selects which custom authorizer IoT Core invokes.
// AWS IoT Core requires authorizer-selection query params (e.g.
// x-amz-customauthorizer-name) to ride in the username as a query string
// appended to an otherwise empty username — hence the leading '?'.
// The device identity is the MQTT clientId, not the username.
static const char* MQTT_USERNAME = "?x-amz-customauthorizer-name=grihasetu-custom-auth";

static const char* AWS_ROOT_CA PROGMEM = R"EOF(
-----BEGIN CERTIFICATE-----
MIIDQTCCAimgAwIBAgITBmyfz5m/jAo54vB4ikPmljZbyjANBgkqhkiG9w0BAQsF
ADA5MQswCQYDVQQGEwJVUzEPMA0GA1UEChMGQW1hem9uMRkwFwYDVQQDExBBbWF6
b24gUm9vdCBDQSAxMB4XDTE1MDUyNjAwMDAwMFoXDTM4MDExNzAwMDAwMFowOTEL
MAkGA1UEBhMCVVMxDzANBgNVBAoTBkFtYXpvbjEZMBcGA1UEAxMQQW1hem9uIFJv
b3QgQ0EgMTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALJ4gHHKeNXj
ca9HgFB0fW7Y14h29Jlo91ghYPl0hAEvrAIthtOgQ3pOsqTQNroBvo3bSMgHFzZM
9O6II8c+6zf1tRn4SWiw3te5djgdYZ6k/oI2peVKVuRF4fn9tBb6dNqcmzU5L/qw
IFAGbHrQgLKm+a/sRxmPUDgH3KKHOVj4utWp+UhnMJbulHheb4mjUcAwhmahRWa6
VOujw5H5SNz/0egwLX0tdHA114gk957EWW67c4cX8jJGKLhD+rcdqsq08p8kDi1L
93FcXmn/6pUCyziKrlA4b9v7LWIbxcceVOF34GfID5yHI9Y/QCB/IIDEgEw+OyQm
jgSubJrIqg0CAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMC
AYYwHQYDVR0OBBYEFIQYzIU07LwMlJQuCFmcx7IQTgoIMA0GCSqGSIb3DQEBCwUA
A4IBAQCY8jdaQZChGsV2USggNiMOruYou6r4lK5IpDB/G/wkjUu0yKGX9rbxenDI
U5PMCCjjmCXPI6T53iHTfIUJrU6adTrCC2qJeHZERxhlbI1Bjjt/msv0tadQ1wUs
N+gDS63pYaACbvXy8MWy7Vu33PqUXHeeE6V/Uq2v8viTO96LXFvKWlJbYK8U90vv
o/ufQJVtMVT8QtPHRh8jrdkPSHCa2XV4cdFyQzR1bldZwgJcJmApzyMZFo6IQ6XU
5MsI+yMRQ+hDKXJioaldXgjUkK642M4UwtBV8ob2xJNDd2ZhwLnoQdeXeGADbkpy
rqXRfboQnoZsG4q5WTP468SQvvG5
-----END CERTIFICATE-----
)EOF";

static esp_mqtt_client_handle_t s_client = nullptr;
static char s_request_topic[64];
static char s_response_topic[64];
static char s_status_topic[64];
static volatile bool s_connected = false;
static mqtt_voice_response_cb_t s_response_cb = nullptr;

static String from_buffer(const char* data, int length) {
    String out;
    out.reserve(length);
    for (int i = 0; i < length; i++) out += data[i];
    return out;
}

static esp_err_t on_event(esp_mqtt_event_handle_t event) {
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            s_connected = true;
            ESP_LOGI(TAG, "Connected to AWS IoT");
            // Gateway replies arrive here; QoS 1 so a dropped chunk is retried.
            esp_mqtt_client_subscribe(event->client, s_response_topic, 1);
            mqtt_voice_publish_status("online");
            break;
        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "Disconnected");
            break;
        case MQTT_EVENT_DATA:
            if (s_response_cb && event->topic && event->topic_len > 0) {
                String topic = from_buffer(event->topic, event->topic_len);
                if (topic == s_response_topic) {
                    // NUL-terminate the payload for the JSON-parsing callback.
                    char* buf = (char*)malloc(event->data_len + 1);
                    if (buf) {
                        memcpy(buf, event->data, event->data_len);
                        buf[event->data_len] = '\0';
                        s_response_cb(buf, event->data_len);
                        free(buf);
                    }
                }
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

bool mqtt_voice_init(const char* broker_host, const char* device_id,
                     const char* mqtt_password) {
    if (s_client) return true;   // latched
    if (!broker_host || !broker_host[0] || !device_id || !mqtt_password) return false;

    snprintf(s_request_topic,  sizeof(s_request_topic),
             "grihasetu/v1/%s/self/voice/request", device_id);
    snprintf(s_response_topic, sizeof(s_response_topic),
             "grihasetu/v1/%s/self/voice/response", device_id);
    snprintf(s_status_topic,   sizeof(s_status_topic),
             "grihasetu/v1/%s/self/status", device_id);

    // The strings above must outlive the client: esp-mqtt stores the pointers.
    static char alpn[] = "mqtt";
    static char host[129];
    static char client_id[24];
    static char password[129];
    strlcpy(host, broker_host, sizeof(host));
    strlcpy(client_id, device_id, sizeof(client_id));
    strlcpy(password, mqtt_password, sizeof(password));

    esp_mqtt_client_config_t mqtt = {};
    mqtt.host = host;
    mqtt.port = 443;
    mqtt.transport = MQTT_TRANSPORT_OVER_SSL;
    mqtt.client_id = client_id;
    mqtt.username = MQTT_USERNAME;
    mqtt.password = password;
    mqtt.cert_pem = AWS_ROOT_CA;
    mqtt.alpn_protos = (const char**)&alpn;
    mqtt.keepalive = 60;
    mqtt.disable_clean_session = 1;
    mqtt.lwt_topic = s_status_topic;
    mqtt.lwt_msg = "{\"v\":1,\"status\":\"offline\",\"device_type\":\"voice_remote\"}";
    mqtt.lwt_qos = 1;
    mqtt.lwt_retain = 1;
    mqtt.buffer_size = 4096;
    mqtt.out_buffer_size = 2048;
    mqtt.event_handle = on_event;

    s_client = esp_mqtt_client_init(&mqtt);
    if (!s_client) {
        ESP_LOGE(TAG, "esp_mqtt_client_init failed");
        return false;
    }
    if (esp_mqtt_client_start(s_client) != ESP_OK) {
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "MQTT client started (host=%s id=%s)", host, client_id);
    return true;
}

void mqtt_voice_loop(void) {
    /* esp-mqtt owns its FreeRTOS task — nothing to pump here. */
}

bool mqtt_voice_connected(void) {
    return s_connected;
}

bool mqtt_voice_publish_status(const char* status) {
    if (!s_client || !s_connected) return false;

    DynamicJsonDocument doc(512);
    doc["v"] = 1;
    doc["status"] = status;
    doc["device_type"] = "voice_remote";
    doc["hw"] = HW_FAMILY;
    doc["fw"] = FIRMWARE_VERSION;
    doc["ip"] = WiFi.localIP().toString();
    String body;
    serializeJson(doc, body);
    return esp_mqtt_client_publish(s_client, s_status_topic,
                                   body.c_str(), body.length(), 1, 1) >= 0;
}

bool mqtt_voice_publish_request(const char* payload) {
    if (!s_client || !s_connected || !payload) return false;
    return esp_mqtt_client_publish(s_client, s_request_topic,
                                   payload, strlen(payload), 1, 0) >= 0;
}

void mqtt_voice_set_response_callback(mqtt_voice_response_cb_t callback) {
    s_response_cb = callback;
}
