#pragma once
#include <Arduino.h>
#include "ui_icons.h"

struct DisplayRuntimeState {
  String status;
  String agentName;
  String deviceName;
  String responseText;
  String userTranscript;
  String wifiRssi;
  String iotRelay1;
  String uptimeStr;
  int audioLevel;
};

inline String dmResolveDisplayVars(String tpl, const DisplayRuntimeState& st) {
  tpl.replace("{{status}}", st.status);
  tpl.replace("{{agent_name}}", st.agentName);
  tpl.replace("{{device_name}}", st.deviceName);
  tpl.replace("{{response_text}}", st.responseText);
  tpl.replace("{{user_transcript}}", st.userTranscript);
  tpl.replace("{{wifi_rssi}}", st.wifiRssi);
  tpl.replace("{{iot_relay_1}}", st.iotRelay1);
  tpl.replace("{{time_uptime}}", st.uptimeStr);
  return tpl;
}

inline uint16_t dmLerpRgb565(uint16_t c1, uint16_t c2, int step, int totalSteps) {
  if (totalSteps <= 1) return c1;
  uint8_t r1 = (c1 >> 11) & 0x1F, g1 = (c1 >> 5) & 0x3F, b1 = c1 & 0x1F;
  uint8_t r2 = (c2 >> 11) & 0x1F, g2 = (c2 >> 5) & 0x3F, b2 = c2 & 0x1F;
  uint8_t r = r1 + ((int)(r2 - r1) * step) / (totalSteps - 1);
  uint8_t g = g1 + ((int)(g2 - g1) * step) / (totalSteps - 1);
  uint8_t b = b1 + ((int)(b2 - b1) * step) / (totalSteps - 1);
  return ((uint16_t)r << 11) | ((uint16_t)g << 5) | (uint16_t)b;
}

template <typename GFX>
void dmDrawBoundedText(
  GFX& gfx,
  const String& rawText,
  int16_t boxX,
  int16_t boxY,
  int16_t boxW,
  int16_t boxH,
  uint8_t textSize,
  uint16_t color,
  uint16_t bgColor,
  uint8_t align,
  bool wrap,
  uint8_t maxLines
) {
  gfx.fillRect(boxX, boxY, boxW, boxH, bgColor);
  gfx.setTextSize(textSize);
  gfx.setTextColor(color, bgColor);
  gfx.setTextWrap(false);

  const int16_t charW = 6 * textSize;
  const int16_t lineH = 8 * textSize + 2;
  const int16_t maxCols = max((int16_t)1, (int16_t)(boxW / charW));
  const int16_t allowedLines = max((int16_t)1, min((int16_t)maxLines, (int16_t)max((int16_t)1, (int16_t)(boxH / lineH))));

  String lines[16];
  int lineCount = 0;

  String clean = rawText;
  clean.replace("\r", "");
  int pos = 0;
  int len = clean.length();

  if (!wrap) {
    lines[0] = clean.substring(0, min(len, (int)maxCols));
    lineCount = 1;
  } else {
    while (pos < len && lineCount < allowedLines && lineCount < 16) {
      int nlIdx = clean.indexOf('\n', pos);
      int segmentEnd = (nlIdx >= 0) ? nlIdx : len;
      String segment = clean.substring(pos, segmentEnd);
      while (segment.length() > 0 && lineCount < allowedLines && lineCount < 16) {
        if ((int)segment.length() <= maxCols) {
          lines[lineCount++] = segment;
          segment = "";
        } else {
          int splitAt = maxCols;
          for (int k = maxCols; k > 0; k--) {
            if (segment[k] == ' ') {
              splitAt = k;
              break;
            }
          }
          String part = segment.substring(0, splitAt);
          part.trim();
          lines[lineCount++] = part;
          segment = segment.substring(splitAt);
          segment.trim();
        }
      }
      pos = (nlIdx >= 0) ? (nlIdx + 1) : len;
    }
  }

  for (int i = 0; i < lineCount; i++) {
    int16_t curY = boxY + i * lineH;
    int16_t textPixelW = lines[i].length() * charW;
    int16_t curX = boxX;
    if (align == 1) {
      curX = boxX + max((int16_t)0, (int16_t)((boxW - textPixelW) / 2));
    } else if (align == 2) {
      curX = boxX + max((int16_t)0, (int16_t)(boxW - textPixelW));
    }
    gfx.setCursor(curX, curY);
    gfx.print(lines[i]);
  }
}

inline String dmNormalizeDisplayStatus(const String& status) {
  if (status == "LISTENING" || status == "TEST REC") return "LISTENING";
  if (status == "THINKING") return "THINKING";
  if (status == "ERROR" || status.indexOf("ERR") >= 0) return "ERROR";
  return "READY";
}

template <typename GFX>
void dmDrawRgb565Icon(GFX& gfx, const uint16_t* bitmap, int16_t x, int16_t y) {
  uint16_t row[90];
  for (int16_t rowIndex = 0; rowIndex < 90; rowIndex++) {
    for (int16_t col = 0; col < 90; col++) {
      row[col] = pgm_read_word(&bitmap[rowIndex * 90 + col]);
    }
    gfx.drawRGBBitmap(x, y + rowIndex, row, 90, 1);
  }
}

template <typename GFX>
void dmRenderDisplayUI(GFX& gfx, const DisplayRuntimeState& st) {
  const String status = dmNormalizeDisplayStatus(st.status);
  const uint16_t* icon = dmUiReadyIcon;
  uint16_t statusColor = 0x1407;
  if (status == "LISTENING") {
    icon = dmUiListeningIcon;
    statusColor = 0x0354;
  } else if (status == "THINKING") {
    icon = dmUiThinkingIcon;
    statusColor = 0xB281;
  } else if (status == "ERROR") {
    icon = dmUiErrorIcon;
    statusColor = 0xB8E3;
  }

  const uint16_t white = 0xFFFF;
  gfx.fillScreen(white);
  dmDrawRgb565Icon(gfx, icon, 19, 0);

  if (status == "ERROR") {
    dmDrawBoundedText(gfx, status, 0, 91, 128, 11, 1, statusColor, white, 1, false, 1);
    const String errorText = st.responseText.length() ? st.responseText : "Unknown error";
    dmDrawBoundedText(gfx, errorText, 4, 103, 120, 23, 1, statusColor, white, 1, true, 2);
  } else {
    dmDrawBoundedText(gfx, status, 0, 94, 128, 20, 2, statusColor, white, 1, false, 1);
  }
}
