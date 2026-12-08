/**
 * GrihaSetu Voice-Integration — State Machine (implementation)
 *
 * Ported from esp32_master_aws/logic/state_machine.cpp. The cloud path is
 * identical to the master firmware: provision (AP) → WiFi (5-slot sweep) →
 * NTP (re-armed, fallback epoch) → validateHome (30 s backoff, existing
 * creds kept on failure) → MQTT (latching init) → normal operation.
 *
 * SECURITY: mqtt_password never appears in a log line.
 */

#include "state_machine.h"
#include "config/nvs_config.h"
#include "comms/validate_home.h"
#include "comms/mqtt_comm.h"
#include "provisioning/provision_server.h"
#include "led/led_status.h"
#include "intent/device_registry.h"
#include <WiFi.h>
#include <esp_log.h>
#include <sys/time.h>
#include <time.h>

static const char* TAG = "STATE";

// NTP: IST is UTC+5:30. Anything below the threshold means SNTP has not
// answered yet — the epoch starts at 1970 until the first packet lands.
static const int      IST_OFFSET_SEC      = 19800;
static const time_t   NTP_VALID_EPOCH     = 1700000000L;
static const uint32_t NTP_SYNC_TIMEOUT_MS = 30000;
// Re-arm SNTP this often within the window (a single configTime() can be
// lost to one failed DNS lookup; re-issuing lets sync self-heal).
static const uint32_t NTP_REARM_INTERVAL_MS = 5000;
// Same fallback epoch as the master firmware: cert chains validate against
// time(nullptr), so a 1970 clock fails every TLS handshake with
// "not yet valid" until SNTP answers.
#define NTP_FALLBACK_EPOCH 1786500000UL

static voice_state_t g_state      = VOICE_STATE_BOOT;
static uint32_t      g_state_enter = 0;
static uint8_t       g_wifi_retries       = 0;
static uint8_t       g_wifi_network_index = 0;
static uint8_t       g_wifi_sweep_start   = 0;
static bool          g_ntp_started        = false;
static uint32_t      g_ntp_last_arm_ms    = 0;

// One-shot bring-up latches (elapsed==0 gating is unreliable once the loop
// has other work — make "first pass in this state" explicit, like the master).
static bool g_prov_ap_pending  = false;
static bool g_validate_pending = false;
static bool g_normal_pending   = false;

// Shared config — loaded once, used across all state transitions.
voice_config_t g_voice_config;

static const char* STATE_NAMES[] = {
    "BOOT", "READ_CONFIG", "PROV_AP", "PROV_AP_LISTEN",
    "WIFI_CONNECTING", "NTP_SYNC", "VALIDATE", "MQTT_CONNECTING",
    "NORMAL_OP", "OFFLINE", "ERROR"
};

static bool get_wifi_credentials(uint8_t index, const char** ssid, const char** pass) {
    if (index >= MAX_WIFI_NETWORKS) return false;
    *ssid = g_voice_config.wifi_ssid[index];
    *pass = g_voice_config.wifi_password[index];
    return strlen(*ssid) > 0;
}

// True when validateHome still has to run: provisioned but no MQTT
// credentials issued yet (prov == 1), or credentials were lost after a full
// provision (prov >= 2 with an empty mqtt_password).
static bool sm_needs_validation(void) {
    uint8_t prov = config_get_provision_state();
    if (prov == 1) return true;
    return prov >= 2 && g_voice_config.mqtt_password[0] == '\0';
}

static void enter_state(voice_state_t s) {
    if (g_state == s) return;
    ESP_LOGI(TAG, "%s -> %s", STATE_NAMES[g_state], STATE_NAMES[s]);
    g_state = s;
    g_state_enter = millis();
    if (s == VOICE_STATE_NTP_SYNC) {
        g_ntp_started = false;
        g_ntp_last_arm_ms = 0;
    }
    switch (s) {
        case VOICE_STATE_PROVISION_AP:
            g_prov_ap_pending = true;
            led_set_state(VOICE_LED_AP_MODE);
            break;
        case VOICE_STATE_PROVISION_AP_LISTEN:
            led_set_state(VOICE_LED_AP_MODE);
            break;
        case VOICE_STATE_WIFI_CONNECTING:
        case VOICE_STATE_MQTT_CONNECTING:
            led_set_state(VOICE_LED_CONNECTING);
            break;
        case VOICE_STATE_VALIDATE:
            g_validate_pending = true;
            led_set_state(VOICE_LED_CONNECTING);
            break;
        case VOICE_STATE_NORMAL_OPERATION:
            g_normal_pending = true;
            led_set_state(VOICE_LED_IDLE);
            break;
        case VOICE_STATE_OFFLINE_MODE:
            led_set_state(VOICE_LED_ERROR);
            break;
        default:
            break;
    }
}

void sm_init_voice(void) {
    g_state        = VOICE_STATE_BOOT;
    g_state_enter  = millis();
    g_wifi_retries = 0;
    ESP_LOGI(TAG, "State machine init");
}

void sm_run_voice(void) {
    uint32_t now     = millis();
    uint32_t elapsed = now - g_state_enter;

    switch (g_state) {
        // ── BOOT ─────────────────────────────────────────────────────
        case VOICE_STATE_BOOT:
            if (elapsed > 100) enter_state(VOICE_STATE_READ_CONFIG);
            break;

        // ── READ_CONFIG ───────────────────────────────────────────────
        case VOICE_STATE_READ_CONFIG:
            if (config_exists() && config_get_provision_state() >= 1) {
                enter_state(VOICE_STATE_WIFI_CONNECTING);
            } else {
                enter_state(VOICE_STATE_PROVISION_AP);
            }
            break;

        // ── PROVISION_AP ──────────────────────────────────────────────
        case VOICE_STATE_PROVISION_AP:
            if (g_prov_ap_pending) {
                g_prov_ap_pending = false;
                if (!provision_server_start(&g_voice_config)) {
                    ESP_LOGE(TAG, "Failed to start provisioning AP");
                    enter_state(VOICE_STATE_ERROR);
                    break;
                }
                enter_state(VOICE_STATE_PROVISION_AP_LISTEN);
            }
            break;

        // ── PROVISION_AP_LISTEN ───────────────────────────────────────
        case VOICE_STATE_PROVISION_AP_LISTEN:
            provision_server_handle();
            if (config_get_provision_state() >= 1) {
                provision_server_stop();
                WiFi.softAPdisconnect(true);
                delay(200);
                enter_state(VOICE_STATE_WIFI_CONNECTING);
            }
            if (elapsed > 600000) {
                ESP_LOGW(TAG, "Provisioning AP timeout — rebooting");
                ESP.restart();
            }
            break;

        // ── WIFI_CONNECTING ───────────────────────────────────────────
        case VOICE_STATE_WIFI_CONNECTING:
            if (g_wifi_retries == 0) {
                g_wifi_sweep_start = g_wifi_network_index;
                if (!config_load(&g_voice_config)) {
                    enter_state(VOICE_STATE_PROVISION_AP);
                    break;
                }
                const char* ssid = ""; const char* pass = "";
                if (!get_wifi_credentials(g_wifi_network_index, &ssid, &pass)) {
                    g_wifi_network_index = 0;
                    if (!get_wifi_credentials(0, &ssid, &pass)) {
                        enter_state(VOICE_STATE_PROVISION_AP);
                        break;
                    }
                }
                ESP_LOGI(TAG, "WiFi #%u: '%s'", g_wifi_network_index + 1, ssid);
                WiFi.persistent(false);
                WiFi.mode(WIFI_STA);
                WiFi.setSleep(true);
                WiFi.setAutoReconnect(true);
                WiFi.begin(ssid, pass);
                g_wifi_retries++;
            }

            if (WiFi.status() == WL_CONNECTED) {
                ESP_LOGI(TAG, "WiFi connected: %s", WiFi.localIP().toString().c_str());
                g_wifi_retries = 0;
                // NTP first: every path from here is TLS and chain validation
                // needs a wall clock.
                enter_state(VOICE_STATE_NTP_SYNC);
            } else if (elapsed > 10000UL) {
                // Try the next saved network — until the sweep wraps back
                // around to where it started (one pass over all networks).
                bool tried_next = false;
                for (int di = 1; di < MAX_WIFI_NETWORKS; di++) {
                    uint8_t ti = (g_wifi_network_index + di) % MAX_WIFI_NETWORKS;
                    if (ti == g_wifi_sweep_start) break;
                    const char* ns = ""; const char* np = "";
                    if (get_wifi_credentials(ti, &ns, &np)) {
                        g_wifi_network_index = ti;
                        g_wifi_retries = 0;
                        WiFi.disconnect();
                        delay(100);
                        WiFi.begin(ns, np);
                        g_state_enter = now;
                        tried_next = true;
                        break;
                    }
                }
                if (!tried_next) {
                    g_wifi_retries = 0;
                    enter_state(VOICE_STATE_OFFLINE_MODE);
                }
            }
            break;

        // ── NTP_SYNC ──────────────────────────────────────────────────
        case VOICE_STATE_NTP_SYNC:
            if (!g_ntp_started || (now - g_ntp_last_arm_ms) >= NTP_REARM_INTERVAL_MS) {
                configTime(IST_OFFSET_SEC, 0,
                           "pool.ntp.org", "time.google.com", "216.239.35.0");
                g_ntp_started     = true;
                g_ntp_last_arm_ms = now;
                break; // give SNTP a loop iteration before polling
            }

            {
                time_t now_t = time(nullptr);
                if (now_t <= NTP_VALID_EPOCH && elapsed > NTP_SYNC_TIMEOUT_MS) {
                    ESP_LOGW(TAG, "NTP sync timed out — using fallback epoch %lu",
                             (unsigned long)NTP_FALLBACK_EPOCH);
                    struct timeval tv = { (time_t)NTP_FALLBACK_EPOCH, 0 };
                    settimeofday(&tv, nullptr);
                    now_t = (time_t)NTP_FALLBACK_EPOCH;
                }
                if (now_t > NTP_VALID_EPOCH) {
                    ESP_LOGI(TAG, "clock ready: epoch %lu", (unsigned long)now_t);
                    if (!sm_needs_validation()) enter_state(VOICE_STATE_MQTT_CONNECTING);
                    else enter_state(VOICE_STATE_VALIDATE);
                }
            }
            break;

        // ── VALIDATE ──────────────────────────────────────────────────
        // validateHome verifies the home credentials, registers the remote
        // in device_registry + DynamoDB, and issues mqtt_password +
        // mqtt_broker_host (the v2 contract).
        case VOICE_STATE_VALIDATE:
            if (g_validate_pending || elapsed > 30000) {
                g_validate_pending = false;
                if (elapsed > 30000) g_state_enter = now;

                if (!config_load(&g_voice_config)) {
                    enter_state(VOICE_STATE_PROVISION_AP);
                    break;
                }

                bool ok = validate_home_run(&g_voice_config);
                if (ok) {
                    ESP_LOGI(TAG, "validated — proceeding to MQTT");
                    enter_state(VOICE_STATE_MQTT_CONNECTING);
                } else if (g_voice_config.mqtt_password[0] != '\0') {
                    // Re-registration failed but we already hold creds — keep
                    // using them instead of parking the remote.
                    ESP_LOGW(TAG, "validateHome failed — using existing creds");
                    enter_state(VOICE_STATE_MQTT_CONNECTING);
                } else {
                    // No creds yet — stay here and retry on the ~30 s backoff.
                    ESP_LOGW(TAG, "validateHome failed — no creds yet, retrying in ~30s");
                }
            }
            break;

        // ── MQTT_CONNECTING ───────────────────────────────────────────
        // mqtt_voice_init() latches internally, so calling it on every pass
        // until it succeeds is safe (same discipline as the master).
        case VOICE_STATE_MQTT_CONNECTING:
            if (g_voice_config.mqtt_broker_host[0] == '\0' ||
                g_voice_config.mqtt_password[0] == '\0') {
                ESP_LOGW(TAG, "MQTT creds missing, re-validating...");
                enter_state(VOICE_STATE_VALIDATE);
                break;
            }
            mqtt_voice_init(g_voice_config.mqtt_broker_host,
                            g_voice_config.device_id,
                            g_voice_config.mqtt_password);
            if (mqtt_voice_connected()) {
                enter_state(VOICE_STATE_NORMAL_OPERATION);
            } else if (elapsed > 60000) {
                if (WiFi.status() != WL_CONNECTED) {
                    enter_state(VOICE_STATE_OFFLINE_MODE);
                }
                g_state_enter = now;
            }
            break;

        // ── NORMAL_OPERATION ──────────────────────────────────────────
        case VOICE_STATE_NORMAL_OPERATION:
            if (g_normal_pending) {
                g_normal_pending = false;
            }
            if (WiFi.status() != WL_CONNECTED) {
                enter_state(VOICE_STATE_OFFLINE_MODE);
            }
            break;

        // ── OFFLINE_MODE ──────────────────────────────────────────────
        case VOICE_STATE_OFFLINE_MODE:
            if (WiFi.status() == WL_CONNECTED) {
                enter_state(VOICE_STATE_NTP_SYNC);
                break;
            }
            if (elapsed > 10000UL) {
                // Rotate to the next saved network and try again.
                WiFi.disconnect();
                const char* ns = ""; const char* np = "";
                bool found = false;
                for (int di = 1; di <= MAX_WIFI_NETWORKS; di++) {
                    uint8_t ti = (g_wifi_network_index + di) % MAX_WIFI_NETWORKS;
                    if (get_wifi_credentials(ti, &ns, &np)) {
                        g_wifi_network_index = ti;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    g_wifi_network_index = 0;
                    if (!get_wifi_credentials(0, &ns, &np)) {
                        // No saved networks at all — re-provision.
                        enter_state(VOICE_STATE_PROVISION_AP);
                        break;
                    }
                }
                WiFi.persistent(false);
                WiFi.mode(WIFI_STA);
                WiFi.setSleep(true);
                WiFi.setAutoReconnect(true);
                WiFi.begin(ns, np);
                g_wifi_retries = 0;
                enter_state(VOICE_STATE_WIFI_CONNECTING);
            }
            break;

        case VOICE_STATE_ERROR:
            break;
    }
}

voice_state_t sm_get_state_voice(void) { return g_state; }

const char* sm_get_state_name_voice(voice_state_t state) {
    if ((size_t)state < sizeof(STATE_NAMES) / sizeof(STATE_NAMES[0]))
        return STATE_NAMES[state];
    return "UNKNOWN";
}

void sm_enter_provision_voice(void) {
    provision_server_stop();
    enter_state(VOICE_STATE_PROVISION_AP);
}
