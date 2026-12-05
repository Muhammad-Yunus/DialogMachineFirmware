#pragma once

#include <Arduino.h>

bool sendAuthorizedHttpOwnedToBuffer(
  const String& method,
  const String& path,
  uint8_t* jsonBody,
  size_t jsonBodyLength,
  char** responseBufferOut,
  size_t* responseBufferLengthOut);
void handleVoiceTurnResponse(char* respJson, size_t respJsonLength);
void sendTextTurn(const String& text);
void fetchRemoteDeviceConfig();
void sendHeartbeat();
