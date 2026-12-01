#pragma once

// Copy this file to "secrets.h" in the same folder and fill in your credentials.
// "secrets.h" is ignored by Git so your credentials and RF code are never pushed.

// ======================== WI-FI (MULTI-AP FAILOVER) ========================
#define WIFI1_SSID     "YOUR_PRIMARY_WIFI_SSID"
#define WIFI1_PASS     "YOUR_PRIMARY_WIFI_PASSWORD"
#define WIFI2_SSID     "YOUR_BACKUP_WIFI_SSID"
#define WIFI2_PASS     "YOUR_BACKUP_WIFI_PASSWORD"

// ======================== SINRICPRO CREDENTIALS ========================
#define APP_KEY        "YOUR_SINRICPRO_APP_KEY"
#define APP_SECRET     "YOUR_SINRICPRO_APP_SECRET"
#define SWITCH_ID      "YOUR_SWITCH_DEVICE_ID"
#define TEMP_SENSOR_ID "YOUR_TEMP_SENSOR_DEVICE_ID"

// ======================== RF GATE TRANSMITTER ========================
#define RF_CODIGO      1234    // Replace with your gate remote's RF code
#define RF_BITLENGTH   12
#define RF_PROTOCOLO   11
#define RF_PULSO       438
