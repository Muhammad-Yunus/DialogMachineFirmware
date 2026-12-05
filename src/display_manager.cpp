#include <Arduino.h>
#include <WiFi.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

#include "config.h"
#include "display_manager.h"

DisplayRuntimeState dmUiState = {
  "BOOT",
  "DialogMachine",
  DM_DEVICE_NAME,
  "Ready. Hold PTT to talk.",
  "",
  "--",
  "OFF",
  "00:00",
  10
};
SPIClass tftSPI(FSPI);
Adafruit_ST7735 tft(&tftSPI, TFT_CS, TFT_DC, TFT_RST);

void initDisplay() {
  Serial.printf("[LCD] Init start: ST7735 128x128, SPI bus=FSPI, SCK=%d MOSI=%d CS=%d DC=%d RST=%d BL=%d\n",
    TFT_SCLK, TFT_MOSI, TFT_CS, TFT_DC, TFT_RST, TFT_BL);

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);
  Serial.printf("[LCD] Backlight GPIO%d set HIGH\n", TFT_BL);

  Serial.println("[LCD] Starting SPI bus with explicit pins");
  tftSPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);
  Serial.println("[LCD] SPI.begin returned");

  Serial.println("[LCD] Calling ST7735 initR(INITR_144GREENTAB)");
  tft.initR(INITR_144GREENTAB); // 1.44" ST7735 128x128
  Serial.printf("[LCD] ST7735 initR returned; dimensions=%dx%d\n", tft.width(), tft.height());
  tft.setRotation(0);
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(false);
  Serial.println("[LCD] Initial black fill complete");
}

void refreshCustomDisplay() {
  static bool firstRenderLogged = false;
  dmUiState.wifiRssi = (WiFi.status() == WL_CONNECTED) ? (String(WiFi.RSSI()) + "dBm") : "--";
  unsigned long sec = millis() / 1000;
  char upBuf[12];
  snprintf(upBuf, sizeof(upBuf), "%02lu:%02lu", sec / 60, sec % 60);
  dmUiState.uptimeStr = String(upBuf);
  if (!firstRenderLogged) {
    Serial.printf("[LCD] First UI render: status=%s\n", dmUiState.status.c_str());
    firstRenderLogged = true;
  }
  dmRenderDisplayUI(tft, dmUiState);
}

void showDisplayStatus(const String& statusLabel, const String& bodyText) {
  dmUiState.status = dmNormalizeDisplayStatus(statusLabel);
  dmUiState.responseText = (dmUiState.status == "ERROR") ? bodyText : "";
  refreshCustomDisplay();
}
