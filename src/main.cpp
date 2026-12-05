/*
 * DialogMachine ESP32-S3 Voice AI & IoT Edge Firmware (Arduino Framework)
 * Uses ESP32-HTTP-Client (HTTPClient + WiFiClientSecure) with Bearer JWT Auth
 * Hardware: INMP441 I2S Mic + PCM5102A I2S DAC + ST7735_128x128
 * Custom Display UI: Built-in Default
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <mbedtls/base64.h>
#include "config.h"
#include "ui_layout.h"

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

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
SPIClass tftSPI(FSPI);
Adafruit_ST7735 tft(&tftSPI, TFT_CS, TFT_DC, TFT_RST);

static const i2s_port_t I2S_MIC_PORT = I2S_NUM_0;
static const i2s_port_t I2S_DAC_PORT = I2S_NUM_1;
static unsigned long lastHeartbeatMs = 0;
static portMUX_TYPE audioTestButtonMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool audioTestButtonPressed = false;

void IRAM_ATTR onAudioTestButtonPress() {
  portENTER_CRITICAL_ISR(&audioTestButtonMux);
  audioTestButtonPressed = true;
  portEXIT_CRITICAL_ISR(&audioTestButtonMux);
}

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

void initI2SMic() {
  // INMP441 outputs 24-bit left-justified audio inside 32-bit I2S frames.
  i2s_config_t mic_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = I2S_MIC_SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 256,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };
  i2s_pin_config_t mic_pins = {
    .bck_io_num = I2S_MIC_BCLK,
    .ws_io_num = I2S_MIC_WS,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_MIC_SD
  };
  i2s_driver_install(I2S_MIC_PORT, &mic_cfg, 0, NULL);
  i2s_set_pin(I2S_MIC_PORT, &mic_pins);
  i2s_zero_dma_buffer(I2S_MIC_PORT);
}

void initI2SDac() {
  i2s_config_t dac_cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
    .sample_rate = I2S_DAC_SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 12,
    .dma_buf_len = 512,
    .use_apll = false,
    .tx_desc_auto_clear = true,
    .fixed_mclk = 0
  };
  i2s_pin_config_t dac_pins = {
    .bck_io_num = I2S_DAC_BCLK,
    .ws_io_num = I2S_DAC_LRCK,
    .data_out_num = I2S_DAC_DOUT,
    .data_in_num = I2S_PIN_NO_CHANGE
  };
  i2s_driver_install(I2S_DAC_PORT, &dac_cfg, 0, NULL);
  i2s_set_pin(I2S_DAC_PORT, &dac_pins);
  i2s_zero_dma_buffer(I2S_DAC_PORT);
}

void playWavToPcm5102a(const uint8_t* wavBytes, size_t wavLen, uint8_t attenuation = 1) {
  if (wavLen < 44 || memcmp(wavBytes, "RIFF", 4) != 0) {
    showDisplayStatus("ERROR", "Invalid WAV response");
    return;
  }
  if (attenuation == 0) attenuation = 1;

  uint16_t numChannels = 1;
  uint32_t sampleRate = I2S_DAC_SAMPLE_RATE;
  size_t pos = 12;
  const uint8_t* pcmStart = NULL;
  size_t pcmBytes = 0;

  while (pos + 8 <= wavLen) {
    uint32_t chunkSize = (uint32_t)wavBytes[pos + 4] |
                         ((uint32_t)wavBytes[pos + 5] << 8) |
                         ((uint32_t)wavBytes[pos + 6] << 16) |
                         ((uint32_t)wavBytes[pos + 7] << 24);
    if (memcmp(wavBytes + pos, "fmt ", 4) == 0 && pos + 24 <= wavLen) {
      numChannels = (uint16_t)wavBytes[pos + 10] | ((uint16_t)wavBytes[pos + 11] << 8);
      sampleRate = (uint32_t)wavBytes[pos + 12] |
                   ((uint32_t)wavBytes[pos + 13] << 8) |
                   ((uint32_t)wavBytes[pos + 14] << 16) |
                   ((uint32_t)wavBytes[pos + 15] << 24);
    } else if (memcmp(wavBytes + pos, "data", 4) == 0) {
      pcmStart = wavBytes + pos + 8;
      pcmBytes = min((size_t)chunkSize, wavLen - (pos + 8));
      break;
    }
    pos += 8 + chunkSize + (chunkSize & 1);
  }

  if (!pcmStart || pcmBytes < 2) {
    showDisplayStatus("ERROR", "Invalid audio response");
    return;
  }
  i2s_set_sample_rates(I2S_DAC_PORT, sampleRate);

  const int16_t* samples = (const int16_t*)pcmStart;
  size_t totalSamples = pcmBytes / sizeof(int16_t);
  int16_t stereoChunk[1024];
  size_t frameIdx = 0;
  size_t bytesWritten = 0;

  dmUiState.audioLevel = 72;

  size_t step = (numChannels == 2) ? 2 : 1;
  for (size_t i = 0; i + (step - 1) < totalSamples; i += step) {
    stereoChunk[frameIdx++] = samples[i] / attenuation;
    stereoChunk[frameIdx++] = (numChannels == 2)
      ? samples[i + 1] / attenuation
      : samples[i] / attenuation;
    if (frameIdx >= 1024) {
      i2s_write(I2S_DAC_PORT, stereoChunk, frameIdx * sizeof(int16_t), &bytesWritten, portMAX_DELAY);
      frameIdx = 0;
    }
  }
  if (frameIdx > 0) {
    i2s_write(I2S_DAC_PORT, stereoChunk, frameIdx * sizeof(int16_t), &bytesWritten, portMAX_DELAY);
  }
  i2s_zero_dma_buffer(I2S_DAC_PORT);
  dmUiState.status = "READY";
  dmUiState.audioLevel = 10;
  refreshCustomDisplay();
}

void buildWavHeader(uint8_t* hdr, uint32_t dataSize, uint32_t sampleRate) {
  uint32_t fileSize = dataSize + 36;
  uint32_t byteRate = sampleRate * 2;
  memcpy(hdr, "RIFF", 4);
  memcpy(hdr + 4, &fileSize, 4);
  memcpy(hdr + 8, "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  uint32_t subchunk1 = 16; uint16_t audioFmt = 1; uint16_t channels = 1;
  uint16_t blockAlign = 2; uint16_t bits = 16;
  memcpy(hdr + 16, &subchunk1, 4);
  memcpy(hdr + 20, &audioFmt, 2);
  memcpy(hdr + 22, &channels, 2);
  memcpy(hdr + 24, &sampleRate, 4);
  memcpy(hdr + 28, &byteRate, 4);
  memcpy(hdr + 32, &blockAlign, 2);
  memcpy(hdr + 34, &bits, 2);
  memcpy(hdr + 36, "data", 4);
  memcpy(hdr + 40, &dataSize, 4);
}

bool readHttpResponseToBuffer(HTTPClient& http, char** responseBufferOut, size_t* responseLengthOut) {
  int contentLength = http.getSize();
  if (contentLength < 0) {
    Serial.println("[HTTP] Cannot buffer response with unknown content length");
    return false;
  }

  size_t responseCapacity = (size_t)contentLength + 1;
  char* responseBuffer = NULL;
  if (psramFound()) {
    responseBuffer = (char*)heap_caps_malloc(
      responseCapacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (!responseBuffer &&
      responseCapacity <= heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) {
    responseBuffer = (char*)heap_caps_malloc(responseCapacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if (!responseBuffer) {
    Serial.printf("[HTTP] Response buffer alloc failed: requested=%u freePSRAM=%u largestPSRAM=%u largestInternal=%u\n",
      (unsigned)responseCapacity, ESP.getFreePsram(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    return false;
  }

  size_t bytesRead = http.getStreamPtr()->readBytes(responseBuffer, (size_t)contentLength);
  if (bytesRead != (size_t)contentLength) {
    Serial.printf("[HTTP] Response read incomplete: expected=%u actual=%u\n",
      (unsigned)contentLength, (unsigned)bytesRead);
    free(responseBuffer);
    return false;
  }
  responseBuffer[bytesRead] = '\0';
  *responseBufferOut = responseBuffer;
  *responseLengthOut = bytesRead;
  Serial.printf("[HTTP] Response buffered=%u bytes; freePSRAM=%u\n",
    (unsigned)bytesRead, ESP.getFreePsram());
  return true;
}

bool sendAuthorizedHttpRequest(
  const String& method,
  const String& path,
  const String* stringBody,
  uint8_t* bufferBody,
  size_t bufferBodyLength,
  bool ownsBufferBody,
  String& responseOut,
  char** responseBufferOut = NULL,
  size_t* responseBufferLengthOut = NULL) {
  if (responseBufferOut) *responseBufferOut = NULL;
  if (responseBufferLengthOut) *responseBufferLengthOut = 0;

  String url = String(DM_BACKEND_URL) + path;
  HTTPClient http;
  WiFiClient plainClient;
  WiFiClientSecure tlsClient;

  bool begun = false;
  if (url.startsWith("https://")) {
    tlsClient.setInsecure();
    begun = http.begin(tlsClient, url);
  } else {
    begun = http.begin(plainClient, url);
  }
  if (!begun) {
    Serial.printf("[HTTP] Begin failed: %s %s\n", method.c_str(), path.c_str());
    if (ownsBufferBody) free(bufferBody);
    return false;
  }

  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", String("Bearer ") + DM_DEVICE_JWT);
  // HTTPClient::setTimeout takes uint16_t, so values above 65535 ms wrap.
  const uint16_t requestTimeoutMs =
    path == "/api/device/voice-turn" ? 65000 : 30000;
  http.setTimeout(requestTimeoutMs);
  const char* responseHeaderKeys[] = {"Content-Type", "Transfer-Encoding"};
  http.collectHeaders(responseHeaderKeys, 2);

  int statusCode;
  unsigned long requestStartedMs = millis();
  if (method == "GET") {
    statusCode = http.GET();
  } else {
    size_t bodyLength = stringBody ? stringBody->length() : bufferBodyLength;
    Serial.printf("[HTTP] %s %s body=%u bytes timeout=%lu ms\n",
      method.c_str(), path.c_str(), (unsigned)bodyLength,
      (unsigned long)requestTimeoutMs);
    statusCode = stringBody
      ? http.POST(*stringBody)
      : http.POST(bufferBody, bufferBodyLength);
    if (ownsBufferBody) free(bufferBody);
  }
  bool responseReadOk = true;
  if (statusCode > 0) {
    Serial.printf("[HTTP] Response headers: status=%d content-length=%d type=%s transfer=%s freeHeap=%u largestBlock=%u\n",
      statusCode, http.getSize(), http.header("Content-Type").c_str(),
      http.header("Transfer-Encoding").c_str(), ESP.getFreeHeap(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (responseBufferOut && responseBufferLengthOut) {
      responseReadOk = readHttpResponseToBuffer(
        http, responseBufferOut, responseBufferLengthOut);
      Serial.printf("[HTTP] %s %s returned %d; response=%u bytes elapsed=%lu ms\n",
        method.c_str(), path.c_str(), statusCode,
        (unsigned)*responseBufferLengthOut,
        (unsigned long)(millis() - requestStartedMs));
    } else {
      responseOut = http.getString();
      Serial.printf("[HTTP] %s %s returned %d; response=%u bytes elapsed=%lu ms\n",
        method.c_str(), path.c_str(), statusCode, (unsigned)responseOut.length(),
        (unsigned long)(millis() - requestStartedMs));
    }
    if (statusCode < 200 || statusCode >= 300) {
      const char* errorBody = responseOut.c_str();
      size_t errorBodyLength = responseOut.length();
      if (responseBufferOut && responseBufferLengthOut && *responseBufferOut) {
        errorBody = *responseBufferOut;
        errorBodyLength = *responseBufferLengthOut;
      }
      size_t previewLength = errorBodyLength < 300 ? errorBodyLength : 300;
      Serial.printf("[HTTP] %s %s returned %d; error body preview=%.*s%s\n",
        method.c_str(), path.c_str(), statusCode, (int)previewLength, errorBody,
        previewLength < errorBodyLength ? "..." : "");
    }
  } else {
    Serial.printf("[HTTP] %s %s transport error %d after %lu ms: %s\n",
      method.c_str(), path.c_str(), statusCode,
      (unsigned long)(millis() - requestStartedMs),
      http.errorToString(statusCode).c_str());
  }
  http.end();
  return statusCode >= 200 && statusCode < 300 && responseReadOk;
}

bool sendAuthorizedHttp(const String& method, const String& path, const String& jsonBody, String& responseOut) {
  return sendAuthorizedHttpRequest(
    method, path, &jsonBody, NULL, 0, false, responseOut);
}

bool sendAuthorizedHttpOwned(
  const String& method,
  const String& path,
  uint8_t* jsonBody,
  size_t jsonBodyLength,
  String& responseOut) {
  return sendAuthorizedHttpRequest(
    method, path, NULL, jsonBody, jsonBodyLength, true, responseOut);
}

bool sendAuthorizedHttpToBuffer(
  const String& method,
  const String& path,
  const String& jsonBody,
  char** responseBufferOut,
  size_t* responseBufferLengthOut) {
  String unusedResponse;
  return sendAuthorizedHttpRequest(
    method, path, &jsonBody, NULL, 0, false, unusedResponse,
    responseBufferOut, responseBufferLengthOut);
}

bool sendAuthorizedHttpOwnedToBuffer(
  const String& method,
  const String& path,
  uint8_t* jsonBody,
  size_t jsonBodyLength,
  char** responseBufferOut,
  size_t* responseBufferLengthOut) {
  String unusedResponse;
  return sendAuthorizedHttpRequest(
    method, path, NULL, jsonBody, jsonBodyLength, true, unusedResponse,
    responseBufferOut, responseBufferLengthOut);
}

void applyIotCommands(JsonArray commands) {
  for (JsonObject cmd : commands) {
    String pinName = cmd["name"] | "";
    int gpio = cmd["gpio"] | -1;
    int val = cmd["value"] | 0;
    if (gpio != IOT_PIN_RELAY_1) {
      Serial.printf("[IoT] Ignored command for unconfigured GPIO %d\n", gpio);
      continue;
    }
    pinMode(gpio, OUTPUT);
    digitalWrite(gpio, val > 0 ? HIGH : LOW);
    if (pinName == "relay_1" || gpio == IOT_PIN_RELAY_1) {
      dmUiState.iotRelay1 = (val > 0) ? "ON" : "OFF";
    }
    Serial.printf("[IoT] GPIO %d -> %d\n", gpio, val);
  }
}

void applyIotStateObject(JsonObject stateObj) {
  for (JsonPair kv : stateObj) {
    JsonObject entry = kv.value().as<JsonObject>();
    int gpio = entry["gpio"] | -1;
    int val = entry["value"] | 0;
    if (gpio != IOT_PIN_RELAY_1) {
      Serial.printf("[IoT] Ignored state for unconfigured GPIO %d\n", gpio);
      continue;
    }
    pinMode(gpio, OUTPUT);
    digitalWrite(gpio, val > 0 ? HIGH : LOW);
    if (String(kv.key().c_str()) == "relay_1" || gpio == IOT_PIN_RELAY_1) {
      dmUiState.iotRelay1 = (val > 0) ? "ON" : "OFF";
    }
  }
}

void fetchRemoteDeviceConfig() {
  String resp;
  if (sendAuthorizedHttp("GET", "/api/device/config", "", resp)) {
    JsonDocument doc;
    if (deserializeJson(doc, resp) == DeserializationError::Ok) {
      String agentName = doc["agent"]["name"] | "Unbound";
      dmUiState.agentName = agentName;
      Serial.println("[Config] Synced agent: " + agentName);
      showDisplayStatus("READY", "Linked: " + agentName);
    }
  }
}

void sendHeartbeat() {
  JsonDocument doc;
  doc["firmwareVersion"] = DM_FIRMWARE_VERSION;
  doc["rssi"] = WiFi.RSSI();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["psramFree"] = ESP.getFreePsram();
  String payload, resp;
  serializeJson(doc, payload);
  if (sendAuthorizedHttp("POST", "/api/device/heartbeat", payload, resp)) {
    JsonDocument rdoc;
    if (deserializeJson(rdoc, resp) == DeserializationError::Ok && rdoc["iotState"].is<JsonObject>()) {
      applyIotStateObject(rdoc["iotState"].as<JsonObject>());
    }
    Serial.println("[Heartbeat] OK");
  }
}

bool findJsonStringField(
  char* json,
  size_t jsonLength,
  const char* fieldName,
  char** valueOut,
  size_t* valueLengthOut) {
  const size_t fieldNameLength = strlen(fieldName);
  char* jsonEnd = json + jsonLength;
  char* searchFrom = json;

  while (searchFrom < jsonEnd) {
    char* keyStart = strchr(searchFrom, '"');
    if (!keyStart || keyStart >= jsonEnd) return false;
    if (keyStart > json && keyStart[-1] == '\\') {
      searchFrom = keyStart + 1;
      continue;
    }
    if ((size_t)(jsonEnd - keyStart) <= fieldNameLength + 1 ||
        strncmp(keyStart + 1, fieldName, fieldNameLength) != 0 ||
        keyStart[fieldNameLength + 1] != '"') {
      searchFrom = keyStart + 1;
      continue;
    }

    char* valueStart = keyStart + fieldNameLength + 2;
    while (valueStart < jsonEnd &&
           (*valueStart == ' ' || *valueStart == '\t' ||
            *valueStart == '\r' || *valueStart == '\n')) {
      valueStart++;
    }
    if (valueStart == jsonEnd || *valueStart++ != ':') {
      searchFrom = keyStart + 1;
      continue;
    }
    while (valueStart < jsonEnd &&
           (*valueStart == ' ' || *valueStart == '\t' ||
            *valueStart == '\r' || *valueStart == '\n')) {
      valueStart++;
    }
    if (valueStart == jsonEnd || *valueStart++ != '"') {
      searchFrom = keyStart + 1;
      continue;
    }

    char* valueEnd = valueStart;
    while (valueEnd < jsonEnd && *valueEnd != '"') {
      if (*valueEnd == '\\') return false;
      valueEnd++;
    }
    if (valueEnd == jsonEnd) return false;

    *valueEnd = '\0';
    *valueOut = valueStart;
    *valueLengthOut = (size_t)(valueEnd - valueStart);
    return true;
  }
  return false;
}

int dmBase64Value(unsigned char value) {
  if (value >= 'A' && value <= 'Z') return value - 'A';
  if (value >= 'a' && value <= 'z') return value - 'a' + 26;
  if (value >= '0' && value <= '9') return value - '0' + 52;
  if (value == '+') return 62;
  if (value == '/') return 63;
  return -1;
}

bool decodeBase64InPlace(char* buffer, size_t inputLength, size_t capacity, size_t* outputLength) {
  if (!buffer || !outputLength || inputLength % 4 != 0 || inputLength > capacity) {
    return false;
  }

  size_t readIndex = 0;
  size_t writeIndex = 0;
  while (readIndex < inputLength) {
    unsigned char c0 = (unsigned char)buffer[readIndex++];
    unsigned char c1 = (unsigned char)buffer[readIndex++];
    unsigned char c2 = (unsigned char)buffer[readIndex++];
    unsigned char c3 = (unsigned char)buffer[readIndex++];
    bool isFinalBlock = readIndex == inputLength;
    int v0 = dmBase64Value(c0);
    int v1 = dmBase64Value(c1);
    if (v0 < 0 || v1 < 0) return false;

    buffer[writeIndex++] = (char)((v0 << 2) | (v1 >> 4));
    if (c2 == '=') {
      if (!isFinalBlock || c3 != '=') return false;
      continue;
    }

    int v2 = dmBase64Value(c2);
    if (v2 < 0) return false;
    buffer[writeIndex++] = (char)((v1 << 4) | (v2 >> 2));
    if (c3 == '=') {
      if (!isFinalBlock) return false;
      continue;
    }

    int v3 = dmBase64Value(c3);
    if (v3 < 0) return false;
    buffer[writeIndex++] = (char)((v2 << 6) | v3);
  }

  *outputLength = writeIndex;
  return true;
}

void handleVoiceTurnResponse(char* respJson, size_t respJsonLength) {
  JsonDocument filter;
  filter["transcript"] = true;
  filter["iotCommands"] = true;

  JsonDocument respDoc;
  DeserializationError parseError = deserializeJson(
    respDoc, respJson, respJsonLength, DeserializationOption::Filter(filter));
  if (parseError != DeserializationError::Ok) {
    Serial.printf("[AUDIO] voice-turn response JSON parse failed: %s; body=%u bytes freeHeap=%u freePSRAM=%u\n",
      parseError.c_str(), (unsigned)respJsonLength,
      ESP.getFreeHeap(), ESP.getFreePsram());
    showDisplayStatus("ERROR", "Invalid JSON");
    return;
  }

  String transcript = respDoc["transcript"] | "";
  if (transcript.length() > 0) {
    dmUiState.userTranscript = transcript;
  }

  if (respDoc["iotCommands"].is<JsonArray>()) {
    applyIotCommands(respDoc["iotCommands"].as<JsonArray>());
  }

  dmUiState.status = "READY";
  dmUiState.responseText = "";
  refreshCustomDisplay();

  char* wavB64 = NULL;
  size_t wavStrLen = 0;
  if (findJsonStringField(respJson, respJsonLength, "wavBase64", &wavB64, &wavStrLen) &&
      wavStrLen > 0) {
    Serial.printf("[AUDIO] TTS Base64 found=%u bytes\n", (unsigned)wavStrLen);
    size_t decodedLength = 0;
    if (decodeBase64InPlace(wavB64, wavStrLen, wavStrLen, &decodedLength)) {
      Serial.printf("[AUDIO] TTS decoded in-place=%u bytes freePSRAM=%u\n",
        (unsigned)decodedLength, ESP.getFreePsram());
      playWavToPcm5102a((const uint8_t*)wavB64, decodedLength, 2);
    } else {
      Serial.println("[AUDIO] TTS Base64 in-place decode failed");
      showDisplayStatus("ERROR", "TTS audio decode failed");
    }
  } else {
    Serial.println("[AUDIO] No wavBase64 field in voice-turn response");
    showDisplayStatus("ERROR", "No audio response");
  }
}

void sendTextTurn(const String& text) {
  dmUiState.userTranscript = text;
  showDisplayStatus("THINKING", text);
  JsonDocument reqDoc;
  reqDoc["text"] = text;
  String reqJson;
  serializeJson(reqDoc, reqJson);
  char* respJson = NULL;
  size_t respJsonLength = 0;
  if (!sendAuthorizedHttpToBuffer(
        "POST", "/api/device/voice-turn", reqJson, &respJson, &respJsonLength)) {
    free(respJson);
    showDisplayStatus("NET ERR", "Backend unreachable");
    return;
  }
  handleVoiceTurnResponse(respJson, respJsonLength);
  free(respJson);
}

void recordAndSendVoiceTurn() {
  dmUiState.audioLevel = 45;
  showDisplayStatus("LISTENING", "Speak into INMP441...");
  digitalWrite(DM_STATUS_LED_PIN, HIGH);

  const uint32_t maxSamples = I2S_MIC_SAMPLE_RATE * 3;
  size_t pcm16Bytes = maxSamples * sizeof(int16_t);
  uint32_t audioCaps = psramFound()
    ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
    : MALLOC_CAP_8BIT;
  uint8_t* wavBuf = (uint8_t*)heap_caps_malloc(44 + pcm16Bytes, audioCaps);
  if (!wavBuf) {
    Serial.printf("[AUDIO] WAV buffer alloc failed: requested=%u freeHeap=%u largestBlock=%u\n",
      (unsigned)(44 + pcm16Bytes), ESP.getFreeHeap(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    digitalWrite(DM_STATUS_LED_PIN, LOW);
    showDisplayStatus("MEM ERR", "WAV buffer alloc failed");
    return;
  }

  int32_t raw32[256];
  int16_t* pcmOut = (int16_t*)(wavBuf + 44);
  size_t sampleIndex = 0;
  long maxAudioPeak = 0;

  while (digitalRead(DM_PTT_BUTTON_PIN) == LOW && sampleIndex < maxSamples) {
    size_t bytesRead = 0;
    size_t maxToRead = min((size_t)256, maxSamples - sampleIndex) * sizeof(int32_t);
    i2s_read(I2S_MIC_PORT, raw32, maxToRead, &bytesRead, 100 / portTICK_PERIOD_MS);
    size_t frames = bytesRead / sizeof(int32_t);
    for (size_t i = 0; i < frames && sampleIndex < maxSamples; i++) {
      int32_t scaled = raw32[i] >> 16;
      if (scaled > 32767) scaled = 32767;
      if (scaled < -32768) scaled = -32768;
      pcmOut[sampleIndex++] = (int16_t)scaled;
      long av = abs(scaled);
      if (av > maxAudioPeak) maxAudioPeak = av;
    }
  }
  digitalWrite(DM_STATUS_LED_PIN, LOW);
  dmUiState.audioLevel = 15;

  size_t recorded = sampleIndex * sizeof(int16_t);
  Serial.printf("[AUDIO] Captured samples=%u peak=%ld\n",
    (unsigned)sampleIndex, maxAudioPeak);
  if (recorded < 4800) {
    free(wavBuf);
    showDisplayStatus("READY", "Hold PTT to talk");
    return;
  }

  size_t totalWav = 44 + recorded;
  uint8_t* compactWavBuf = (uint8_t*)heap_caps_realloc(wavBuf, totalWav, audioCaps);
  if (compactWavBuf) {
    wavBuf = compactWavBuf;
  } else {
    Serial.printf("[AUDIO] Buffer shrink failed: target=%u freeHeap=%u\n",
      (unsigned)totalWav, ESP.getFreeHeap());
  }
  buildWavHeader(wavBuf, recorded, I2S_MIC_SAMPLE_RATE);
  uint32_t wavRate = 0;
  uint16_t wavChannels = 0, wavBits = 0;
  memcpy(&wavRate, wavBuf + 24, sizeof(wavRate));
  memcpy(&wavChannels, wavBuf + 22, sizeof(wavChannels));
  memcpy(&wavBits, wavBuf + 34, sizeof(wavBits));
  Serial.printf("[AUDIO] WAV check: %.4s / %.4s / %.4s, %u Hz, %u ch, %u-bit\n",
    (const char*)wavBuf, (const char*)(wavBuf + 12), (const char*)(wavBuf + 36),
    (unsigned)wavRate, wavChannels, wavBits);

  static const char jsonPrefix[] = "{\"audioBase64\":\"";
  static const char jsonSuffix[] = "\",\"mimeType\":\"audio/wav\"}";
  const size_t jsonPrefixLength = sizeof(jsonPrefix) - 1;
  const size_t jsonSuffixLength = sizeof(jsonSuffix) - 1;
  const size_t expectedBase64Length = ((totalWav + 2) / 3) * 4;
  const size_t base64Capacity = expectedBase64Length + 8;
  const size_t jsonCapacity = jsonPrefixLength + base64Capacity + jsonSuffixLength + 1;
  Serial.printf("[AUDIO] Recorded=%u WAV bytes; Base64 buffer=%u; freeHeap=%u largestBlock=%u\n",
    (unsigned)recorded, (unsigned)base64Capacity, ESP.getFreeHeap(),
    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  uint8_t* jsonBuf = (uint8_t*)heap_caps_malloc(jsonCapacity, audioCaps);
  if (!jsonBuf && audioCaps != MALLOC_CAP_8BIT) {
    jsonBuf = (uint8_t*)heap_caps_malloc(jsonCapacity, MALLOC_CAP_8BIT);
  }
  if (!jsonBuf) {
    Serial.printf("[AUDIO] Base64 alloc failed: requested=%u freeHeap=%u largestBlock=%u\n",
      (unsigned)jsonCapacity, ESP.getFreeHeap(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    free(wavBuf);
    showDisplayStatus("MEM ERR", "Base64 alloc failed");
    return;
  }
  size_t base64Length = 0;
  int encodeResult = mbedtls_base64_encode(
    jsonBuf + jsonPrefixLength, base64Capacity,
    &base64Length, wavBuf, totalWav);
  if (encodeResult != 0 || base64Length != expectedBase64Length) {
    Serial.printf("[AUDIO] Base64 encode failed: code=%d output=%u capacity=%u\n",
      encodeResult, (unsigned)base64Length, (unsigned)base64Capacity);
    free(wavBuf);
    free(jsonBuf);
    showDisplayStatus("AUDIO ERR", "Base64 encode failed");
    return;
  }
  Serial.printf("[AUDIO] Base64 encoded=%u bytes\n", (unsigned)base64Length);
  memcpy(jsonBuf, jsonPrefix, jsonPrefixLength);
  size_t jsonBodyLength = jsonPrefixLength + base64Length + jsonSuffixLength;
  memcpy(jsonBuf + jsonPrefixLength + base64Length, jsonSuffix, jsonSuffixLength);
  jsonBuf[jsonBodyLength] = '\0';
  free(wavBuf);

  if (jsonBodyLength != jsonPrefixLength + expectedBase64Length + jsonSuffixLength ||
      memcmp(jsonBuf, jsonPrefix, jsonPrefixLength) != 0 ||
      memcmp(jsonBuf + jsonPrefixLength + base64Length, jsonSuffix, jsonSuffixLength) != 0) {
    Serial.printf("[AUDIO] JSON payload validation failed: body=%u base64=%u\n",
      (unsigned)jsonBodyLength, (unsigned)base64Length);
    free(jsonBuf);
    showDisplayStatus("AUDIO ERR", "JSON validation failed");
    return;
  }
  Serial.printf("[AUDIO] JSON payload validated=%u bytes; base64=%u bytes\n",
    (unsigned)jsonBodyLength, (unsigned)base64Length);

  showDisplayStatus("THINKING", "AI STT -> LLM -> TTS");
  char* respJson = NULL;
  size_t respJsonLength = 0;
  if (!sendAuthorizedHttpOwnedToBuffer(
        "POST", "/api/device/voice-turn", jsonBuf, jsonBodyLength,
        &respJson, &respJsonLength)) {
    free(respJson);
    showDisplayStatus("NET ERR", "Backend unreachable");
    return;
  }
  handleVoiceTurnResponse(respJson, respJsonLength);
  free(respJson);
}

void recordAndPlaybackTest() {
  const uint32_t testSamples = I2S_MIC_SAMPLE_RATE * 3;
  const size_t wavCapacity = 44 + testSamples * sizeof(int16_t);
  uint8_t* wavBuf = (uint8_t*)heap_caps_malloc(wavCapacity, MALLOC_CAP_8BIT);
  if (!wavBuf) {
    Serial.printf("[LOOPBACK] Buffer alloc failed: requested=%u freeHeap=%u largestBlock=%u\n",
      (unsigned)wavCapacity, ESP.getFreeHeap(),
      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    showDisplayStatus("MEM ERR", "Loopback buffer failed");
    return;
  }

  Serial.println("[LOOPBACK] Recording microphone for 3 seconds");
  showDisplayStatus("TEST REC", "Recording 3 seconds");
  digitalWrite(DM_STATUS_LED_PIN, HIGH);
  int32_t raw32[256];
  int16_t* pcmOut = (int16_t*)(wavBuf + 44);
  size_t sampleIndex = 0;
  long maxInputPeak = 0;
  long maxPlaybackPeak = 0;
  int32_t minRawSample = INT32_MAX;
  int32_t maxRawSample = INT32_MIN;

  while (sampleIndex < testSamples) {
    size_t bytesRead = 0;
    size_t maxToRead = min((size_t)256, (size_t)testSamples - sampleIndex) * sizeof(int32_t);
    esp_err_t result = i2s_read(
      I2S_MIC_PORT, raw32, maxToRead, &bytesRead, 100 / portTICK_PERIOD_MS);
    if (result != ESP_OK) {
      Serial.printf("[LOOPBACK] I2S read failed: %s\n", esp_err_to_name(result));
      break;
    }

    size_t frames = bytesRead / sizeof(int32_t);
    for (size_t i = 0; i < frames && sampleIndex < testSamples; i++) {
      if (raw32[i] < minRawSample) minRawSample = raw32[i];
      if (raw32[i] > maxRawSample) maxRawSample = raw32[i];
      int32_t sample = raw32[i] >> 16;
      long peak = abs(sample);
      if (peak > maxInputPeak) maxInputPeak = peak;
      int32_t playbackSample = sample * 4;
      if (playbackSample > INT16_MAX) playbackSample = INT16_MAX;
      if (playbackSample < INT16_MIN) playbackSample = INT16_MIN;
      long playbackPeak = abs(playbackSample);
      if (playbackPeak > maxPlaybackPeak) maxPlaybackPeak = playbackPeak;
      pcmOut[sampleIndex++] = (int16_t)playbackSample;
    }
  }

  digitalWrite(DM_STATUS_LED_PIN, LOW);
  size_t recorded = sampleIndex * sizeof(int16_t);
  Serial.printf("[LOOPBACK] Captured %u/%u samples; raw range=%ld..%ld; input peak=%ld; playback peak=%ld\n",
    (unsigned)sampleIndex, (unsigned)testSamples,
    (long)minRawSample, (long)maxRawSample, maxInputPeak, maxPlaybackPeak);
  if (minRawSample == 0 && maxRawSample == 0) {
    Serial.printf("[LOOPBACK] No mic signal; check INMP441 power, GND, BCLK=GPIO%d, WS=GPIO%d, SD=GPIO%d, and L/R=GND\n",
      I2S_MIC_BCLK, I2S_MIC_WS, I2S_MIC_SD);
  }
  if (recorded < 4800) {
    free(wavBuf);
    showDisplayStatus("AUDIO ERR", "Too few mic samples");
    return;
  }

  buildWavHeader(wavBuf, recorded, I2S_MIC_SAMPLE_RATE);
  Serial.println("[LOOPBACK] Playing mic capture through PCM5102A");
  showDisplayStatus("TEST PLAY", "Playing mic capture");
  playWavToPcm5102a(wavBuf, 44 + recorded);
  free(wavBuf);
  Serial.println("[LOOPBACK] Test complete");
}

void playDacToneTest() {
  static const int16_t sineCycle[] = {
    0, 194, 375, 530, 650, 724, 750, 724,
    650, 530, 375, 194, 0, -194, -375, -530,
    -650, -724, -750, -724, -650, -530, -375, -194
  };
  const uint32_t sampleRate = 24000;
  const uint32_t totalFrames = sampleRate * 30;
  const size_t framesPerChunk = 512;
  static int16_t stereoChunk[framesPerChunk * 2];

  Serial.println("[DAC TEST] Starting 1 kHz sine for 30 seconds; DMA queue=12 x 512 frames");
  showDisplayStatus("DAC TEST", "1 kHz tone for 30s");
  i2s_zero_dma_buffer(I2S_DAC_PORT);
  i2s_set_sample_rates(I2S_DAC_PORT, sampleRate);

  UBaseType_t originalTaskPriority = uxTaskPriorityGet(NULL);
  vTaskPrioritySet(NULL, 3);
  uint32_t framesSent = 0;
  uint32_t maxWriteMs = 0;
  uint32_t slowWriteCount = 0;
  while (framesSent < totalFrames) {
    size_t frames = min((uint32_t)framesPerChunk, totalFrames - framesSent);
    for (size_t i = 0; i < frames; i++) {
      int16_t sample = sineCycle[(framesSent + i) % 24];
      stereoChunk[i * 2] = sample;
      stereoChunk[i * 2 + 1] = sample;
    }

    size_t bytesWritten = 0;
    size_t bytesToWrite = frames * 2 * sizeof(int16_t);
    uint32_t writeStartMs = millis();
    esp_err_t result = i2s_write(
      I2S_DAC_PORT, stereoChunk, bytesToWrite, &bytesWritten, portMAX_DELAY);
    uint32_t writeDurationMs = millis() - writeStartMs;
    if (writeDurationMs > maxWriteMs) maxWriteMs = writeDurationMs;
    if (writeDurationMs > 80) slowWriteCount++;
    if (result != ESP_OK || bytesWritten != bytesToWrite) {
      Serial.printf("[DAC TEST] I2S write failed: %s, wrote %u/%u bytes\n",
        esp_err_to_name(result), (unsigned)bytesWritten, (unsigned)bytesToWrite);
      break;
    }
    framesSent += frames;
  }

  delay(300);
  i2s_zero_dma_buffer(I2S_DAC_PORT);
  vTaskPrioritySet(NULL, originalTaskPriority);
  Serial.printf("[DAC TEST] Finished: %u/%u frames sent; max i2s_write=%lu ms; writes >80ms=%lu\n",
    (unsigned)framesSent, (unsigned)totalFrames,
    (unsigned long)maxWriteMs, (unsigned long)slowWriteCount);
  showDisplayStatus("READY", "DAC test complete");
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
