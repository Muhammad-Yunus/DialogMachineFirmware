#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <string.h>

#include "config.h"
#include "audio_manager.h"
#include "device_client.h"
#include "display_manager.h"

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
