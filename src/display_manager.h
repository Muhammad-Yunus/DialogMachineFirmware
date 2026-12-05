#pragma once

#include <Arduino.h>
#include "ui_layout.h"

extern DisplayRuntimeState dmUiState;

void initDisplay();
void refreshCustomDisplay();
void showDisplayStatus(const String& statusLabel, const String& bodyText);
