/*
 * DialogMachine ESP32-S3 Voice AI & IoT Edge Firmware (Arduino Framework)
 * Hardware: INMP441 I2S Mic + PCM5102A I2S DAC + ST7735_128x128
 */

#include <Arduino.h>
#include <WiFi.h>

#include "config.h"
#include "audio_manager.h"
#include "device_client.h"
#include "display_manager.h"

static unsigned long lastHeartbeatMs = 0;
static portMUX_TYPE audioTestButtonMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool audioTestButtonPressed = false;

void IRAM_ATTR onAudioTestButtonPress() {
  portENTER_CRITICAL_ISR(&audioTestButtonMux);
  audioTestButtonPressed = true;
  portEXIT_CRITICAL_ISR(&audioTestButtonMux);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n[BOOT] ESP32-S3 DevKit C1 firmware starting");
  pinMode(DM_PTT_BUTTON_PIN, INPUT_PULLUP);
  pinMode(DM_AUDIO_TEST_BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(
    digitalPinToInterrupt(DM_AUDIO_TEST_BUTTON_PIN),
    onAudioTestButtonPress,
    FALLING);
  Serial.printf("[BUTTON] Audio test armed on GPIO%d (active-low interrupt)\n",
    DM_AUDIO_TEST_BUTTON_PIN);
  pinMode(DM_STATUS_LED_PIN, OUTPUT);

  pinMode(IOT_PIN_RELAY_1, OUTPUT);

  initDisplay();
  showDisplayStatus("WIFI", WIFI_SSID);

  WiFi.mode(WIFI_STA);
  Serial.printf("[WiFi] MAC: %s\n", WiFi.macAddress().c_str());
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(400);
    Serial.print(".");
  }
  Serial.println("\n[WiFi] IP: " + WiFi.localIP().toString());
  Serial.printf("[PSRAM] Found=%s size=%u free=%u bytes\n",
    psramFound() ? "yes" : "no", ESP.getPsramSize(), ESP.getFreePsram());

  initI2SMic();
  initI2SDac();
  fetchRemoteDeviceConfig();
  sendHeartbeat();
  showDisplayStatus("READY", "Hold PTT or Serial");
}

void loop() {
  static int lastAudioTestButtonLevel = -1;
  int audioTestButtonLevel = digitalRead(DM_AUDIO_TEST_BUTTON_PIN);
  if (audioTestButtonLevel != lastAudioTestButtonLevel) {
    Serial.printf("[BUTTON] GPIO%d level=%s\n", DM_AUDIO_TEST_BUTTON_PIN,
      audioTestButtonLevel == LOW ? "LOW" : "HIGH");
    lastAudioTestButtonLevel = audioTestButtonLevel;
  }

  bool runAudioTest = false;
  portENTER_CRITICAL(&audioTestButtonMux);
  runAudioTest = audioTestButtonPressed;
  audioTestButtonPressed = false;
  portEXIT_CRITICAL(&audioTestButtonMux);

  if (runAudioTest) {
    #if DM_AUDIO_TEST_SINE_TONE
    Serial.printf("[DAC TEST] GPIO%d pressed\n", DM_AUDIO_TEST_BUTTON_PIN);
    playDacToneTest();
    #else
    Serial.printf("[LOOPBACK] GPIO%d pressed\n", DM_AUDIO_TEST_BUTTON_PIN);
    recordAndPlaybackTest();
    #endif
    portENTER_CRITICAL(&audioTestButtonMux);
    audioTestButtonPressed = false;
    portEXIT_CRITICAL(&audioTestButtonMux);
  }

  if (digitalRead(DM_PTT_BUTTON_PIN) == LOW) {
    recordAndSendVoiceTurn();
  }
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();
    if (cmd.startsWith("talk ")) {
      sendTextTurn(cmd.substring(5));
    } else if (cmd == "ping") {
      sendHeartbeat();
    }
  }
  if (millis() - lastHeartbeatMs > 30000) {
    lastHeartbeatMs = millis();
    sendHeartbeat();
    refreshCustomDisplay();
  }
  delay(20);
}
