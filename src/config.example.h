#pragma once

#define DM_FIRMWARE_VERSION "2.6.0"
#define DM_CHIP_MODEL "ESP32-S3"
#define DM_BOARD_ID "esp32-s3-devkitc-1"
#define DM_DEVICE_NAME "your-device-name"
#define DM_LANGUAGE "Indonesian"
#define DM_WAKE_WORD "No wake word"

#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

#define DM_BACKEND_URL "http://<YOUR_HOST_LAN_IP>:3000"
#define DM_DEVICE_JWT "PASTE_DEVICE_JWT_HERE"

#define I2S_MIC_BCLK 4
#define I2S_MIC_WS 5
#define I2S_MIC_SD 6
#define I2S_MIC_SAMPLE_RATE 16000

#define I2S_DAC_BCLK 15
#define I2S_DAC_LRCK 16
#define I2S_DAC_DOUT 17
#define I2S_DAC_SAMPLE_RATE 24000

#define DM_DISPLAY_MODEL_ST7735_128x128 1
#define TFT_MOSI 11
#define TFT_SCLK 12
#define TFT_CS 10
#define TFT_DC 9
#define TFT_RST 13
#define TFT_BL 21

#define DM_PTT_BUTTON_PIN 1
#define DM_AUDIO_TEST_BUTTON_PIN 2
#define DM_AUDIO_TEST_SINE_TONE 0
#define DM_STATUS_LED_PIN 48
#define IOT_PIN_RELAY_1 14
