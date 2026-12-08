/**
 * GrihaSetu Voice-Integration — Status LED (implementation)
 */

#include "led_status.h"
#include "../config/device_config.h"

#include <Arduino.h>
#include <Adafruit_NeoPixel.h>

static Adafruit_NeoPixel s_pixel(1, LED_PIN, NEO_GRB + NEO_KHZ800);
static voice_led_state_t s_state = VOICE_LED_OFF;
static uint32_t s_changed = 0;
static uint32_t s_last_color = UINT32_MAX;

static void color(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t next = s_pixel.Color(r, g, b);
    if (next == s_last_color) return;
    s_last_color = next;
    s_pixel.setPixelColor(0, next);
    s_pixel.show();
}

void led_init(void) {
    s_pixel.begin();
    s_pixel.setBrightness(24);
    color(0, 0, 0);
}

void led_set_state(voice_led_state_t state) {
    if (s_state == state) return;
    s_state = state;
    s_changed = millis();
}

void led_update(void) {
    const uint32_t elapsed = millis() - s_changed;
    switch (s_state) {
        case VOICE_LED_OFF:
            color(0, 0, 0);
            break;
        case VOICE_LED_IDLE:   // dim teal breathing
            color(0, (millis() / 1000) % 2 ? 6 : 0, (millis() / 1000) % 2 ? 8 : 2);
            break;
        case VOICE_LED_AP_MODE:   // fast green blink
            color(0, (millis() / 180) % 2 ? 24 : 0, (millis() / 180) % 2 ? 18 : 0);
            break;
        case VOICE_LED_CONNECTING:   // medium blue blink
            color(0, 0, (millis() / 300) % 2 ? 20 : 2);
            break;
        case VOICE_LED_LISTENING:   // solid cyan
            color(0, 16, 24);
            break;
        case VOICE_LED_SUCCESS:   // green, fading out after 3.5 s
            elapsed < 3500 ? color(0, 24, 4) : color(0, 0, 0);
            break;
        case VOICE_LED_ERROR:   // red blink
            color((millis() / 120) % 2 ? 24 : 0, 0, 0);
            break;
        case VOICE_LED_FACTORY_RESET:   // rapid red/orange
            color((millis() / 70) % 2 ? 24 : 0, 4, 0);
            break;
    }
}
