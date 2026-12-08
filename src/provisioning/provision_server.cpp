/**
 * GrihaSetu Voice-Integration — Provisioning AP server (implementation)
 */

#include "provision_server.h"
#include "../config/nvs_config.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>

static const char* TAG = "provision";

static WebServer s_server(80);
static DNSServer s_dns;
static voice_config_t* s_config = nullptr;
static bool s_running = false;
static bool s_scan_started = false;

static void cors() {
    s_server.sendHeader("Access-Control-Allow-Origin", "*");
    s_server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    s_server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
    s_server.sendHeader("Access-Control-Allow-Private-Network", "true");
}

static void send_json(int code, DynamicJsonDocument& doc) {
    String body;
    serializeJson(doc, body);
    cors();
    s_server.send(code, "application/json", body);
}

static void handle_options() { cors(); s_server.send(204, "", ""); }

static void handle_status() {
    DynamicJsonDocument doc(1024);
    doc["status"]         = "provisioning";
    doc["device_id"]      = s_config ? s_config->device_id : "";
    doc["mac"]            = WiFi.macAddress();
    doc["ip"]             = WiFi.softAPIP().toString();
    doc["firmware"]       = FIRMWARE_VERSION;
    doc["device_type"]    = "voice_remote";
    doc["hw_family"]      = HW_FAMILY;
    doc["provision_state"] = config_get_provision_state();
    JsonObject caps = doc.createNestedObject("capabilities");
    caps["wake_word"]     = true;
    caps["touch_to_talk"] = true;
    caps["local_intents"] = true;
    caps["relay_channels"] = 0;
    doc.createNestedArray("channels");
    send_json(200, doc);
}

static void handle_scan() {
    int count = WiFi.scanComplete();
    if (count == WIFI_SCAN_RUNNING) {
        DynamicJsonDocument doc(128);
        doc["scanning"] = true;
        send_json(200, doc);
        return;
    }
    if (!s_scan_started || count == WIFI_SCAN_FAILED) {
        WiFi.scanNetworks(true, true);   // async, show hidden
        s_scan_started = true;
        DynamicJsonDocument doc(128);
        doc["scanning"] = true;
        send_json(200, doc);
        return;
    }

    DynamicJsonDocument doc(2048);
    JsonArray networks = doc.createNestedArray("networks");
    for (int i = 0; i < count; i++) {
        JsonObject network = networks.createNestedObject();
        network["ssid"]       = WiFi.SSID(i);
        network["rssi"]       = WiFi.RSSI(i);
        network["channel"]    = WiFi.channel(i);
        network["encryption"] = static_cast<int>(WiFi.encryptionType(i));
        network["bssid"]      = WiFi.BSSIDstr(i);
    }
    WiFi.scanDelete();
    s_scan_started = false;
    send_json(200, doc);
}

static const char* text_of(JsonVariant value, const char* fallback = "") {
    const char* v = value | fallback;
    return v;
}

static void handle_provision() {
    DynamicJsonDocument request(3072);
    DeserializationError error = deserializeJson(request, s_server.arg("plain"));
    if (error) {
        DynamicJsonDocument response(256);
        response["success"] = false;
        response["error"] = "Invalid JSON";
        send_json(400, response);
        return;
    }

    voice_config_t next = {};
    if (s_config) next = *s_config;

    strlcpy(next.wifi_ssid[0], text_of(request["wifi_ssid"]), sizeof(next.wifi_ssid[0]));
    strlcpy(next.wifi_password[0], text_of(request["wifi_password"]), sizeof(next.wifi_password[0]));
    for (int i = 1; i < MAX_WIFI_NETWORKS; i++) {
        char ssid_key[24], pass_key[28];
        snprintf(ssid_key, sizeof(ssid_key), "wifi_ssid_%d", i + 1);
        snprintf(pass_key, sizeof(pass_key), "wifi_password_%d", i + 1);
        strlcpy(next.wifi_ssid[i], text_of(request[ssid_key]), sizeof(next.wifi_ssid[i]));
        strlcpy(next.wifi_password[i], text_of(request[pass_key]), sizeof(next.wifi_password[i]));
    }
    strlcpy(next.home_id,       text_of(request["home_id"]),       sizeof(next.home_id));
    strlcpy(next.login_id,      text_of(request["login_id"]),      sizeof(next.login_id));
    strlcpy(next.auth_password, text_of(request["auth_password"]), sizeof(next.auth_password));
    strlcpy(next.auth_key,      text_of(request["auth_key"]),      sizeof(next.auth_key));
    strlcpy(next.device_label,
            text_of(request["device_label"], "Voice Remote"), sizeof(next.device_label));
    strlcpy(next.room,  text_of(request["room"],  "Home"),         sizeof(next.room));
    strlcpy(next.floor, text_of(request["floor"], "Ground Floor"), sizeof(next.floor));

    if (!next.wifi_ssid[0][0] || !next.home_id[0] || !next.login_id[0] ||
        !next.auth_password[0] || !next.auth_key[0]) {
        DynamicJsonDocument response(256);
        response["success"] = false;
        response["error"] = "WiFi and home credentials are required";
        send_json(400, response);
        return;
    }

    next.provision_state = PROVISION_STATE_WIFI_DONE;
    if (!config_set_provision_state(PROVISION_STATE_WIFI_DONE) || !config_save(&next)) {
        DynamicJsonDocument response(256);
        response["success"] = false;
        response["error"] = "Failed to save configuration";
        send_json(500, response);
        return;
    }
    if (s_config) *s_config = next;

    ESP_LOGI(TAG, "Provisioned: home=%s device=%s", next.home_id, next.device_id);

    DynamicJsonDocument response(256);
    response["success"] = true;
    response["device_id"] = next.device_id;
    response["provision_state"] = next.provision_state;
    send_json(200, response);
    // No restart here — the state machine sees the provision state and
    // tears the AP down itself (same handoff as the master firmware).
}

static void handle_factory_reset() {
    DynamicJsonDocument response(256);
    response["success"] = true;
    response["message"] = "Factory resetting";
    send_json(200, response);
    delay(100);
    config_clear();
    ESP.restart();
}

bool provision_server_start(voice_config_t* config) {
    if (s_running) return true;
    s_config = config;

    WiFi.mode(WIFI_AP_STA);
    char suffix[8] = {0};
    if (config && config->device_id[0]) {
        size_t len = strlen(config->device_id);
        strlcpy(suffix, config->device_id + (len > 4 ? len - 4 : 0), sizeof(suffix));
    }
    char ap_ssid[40];
    snprintf(ap_ssid, sizeof(ap_ssid), "GrihaSetu-Voice-%s", suffix);

    IPAddress ap_ip(192, 168, 4, 1);
    WiFi.softAPConfig(ap_ip, ap_ip, IPAddress(255, 255, 255, 0));
    if (!WiFi.softAP(ap_ssid)) return false;
    WiFi.setTxPower(WIFI_POWER_11dBm);
    s_dns.start(53, "*", WiFi.softAPIP());

    s_server.on("/", HTTP_GET, handle_status);
    s_server.on("/status", HTTP_GET, handle_status);
    s_server.on("/scan", HTTP_GET, handle_scan);
    s_server.on("/provision", HTTP_POST, handle_provision);
    s_server.on("/factory-reset", HTTP_POST, handle_factory_reset);
    s_server.on("/status", HTTP_OPTIONS, handle_options);
    s_server.on("/scan", HTTP_OPTIONS, handle_options);
    s_server.on("/provision", HTTP_OPTIONS, handle_options);
    s_server.on("/factory-reset", HTTP_OPTIONS, handle_options);
    s_server.onNotFound(handle_status);
    s_server.begin();

    s_running = true;
    ESP_LOGI(TAG, "AP '%s' at %s", ap_ssid, WiFi.softAPIP().toString().c_str());
    return true;
}

void provision_server_handle(void) {
    if (!s_running) return;
    s_dns.processNextRequest();
    s_server.handleClient();
}

void provision_server_stop(void) {
    if (!s_running) return;
    s_dns.stop();
    s_server.stop();
    WiFi.softAPdisconnect(true);
    s_running = false;
    s_scan_started = false;
}

bool provision_server_is_active(void) {
    return s_running;
}
