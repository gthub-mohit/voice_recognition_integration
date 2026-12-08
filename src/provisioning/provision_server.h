/**
 * GrihaSetu Voice-Integration — Provisioning AP server
 *
 * Same API shape as esp32_master_aws/provisioning/provision_server.h.
 * The unprovisioned remote opens "GrihaSetu-Voice-XXXX" at 192.168.4.1 with
 * a captive-portal DNS and serves the NervOS app endpoints:
 *   GET  /status         — device identity + voice capabilities
 *   GET  /scan           — async WiFi scan (cached results)
 *   POST /provision      — WiFi slots + home credentials
 *   POST /factory-reset  — wipe NVS and reboot
 *
 * On successful provisioning the server writes provision state 1 and saves
 * the config; the state machine's PROVISION_AP_LISTEN polls the state (like
 * the master firmware) and tears the AP down itself.
 */

#ifndef VOICE_PROVISION_SERVER_H
#define VOICE_PROVISION_SERVER_H

#include "config/device_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the AP + DNS + web server. config must outlive the server. */
bool provision_server_start(voice_config_t* config);

/** Service DNS + HTTP clients; call from the loop while active. */
void provision_server_handle(void);

void provision_server_stop(void);
bool provision_server_is_active(void);

#ifdef __cplusplus
}
#endif

#endif // VOICE_PROVISION_SERVER_H
