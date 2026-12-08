#include <Arduino.h>
#include <ArduinoJson.h>
#include <unity.h>
#include "comms/validate_home.h"
#include "intent/command_parser.h"

void test_validate_home_realistic_response() {
  String token;
  token.reserve(720);
  for (int i = 0; i < 720; ++i) token += 't';
  DynamicJsonDocument body(2048);
  body["success"] = true;
  body["home_id"] = "home_test";
  body["device_type"] = "voice_remote";
  String deviceSecret;
  deviceSecret.reserve(64);
  for (int i = 0; i < 64; ++i) deviceSecret += 'd';
  body["device_secret"] = deviceSecret;
  body["firebase_token"] = token;
  String mqttPassword;
  mqttPassword.reserve(64);
  for (int i = 0; i < 64; ++i) mqttPassword += 'p';
  body["mqtt_password"] = mqttPassword;
  body["mqtt_broker_host"] = "example.iot.ap-south-1.amazonaws.com";
  String serialized;
  serializeJson(body, serialized);

  char password[129];
  char host[129];
  TEST_ASSERT_TRUE(validate_home_parse_response(serialized.c_str(),
                                                password, sizeof(password),
                                                host, sizeof(host)));
  TEST_ASSERT_EQUAL_STRING("example.iot.ap-south-1.amazonaws.com", host);
  TEST_ASSERT_EQUAL_UINT(64, strlen(password));
}

void test_validate_home_failure_response() {
  char password[129];
  char host[129];
  TEST_ASSERT_FALSE(validate_home_parse_response("{\"success\":false,\"error\":\"bad password\"}",
                                                 password, sizeof(password),
                                                 host, sizeof(host)));
}

void test_unknown_command_rejected() {
  voice_intent_t result = parser_from_text("turn on the moon");
  TEST_ASSERT_FALSE(result.matched);
}

void test_unspecific_target_rejected() {
  // No room, no ordinal — cannot resolve to anything.
  voice_intent_t result = parser_from_text("turn on light");
  TEST_ASSERT_FALSE(result.matched);
  TEST_ASSERT_EQUAL_STRING("target is not specific", result.error);
}

void test_no_action_rejected() {
  voice_intent_t result = parser_from_text("bedroom light");
  TEST_ASSERT_FALSE(result.matched);
  TEST_ASSERT_EQUAL_STRING("action not recognized", result.error);
}

void test_global_all_intent() {
  voice_intent_t result = parser_from_text("turn off everything");
  TEST_ASSERT_TRUE(result.matched);
  TEST_ASSERT_EQUAL_INT(VOICE_INTENT_ALL, result.kind);
  TEST_ASSERT_FALSE(result.state);
}

void setup() {
  UNITY_BEGIN();
  RUN_TEST(test_validate_home_realistic_response);
  RUN_TEST(test_validate_home_failure_response);
  RUN_TEST(test_unknown_command_rejected);
  RUN_TEST(test_unspecific_target_rejected);
  RUN_TEST(test_no_action_rejected);
  RUN_TEST(test_global_all_intent);
  UNITY_END();
}

void loop() {}
