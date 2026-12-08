/**
 * GrihaSetu Voice-Integration — Status LED
 *
 * API mirrors esp32_master_aws/hardware/led.h (init / set_state / update)
 * driving a single WS2812.
 */

#ifndef VOICE_LED_STATUS_H
#define VOICE_LED_STATUS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    VOICE_LED_OFF = 0,       // dark
    VOICE_LED_IDLE,          // slow breathing — provisioned, waiting
    VOICE_LED_AP_MODE,       // fast blink — provisioning AP active
    VOICE_LED_CONNECTING,    // medium blink — WiFi/MQTT connecting
    VOICE_LED_LISTENING,     // solid — capturing a command
    VOICE_LED_SUCCESS,       // green flash — command accepted
    VOICE_LED_ERROR,         // red blink — rejection/failure
    VOICE_LED_FACTORY_RESET  // rapid red/orange — reset armed
} voice_led_state_t;

void led_init(void);
void led_set_state(voice_led_state_t state);
void led_update(void);

#ifdef __cplusplus
}
#endif

#endif // VOICE_LED_STATUS_H
