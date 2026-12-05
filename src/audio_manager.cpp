#include <Arduino.h>
#include <driver/i2s.h>
#include <esp_heap_caps.h>
#include <mbedtls/base64.h>

#include "config.h"
#include "audio_manager.h"
#include "device_client.h"
#include "display_manager.h"

static const i2s_port_t I2S_MIC_PORT = I2S_NUM_0;
static const i2s_port_t I2S_DAC_PORT = I2S_NUM_1;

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

void playWavToPcm5102a(const uint8_t* wavBytes, size_t wavLen, uint8_t attenuation) {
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
