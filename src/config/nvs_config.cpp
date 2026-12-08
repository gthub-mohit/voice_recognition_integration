/**
 * GrihaSetu Voice-Integration — Configuration Storage (NVS/Preferences)
 *
 * See nvs_config.h for the API contract. All keys live in the single
 * "voice_remote" namespace; per-slot WiFi credentials use indexed keys
 * (wifi_ssid_1 … wifi_ssid_5) exactly like the master's five slots.
 */

#include "nvs_config.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <string.h>

static const char* TAG = "nvs_config";

static Preferences s_prefs;
static bool s_ready = false;

static const char* NS = "voice_remote";

void config_storage_init(void) {
    s_ready = s_prefs.begin(NS, false);
    if (!s_ready) ESP_LOGE(TAG, "NVS open failed");
}

static void read_str(const char* key, char* out, size_t max) {
    out[0] = '\0';
    if (!s_ready) return;
    String v = s_prefs.getString(key, "");
    strlcpy(out, v.c_str(), max);
}

static void write_str(const char* key, const char* value) {
    if (!s_ready) return;
    s_prefs.putString(key, value ? value : "");
}

bool config_exists(void) {
    if (!s_ready) return false;
    return s_prefs.isKey("device_id") || s_prefs.isKey("home_id");
}

bool config_load(voice_config_t* c) {
    if (!c) return false;
    memset(c, 0, sizeof(*c));

    if (!s_ready) return false;

    read_str("device_id", c->device_id, sizeof(c->device_id));
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        char ssid[24], pass[24];
        snprintf(ssid, sizeof(ssid), "wifi_ssid_%d", i + 1);
        snprintf(pass, sizeof(pass), "wifi_pass_%d", i + 1);
        read_str(ssid, c->wifi_ssid[i], sizeof(c->wifi_ssid[i]));
        read_str(pass, c->wifi_password[i], sizeof(c->wifi_password[i]));
    }
    read_str("home_id",       c->home_id,       sizeof(c->home_id));
    read_str("login_id",      c->login_id,      sizeof(c->login_id));
    read_str("auth_password", c->auth_password, sizeof(c->auth_password));
    read_str("auth_key",      c->auth_key,      sizeof(c->auth_key));
    read_str("label",         c->device_label,  sizeof(c->device_label));
    read_str("room",          c->room,          sizeof(c->room));
    read_str("floor",         c->floor,         sizeof(c->floor));
    read_str("mqtt_pass",     c->mqtt_password,    sizeof(c->mqtt_password));
    read_str("mqtt_host",     c->mqtt_broker_host, sizeof(c->mqtt_broker_host));
    c->provision_state = s_prefs.getUChar("prov_state", PROVISION_STATE_NONE);

    return c->device_id[0] != '\0' || c->home_id[0] != '\0';
}

bool config_save(const voice_config_t* c) {
    if (!c || !s_ready) return false;

    write_str("device_id", c->device_id);
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        char ssid[24], pass[24];
        snprintf(ssid, sizeof(ssid), "wifi_ssid_%d", i + 1);
        snprintf(pass, sizeof(pass), "wifi_pass_%d", i + 1);
        write_str(ssid, c->wifi_ssid[i]);
        write_str(pass, c->wifi_password[i]);
    }
    write_str("home_id",       c->home_id);
    write_str("login_id",      c->login_id);
    write_str("auth_password", c->auth_password);
    write_str("auth_key",      c->auth_key);
    write_str("label",         c->device_label);
    write_str("room",          c->room);
    write_str("floor",         c->floor);
    write_str("mqtt_pass",     c->mqtt_password);
    write_str("mqtt_host",     c->mqtt_broker_host);
    s_prefs.putUChar("prov_state", c->provision_state);
    return true;
}

void config_clear(void) {
    if (s_ready) s_prefs.clear();
}

uint8_t config_get_provision_state(void) {
    if (!s_ready) return PROVISION_STATE_NONE;
    return s_prefs.getUChar("prov_state", PROVISION_STATE_NONE);
}

bool config_set_provision_state(uint8_t state) {
    if (!s_ready) return false;
    return s_prefs.putUChar("prov_state", state);
}

void config_save_mqtt_creds(const char* mqtt_password, const char* mqtt_broker_host) {
    if (!s_ready) {
        ESP_LOGE(TAG, "config_save_mqtt_creds: NVS not ready");
        return;
    }
    if (mqtt_password)     write_str("mqtt_pass", mqtt_password);
    if (mqtt_broker_host)  write_str("mqtt_host", mqtt_broker_host);
    ESP_LOGI(TAG, "MQTT creds saved: pw=%s host=%s",
             (mqtt_password && mqtt_password[0]) ? "YES" : "NO",
             mqtt_broker_host ? mqtt_broker_host : "(null)");
}

void config_load_mqtt_creds(char* mqtt_password_buf, size_t pw_max,
                            char* mqtt_broker_host_buf, size_t host_max) {
    if (mqtt_password_buf)    mqtt_password_buf[0]    = '\0';
    if (mqtt_broker_host_buf) mqtt_broker_host_buf[0] = '\0';
    if (!s_ready) return;

    if (mqtt_password_buf)    read_str("mqtt_pass", mqtt_password_buf,    pw_max);
    if (mqtt_broker_host_buf) read_str("mqtt_host", mqtt_broker_host_buf, host_max);

    // No creds yet means validateHome has not issued this device its own
    // mqtt_password; the state machine re-runs validation to get them.
    ESP_LOGI(TAG, "MQTT creds loaded: pw=%s host=%s",
             (mqtt_password_buf && mqtt_password_buf[0]) ? "YES" : "NO",
             mqtt_broker_host_buf ? mqtt_broker_host_buf : "(null)");
}

void config_ensure_device_id(voice_config_t* config) {
    if (!config || config->device_id[0] != '\0') return;

    uint8_t mac[6];
    WiFi.macAddress(mac);
    snprintf(config->device_id, sizeof(config->device_id), "vr%02X%02X%02X", mac[3], mac[4], mac[5]);
    write_str("device_id", config->device_id);
    ESP_LOGI(TAG, "Generated device id %s", config->device_id);
}
