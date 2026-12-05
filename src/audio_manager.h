#pragma once

#include <Arduino.h>

void initI2SMic();
void initI2SDac();
void playWavToPcm5102a(
  const uint8_t* wavBytes,
  size_t wavLen,
  uint8_t attenuation = 1);
void recordAndSendVoiceTurn();
void recordAndPlaybackTest();
void playDacToneTest();
