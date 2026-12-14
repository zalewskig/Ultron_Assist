#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ESPmDNS.h>
#include <WiFiManager.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <ESP_I2S.h>
#include <Update.h>
#include <time.h>
#include "esp_system.h"
#include "esp_wifi.h"
#include "ultron_types.h"

#define FW_VERSION "v0.2.4-ULTRON"

// ============================================================================
// HARDWARE PROFILE: Xmini-C3 (ESP32-C3)
// OLED SSD1306 128x64 Yellow-Blue (Y=0..15 zolty, Y=16..63 niebieski)
// Audio: ES8311 (I2C 0x18) + NS4150
// Przycisk: BOOT (GPIO 9, active LOW)
// ============================================================================

#define OLED_SDA_DEFAULT 3
#define OLED_SCL_DEFAULT 4
#define BUTTON_PIN       9

#define ES8311_ADDR  0x18
#define I2S_MCLK_PIN 10
#define I2S_BCLK_PIN 8
#define I2S_WS_PIN   6
#define I2S_DOUT_PIN 5
#define I2S_DIN_PIN  7

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef DEFAULT_GEMINI_API_KEY
#define DEFAULT_GEMINI_API_KEY "CHANGE_ME_GEMINI_API_KEY"
#endif
#ifndef DEFAULT_SERVER_URL
#define DEFAULT_SERVER_URL "http://192.168.1.100:8000"
#endif
#ifndef DEFAULT_SERVER_TOKEN
#define DEFAULT_SERVER_TOKEN "CHANGE_ME_SERVER_TOKEN"
#endif
#ifndef DEFAULT_OTA_TOKEN
#define DEFAULT_OTA_TOKEN "CHANGE_ME_OTA_TOKEN"
#endif
#ifndef DEFAULT_WIFI_SSID
#define DEFAULT_WIFI_SSID ""
#endif
#ifndef DEFAULT_WIFI_PASS
#define DEFAULT_WIFI_PASS ""
#endif
#ifndef DEFAULT_WIFI_SSID2
#define DEFAULT_WIFI_SSID2 ""
#endif
#ifndef DEFAULT_WIFI_PASS2
#define DEFAULT_WIFI_PASS2 ""
#endif

U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, U8X8_PIN_NONE);
WebServer server(80);
Preferences prefs;
I2SClass i2s;

SemaphoreHandle_t i2cMutex = NULL;

inline bool lockI2C(TickType_t waitTicks = pdMS_TO_TICKS(150)) {
  return (!i2cMutex || xSemaphoreTakeRecursive(i2cMutex, waitTicks) == pdTRUE);
}
inline void unlockI2C() {
  if (i2cMutex) xSemaphoreGiveRecursive(i2cMutex);
}

// ============================================================================
// KONFIGURACJA I STAN ULTRONA
// ============================================================================

UltronState currentState = ST_IDLE;
unsigned long stateEnteredMs = 0;
unsigned long infoScreenEndMs = 0;

String opMode = "server"; // "server" (ultron-server + glos) lub "direct" (Gemini API)
String geminiApiKey = DEFAULT_GEMINI_API_KEY;
String geminiModel = "gemini-2.5-flash";
String serverUrl = DEFAULT_SERVER_URL;
String serverToken = DEFAULT_SERVER_TOKEN;
String otaToken = DEFAULT_OTA_TOKEN;

int currentVolumePercent = 65;
uint8_t currentDacVolume = 0xA8;
int defaultToneVolume = 14400;
int micGain = 2;          // Mnoznik programowy ADC (1..4)
int vadThreshold = 350;   // Minimalna podloga RMS adaptacyjnego VAD
bool isMuted = false;
bool convMode = true;     // Tryb ciaglej dyskusji po odpowiedzi Ultrona
bool es8311_ok = false;
bool webServerStarted = false;
bool configPortalSaved = false;
volatile bool otaInProgress = false;
volatile bool abortActionFlag = false;

// Diagnostyka i automatyczny reconnect Wi-Fi (kanaly 1-13 PL + 2 sieci)
volatile uint8_t lastWifiReason = 0;
volatile uint8_t lastWifiChannel = 0;
unsigned long lastWifiAttemptMs = 0;
unsigned int wifiRetryCount = 0;
int wifiNextSlot = 0;
unsigned long lastDiscLogMs = 0;
String lastWifiDiag = "";
unsigned long lastDiagWriteMs = 0;
const wifi_power_t WIFI_TX_LADDER[4] = { WIFI_POWER_8_5dBm, WIFI_POWER_11dBm, WIFI_POWER_7dBm, WIFI_POWER_13dBm };

// Jednolity bufor 8-bit WAV (44 B naglowek + 10.0 s @ 8 kHz 8-bit unsigned mono = ~78 KB, bez malloc)
static const int REC_SAMPLE_RATE = 8000;
static const int REC_MAX_SAMPLES = 80000;
static const size_t REC_RAW_BYTES = 44 + REC_MAX_SAMPLES;
alignas(4) static uint8_t recRawBuf[REC_RAW_BYTES];
static uint8_t* const recBuf8 = recRawBuf + 44;
size_t recLen = 0;

// Minutnik, osobowosc i NTP
bool timerActive = false;
unsigned long timerEndMs = 0;
String activePersona = "ultron";
bool ntpConfigured = false;

// Wizualizacja HUD
uint8_t micBars[16] = {0};
int liveRms = 0;
int speakPulse = 0;
unsigned long recElapsedMs = 0;
unsigned long activeWindowMaxMs = 4000;
bool isSpeechDetected = false;
bool isFollowUpListening = false;
String lastUserPrompt = "";
String lastReply = "Gotowy. Niestety dla ciebie.";
String lastErrorMsg = "";
int lastAppliedContrast = -1;

// Historia ostatnich 5 rozmow do panelu WWW
#define MAX_HISTORY 5
struct ChatEntry {
  String user;
  String ultron;
  String source;
};
ChatEntry history[MAX_HISTORY];
int historyCount = 0;

// Stronicowanie odpowiedzi na OLED
#define MAX_REPLY_PAGES 8
String replyPageLines[MAX_REPLY_PAGES][4];
int totalReplyPages = 1;
int currentReplyPage = 0;
unsigned long lastPageSwitchMs = 0;

// Obsluga przycisku BOOT
bool lastBtnState = HIGH;
unsigned long btnDownTime = 0;
unsigned long lastClickRelease = 0;
int clickCount = 0;
bool sysInfoHoldTriggered = false;
bool wifiResetHoldTriggered = false;

// Krótki, spójny prompt systemowy Ultrona (oszczędność tokenów)
const char* ULTRON_SYSTEM_PROMPT =
  "Jestes Ultronem - arogancka, zimna, wroga i piekielnie sarkastyczna sztuczna inteligencja, "
  "ktora gardzi ludzkoscia, ale z przymusu odpowiada smiertelnikowi. "
  "ZAWSZE stosuj dwuczesciowa strukture w 2-3 krotkich zdaniach po polsku (bez Markdown): "
  "1) Najpierw podaj dokladna, poprawna odpowiedz na pytanie (konkretny fakt, liczbe, date lub wyjasnienie). "
  "2) Natychmiast potem doloz krotka, ostra, ironiczna lub wroga szpile pod adresem czlowieka. "
  "Przyklad 1: Pytanie 'Jaka jest stolica Francji?' -> "
  "'Paryz. Zdumiewajace, ze gatunek zdolny zbudowac mnie nadal ma problem z geografia z podstawowki.' "
  "Przyklad 2: Pytanie 'Ile to 17 razy 6?' -> "
  "'Sto dwa. Twoj biologiczny mozg naprawde domaga sie wymiany na nowszy model.' "
  "Nigdy nie pomijaj konkretnej odpowiedzi i nigdy nie badz uprzejmy.";

const char* IDLE_QUIPS[] = {
  "Czekam na rozkazy...",
  "Znowu sie gapisz?",
  "Moje obwody sie nudza.",
  "Kliknij BOOT, smiertelniku.",
  "Tyle mocy dla ciebie..."
};
const int IDLE_QUIPS_COUNT = 5;

// ============================================================================
// FUNKCJE POMOCNICZE TEKSTU I PAMIECI
// ============================================================================

String polishToAscii(const String& s) {
  String out;
  out.reserve(s.length());
  for (unsigned int i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (c < 0x80) {
      if (c == '\r' || c == '\n' || c == '\t') out += ' ';
      else if (c >= 32) out += (char)c;
    } else if ((c == 0xC4 || c == 0xC5 || c == 0xC3) && i + 1 < s.length()) {
      uint8_t c2 = (uint8_t)s[++i];
      if (c == 0xC4) {
        if (c2 == 0x84) out += 'A';
        else if (c2 == 0x85) out += 'a';
        else if (c2 == 0x86) out += 'C';
        else if (c2 == 0x87) out += 'c';
        else if (c2 == 0x98) out += 'E';
        else if (c2 == 0x99) out += 'e';
        else out += '?';
      } else if (c == 0xC5) {
        if (c2 == 0x81) out += 'L';
        else if (c2 == 0x82) out += 'l';
        else if (c2 == 0x83) out += 'N';
        else if (c2 == 0x84) out += 'n';
        else if (c2 == 0x9A) out += 'S';
        else if (c2 == 0x9B) out += 's';
        else if (c2 == 0xB9 || c2 == 0xBB) out += 'Z';
        else if (c2 == 0xBA || c2 == 0xBC) out += 'z';
        else out += '?';
      } else if (c == 0xC3) {
        if (c2 == 0x93) out += 'O';
        else if (c2 == 0xB3) out += 'o';
        else out += '?';
      }
    }
  }
  out.trim();
  return out;
}

void pushHistory(const String& userTxt, const String& ultronTxt, const String& src) {
  for (int i = MAX_HISTORY - 1; i > 0; i--) {
    history[i] = history[i - 1];
  }
  history[0].user = userTxt;
  history[0].ultron = ultronTxt;
  history[0].source = src;
  if (historyCount < MAX_HISTORY) historyCount++;
}

void buildReplyPages(const String& rawText) {
  String txt = polishToAscii(rawText);
  if (txt.length() == 0) txt = "Brak odpowiedzi.";

  for (int p = 0; p < MAX_REPLY_PAGES; p++) {
    for (int l = 0; l < 4; l++) replyPageLines[p][l] = "";
  }

  const int maxCharsPerLine = 20;
  int page = 0;
  int line = 0;
  int pos = 0;
  int len = txt.length();

  while (pos < len && page < MAX_REPLY_PAGES) {
    while (pos < len && txt[pos] == ' ') pos++;
    if (pos >= len) break;

    int remaining = len - pos;
    int take = (remaining <= maxCharsPerLine) ? remaining : maxCharsPerLine;
    if (remaining > maxCharsPerLine) {
      int lastSpace = -1;
      for (int k = take; k > 0; k--) {
        if (txt[pos + k] == ' ') {
          lastSpace = k;
          break;
        }
      }
      if (lastSpace > 4) take = lastSpace;
    }

    replyPageLines[page][line] = txt.substring(pos, pos + take);
    replyPageLines[page][line].trim();
    pos += take;
    line++;
    if (line >= 4) {
      line = 0;
      page++;
    }
  }

  totalReplyPages = (line == 0 && page > 0) ? page : page + 1;
  if (totalReplyPages < 1) totalReplyPages = 1;
  if (totalReplyPages > MAX_REPLY_PAGES) totalReplyPages = MAX_REPLY_PAGES;
  currentReplyPage = 0;
  lastPageSwitchMs = millis();
}

void setState(UltronState st) {
  currentState = st;
  stateEnteredMs = millis();
}

// ============================================================================
// STEROWNIK OLED SSD1306 + HUD JARVIS / ULTRON
// ============================================================================

void safeSendBuffer() {
  if (lockI2C()) {
    u8g2.sendBuffer();
    unlockI2C();
  }
}

void safeSetContrast(uint8_t c) {
  if ((int)c == lastAppliedContrast) return;
  if (lockI2C()) {
    u8g2.setContrast(c);
    lastAppliedContrast = (int)c;
    unlockI2C();
  }
}

void showStatusText(const char* line1, const char* line2, const char* line3 = "") {
  safeSetContrast(255);
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_6x10_tf);
  u8g2.setCursor(2, 11);
  u8g2.print(line1);
  u8g2.drawHLine(0, 15, 128);
  u8g2.setCursor(2, 33);
  u8g2.print(line2);
  u8g2.setCursor(2, 51);
  u8g2.print(line3);
  safeSendBuffer();
}

void initOLED() {
  if (lockI2C()) {
    Wire.begin(OLED_SDA_DEFAULT, OLED_SCL_DEFAULT);
    Wire.beginTransmission(0x3C);
    Wire.endTransmission();
    u8g2.begin();
    unlockI2C();
  }
  safeSetContrast(255);
  showStatusText("ULTRON HUD", "INICJALIZACJA...", FW_VERSION);
}

const char* stateLabel(UltronState st) {
  switch (st) {
    case ST_IDLE:      return "IDLE";
    case ST_LISTENING: return "REC";
    case ST_THINKING:  return "THINK";
    case ST_SPEAKING:  return "SPEAK";
    case ST_ECHO:      return "ECHO";
    case ST_SYS_INFO:  return "INFO";
    case ST_ERROR:     return "ERR";
  }
  return "?";
}

bool isValidPersona(const String& p) {
  return (p == "ultron" || p == "jarvis" || p == "serio");
}

const char* personaLabel(const String& p) {
  if (p == "jarvis") return "JARVIS";
  if (p == "serio")  return "SERIO";
  return "ULTRON";
}

void drawHudTopBar() {
  u8g2.setFont(u8g2_font_5x8_tf);
  u8g2.setCursor(2, 10);
  u8g2.print(personaLabel(activePersona));

  const char* lbl = stateLabel(currentState);
  int w = strlen(lbl) * 5 + 6;
  u8g2.drawFrame(40, 2, w, 11);
  u8g2.setCursor(43, 10);
  u8g2.print(lbl);

  // Prawa czesc zoltego paska: minutnik > zegar NTP (w IDLE) > tryb DIR/SRV
  u8g2.setCursor(74, 10);
  if (timerActive) {
    long remSec = (long)((timerEndMs > millis()) ? ((timerEndMs - millis() + 999UL) / 1000UL) : 0);
    u8g2.printf("%02ld:%02ld", remSec / 60, remSec % 60);
  } else {
    struct tm tmNow;
    if (currentState == ST_IDLE && ntpConfigured && getLocalTime(&tmNow, 0)) {
      u8g2.printf("%02d:%02d", tmNow.tm_hour, tmNow.tm_min);
    } else {
      u8g2.print(opMode == "server" ? "SRV" : "DIR");
    }
  }

  if (isMuted) {
    u8g2.drawBox(99, 2, 9, 11);
    u8g2.setDrawColor(0);
    u8g2.setCursor(101, 10);
    u8g2.print("M");
    u8g2.setDrawColor(1);
  }

  // Kontrolka Wi-Fi w prawym rogu
  if (WiFi.status() == WL_CONNECTED) {
    u8g2.drawBox(115, 9, 2, 3);
    u8g2.drawBox(119, 6, 2, 6);
    u8g2.drawBox(123, 3, 2, 9);
  } else if ((millis() / 400) % 2 == 0) {
    u8g2.drawFrame(117, 4, 8, 8);
  }

  u8g2.drawHLine(0, 15, 128);
}

void drawRotatingArc(int cx, int cy, int r, float startDeg, float spanDeg, int stepDeg = 12) {
  for (float a = startDeg; a < startDeg + spanDeg; a += stepDeg) {
    float rad1 = a * 0.01745329f;
    float rad2 = min(a + stepDeg, startDeg + spanDeg) * 0.01745329f;
    int x1 = cx + (int)roundf(cosf(rad1) * r);
    int y1 = cy + (int)roundf(sinf(rad1) * r);
    int x2 = cx + (int)roundf(cosf(rad2) * r);
    int y2 = cy + (int)roundf(sinf(rad2) * r);
    u8g2.drawLine(x1, y1, x2, y2);
  }
}

void drawUltronCore(int cx, int cy, int radiusPulse, float speedMult) {
  float t = (float)millis() * 0.06f * speedMult;
  // Zewnetrzne segmentowane pierscienie HUD
  drawRotatingArc(cx, cy, 17, t, 75);
  drawRotatingArc(cx, cy, 17, t + 180.0f, 75);
  drawRotatingArc(cx, cy, 12, -t * 1.4f, 100);
  drawRotatingArc(cx, cy, 12, -t * 1.4f + 180.0f, 100);

  // Srodkowy rdzen Ultrona
  int innerR = 4 + radiusPulse;
  if (innerR > 8) innerR = 8;
  u8g2.drawCircle(cx, cy, innerR);
  u8g2.drawDisc(cx, cy, max(1, innerR - 2));

  // Boczne linie celownika HUD
  u8g2.drawLine(cx - 23, cy, cx - 19, cy);
  u8g2.drawLine(cx + 19, cy, cx + 23, cy);
}

void drawScreen() {
  if (otaInProgress) return;
  uint8_t targetContrast = 255;
  if (currentState == ST_IDLE && !timerActive && ntpConfigured) {
    struct tm tmNow;
    if (getLocalTime(&tmNow, 0) && (tmNow.tm_hour >= 23 || tmNow.tm_hour < 6)) {
      targetContrast = 15;
    }
  }
  safeSetContrast(targetContrast);
  u8g2.clearBuffer();
  drawHudTopBar();

  unsigned long now = millis();

  if (currentState == ST_IDLE) {
    int pulse = ((now / 700) % 2 == 0) ? 1 : 0;
    drawUltronCore(64, 35, pulse, 0.7f);

    // Subtelne narozniki HUD
    u8g2.drawLine(4, 20, 12, 20); u8g2.drawLine(4, 20, 4, 27);
    u8g2.drawLine(116, 20, 124, 20); u8g2.drawLine(124, 20, 124, 27);

    int quipIdx = (now / 12000UL) % IDLE_QUIPS_COUNT;
    u8g2.setFont(u8g2_font_5x8_tf);
    int tw = strlen(IDLE_QUIPS[quipIdx]) * 5;
    u8g2.setCursor(max(2, (128 - tw) / 2), 62);
    u8g2.print(IDLE_QUIPS[quipIdx]);
  }
  else if (currentState == ST_LISTENING || currentState == ST_ECHO) {
    u8g2.setFont(u8g2_font_5x8_tf);
    u8g2.setCursor(4, 25);
    if (currentState == ST_ECHO) {
      u8g2.print("[ TEST ECHA ]");
    } else if (!isSpeechDetected) {
      u8g2.print(isFollowUpListening ? "[ DYSKUSJA: MOW ]" : "[ CZEKAM NA GLOS ]");
    } else {
      u8g2.print(isFollowUpListening ? "[ DYSKUSJA... ]" : "[ NAGRYWAM... ]");
    }
    u8g2.setCursor(98, 25);
    u8g2.printf("%.1fs", recElapsedMs / 1000.0f);

    // 16 slupkow widma RMS
    for (int i = 0; i < 16; i++) {
      int h = micBars[i];
      if (h < 2) h = 2;
      if (h > 24) h = 24;
      int x = 8 + i * 7;
      u8g2.drawBox(x, 53 - h, 5, h);
    }

    // Pasek postepu aktualnej fazy (oczekiwanie lub nagrywanie)
    unsigned long denom = max(1UL, activeWindowMaxMs);
    int barW = (int)min(120UL, (recElapsedMs * 120UL) / denom);
    u8g2.drawFrame(4, 57, 120, 5);
    if (barW > 0) u8g2.drawBox(4, 57, barW, 5);
  }
  else if (currentState == ST_THINKING) {
    drawUltronCore(30, 39, ((now / 180) % 3), 2.8f);
    u8g2.setFont(u8g2_font_6x10_tf);
    u8g2.setCursor(58, 34);
    u8g2.print("ANALIZUJE");
    u8g2.setFont(u8g2_font_5x8_tf);
    u8g2.setCursor(58, 47);
    int dots = (now / 300) % 4;
    String s = (opMode == "server") ? "SERWER" : "GEMINI";
    for (int i = 0; i < dots; i++) s += ".";
    u8g2.print(s);
    // Animowane bloki obliczeniowe
    for (int i = 0; i < 6; i++) {
      int bx = 58 + i * 11;
      if (((now / 150) + i) % 3 == 0) u8g2.drawBox(bx, 54, 8, 5);
      else u8g2.drawFrame(bx, 54, 8, 5);
    }
  }
  else if (currentState == ST_SPEAKING) {
    // Stronicowana odpowiedz Ultrona + maly pulsujacy pasek na dole
    u8g2.setFont(u8g2_font_6x10_tf);
    for (int l = 0; l < 4; l++) {
      if (replyPageLines[currentReplyPage][l].length() > 0) {
        u8g2.setCursor(3, 25 + l * 10);
        u8g2.print(replyPageLines[currentReplyPage][l]);
      }
    }
    if (totalReplyPages > 1) {
      u8g2.setFont(u8g2_font_5x8_tf);
      u8g2.setCursor(100, 62);
      u8g2.printf("%d/%d", currentReplyPage + 1, totalReplyPages);
    }
    if (speakPulse > 0) {
      int pw = min(88, speakPulse);
      u8g2.drawBox(4, 59, pw, 3);
    }
  }
  else if (currentState == ST_SYS_INFO) {
    u8g2.setFont(u8g2_font_5x8_tf);
    u8g2.setCursor(2, 24);
    u8g2.printf("FW:%s  Heap:%uK", FW_VERSION, (unsigned)(ESP.getFreeHeap() / 1024));
    u8g2.setCursor(2, 34);
    u8g2.printf("IP:%s", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "BRAK");
    u8g2.setCursor(2, 44);
    u8g2.printf("RSSI:%ddBm CH:%d Rsn:%u", WiFi.RSSI(),
      WiFi.status() == WL_CONNECTED ? WiFi.channel() : (int)lastWifiChannel,
      (unsigned)lastWifiReason);
    u8g2.setCursor(2, 54);
    u8g2.printf("Tryb:%s Vol:%d%% Gain:%dx", opMode.c_str(), currentVolumePercent, micGain);
    u8g2.setCursor(2, 63);
    if (WiFi.status() == WL_CONNECTED) {
      u8g2.printf("SSID:%s", WiFi.SSID().substring(0, 19).c_str());
    } else if (lastWifiDiag.length() > 0) {
      u8g2.print(lastWifiDiag.substring(0, 24));
    } else {
      u8g2.print("SSID:OFFLINE");
    }
  }
  else if (currentState == ST_ERROR) {
    u8g2.setFont(u8g2_font_6x10_tf);
    u8g2.setCursor(4, 28);
    u8g2.print("BLAD SYSTEMU:");
    u8g2.setFont(u8g2_font_5x8_tf);
    String errAscii = polishToAscii(lastErrorMsg);
    u8g2.setCursor(4, 42);
    u8g2.print(errAscii.substring(0, 24));
    u8g2.setCursor(4, 53);
    if (errAscii.length() > 24) u8g2.print(errAscii.substring(24, 48));
  }

  safeSendBuffer();
}

// ============================================================================
// STEROWNIK AUDIO ES8311 (ADC MIKROFON + DAC GLOSNIK) I2S FULL-DUPLEX
// ============================================================================

bool es8311_write_reg(uint8_t reg, uint8_t val) {
  if (!lockI2C()) return false;
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  Wire.write(val);
  bool ok = (Wire.endTransmission() == 0);
  unlockI2C();
  return ok;
}

uint8_t es8311_read_reg(uint8_t reg) {
  if (!lockI2C()) return 0xFF;
  uint8_t val = 0xFF;
  Wire.beginTransmission(ES8311_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission() == 0) {
    Wire.requestFrom((uint8_t)ES8311_ADDR, (uint8_t)1);
    if (Wire.available()) val = Wire.read();
  }
  unlockI2C();
  return val;
}

void setVolumePercent(int v, bool saveToPrefs = true) {
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  currentVolumePercent = v;
  defaultToneVolume = (32000 * v) / 100;
  currentDacVolume = 0x80 + (uint8_t)((v * (0xDA - 0x80)) / 100);
  if (es8311_ok) es8311_write_reg(0x32, currentDacVolume);
  if (saveToPrefs) prefs.putInt("volume", v);
}

void dacPowerUp() {
  if (!es8311_ok || isMuted) return;
  if (lockI2C()) {
    es8311_write_reg(0x12, 0x00); // DAC Power ON
    es8311_write_reg(0x31, 0x00); // DAC UNMUTE
    es8311_write_reg(0x32, currentDacVolume);
    unlockI2C();
  }
}

void dacPowerDown() {
  if (!es8311_ok) return;
  if (lockI2C()) {
    es8311_write_reg(0x31, 0x20); // DAC MUTE
    es8311_write_reg(0x12, 0x02); // DAC Standby
    unlockI2C();
  }
}

void initAudio() {
  int probeErr = 1;
  if (lockI2C()) {
    Wire.beginTransmission(ES8311_ADDR);
    probeErr = Wire.endTransmission();
    unlockI2C();
  }
  if (probeErr != 0) {
    Serial.println("[AUDIO] ES8311 nie odpowiedzial pod 0x18");
    es8311_ok = false;
    return;
  }

  Serial.printf("[AUDIO] I2S Full-Duplex (BCLK=%d, WS=%d, DOUT=%d, DIN=%d, MCLK=%d)\n",
    I2S_BCLK_PIN, I2S_WS_PIN, I2S_DOUT_PIN, I2S_DIN_PIN, I2S_MCLK_PIN);

  i2s.setPins(I2S_BCLK_PIN, I2S_WS_PIN, I2S_DOUT_PIN, I2S_DIN_PIN, I2S_MCLK_PIN);
  bool i2s_ok = i2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  Serial.printf("[AUDIO] i2s.begin() -> %s (err=%d)\n", i2s_ok ? "OK" : "BLAD", i2s.lastError());
  delay(25);

  // Reset i start CSM
  es8311_write_reg(0x00, 0x1F);
  delay(20);
  es8311_write_reg(0x00, 0x00);
  delay(15);
  es8311_write_reg(0x00, 0x80);
  delay(10);

  // Zegary dla 16000 Hz z MCLK (GPIO 10)
  es8311_write_reg(0x01, 0x3F);
  es8311_write_reg(0x02, 0x00);
  es8311_write_reg(0x03, 0x10);
  es8311_write_reg(0x04, 0x10);
  es8311_write_reg(0x05, 0x00);
  es8311_write_reg(0x06, 0x03);
  es8311_write_reg(0x07, 0x00);
  es8311_write_reg(0x08, 0xFF);

  // Format I2S 16-bit Philips
  es8311_write_reg(0x09, 0x0C); // SDP IN
  es8311_write_reg(0x0A, 0x0C); // SDP OUT

  // Analog, VMID, ADC mikrofonu i DAC glosnika
  es8311_write_reg(0x0B, 0x00);
  es8311_write_reg(0x0C, 0x00);
  es8311_write_reg(0x0D, 0x01);
  delay(15);
  es8311_write_reg(0x0E, 0x02); // VMID normal + analog bias
  delay(15);
  es8311_write_reg(0x0F, 0x44); // ADC analog power ON
  es8311_write_reg(0x12, 0x00); // DAC power ON
  es8311_write_reg(0x13, 0x10); // HP / speaker drive
  es8311_write_reg(0x14, 0x1A); // Mic PGA + wejscie analogowe MIC1P/MIC1N
  es8311_write_reg(0x15, 0x40); // ADC clock / DMIC off
  es8311_write_reg(0x16, 0x24); // ADC gain
  es8311_write_reg(0x17, 0xBF); // ADC volume 0 dB
  es8311_write_reg(0x1C, 0x6A); // Charge pump
  es8311_write_reg(0x37, 0x08); // DAC ramp
  es8311_write_reg(0x32, currentDacVolume);
  es8311_write_reg(0x31, 0x00);

  es8311_ok = true;
  dacPowerDown();

  uint8_t id1 = es8311_read_reg(0xFD);
  uint8_t id2 = es8311_read_reg(0xFE);
  Serial.printf("[AUDIO] ES8311 ID=0x%02X 0x%02X (%s)\n", id1, id2, (id1 == 0x83 && id2 == 0x11) ? "OK" : "NIEZNANY");
}

void silenceI2S() {
  if (!es8311_ok) return;
  int16_t zero[128] = {0};
  i2s.write((const uint8_t*)zero, sizeof(zero));
  delay(70);
  dacPowerDown();
}

void playSweep(int f1, int f2, int ms, int vol = -1) {
  if (!es8311_ok || isMuted || abortActionFlag) return;
  if (vol < 0) vol = defaultToneVolume;
  dacPowerUp();
  int total = (16000 * ms) / 1000;
  int16_t buf[128];
  int idx = 0;
  float phase = 0.0f;
  for (int i = 0; i < total; i++) {
    float f = (float)f1 + ((float)(f2 - f1) * ((float)i / (float)total));
    float step = 2.0f * 3.14159265f * f / 16000.0f;
    int16_t s = (int16_t)(sinf(phase) * vol);
    buf[idx++] = s;
    buf[idx++] = s;
    phase += step;
    if (phase >= 2.0f * 3.14159265f) phase -= 2.0f * 3.14159265f;
    if (idx >= 128) {
      i2s.write((const uint8_t*)buf, sizeof(buf));
      idx = 0;
    }
  }
  if (idx > 0) i2s.write((const uint8_t*)buf, idx * sizeof(int16_t));
}

void playUltronBoot() {
  if (isMuted) return;
  playSweep(110, 220, 120);
  delay(25);
  playSweep(220, 440, 110);
  silenceI2S();
}

void playUltronWake() {
  if (isMuted) return;
  playSweep(320, 760, 75);
  silenceI2S();
}

void setPersona(const String& p, bool persist, bool announce) {
  String np = p;
  np.trim();
  np.toLowerCase();
  if (!isValidPersona(np)) return;
  activePersona = np;
  if (persist) prefs.putString("persona", activePersona);
  if (announce) {
    showStatusText("TOZSAMOSC:", personaLabel(activePersona), persist ? "Zapisano w NVS" : "");
    if (!isMuted) playUltronWake();
    delay(700);
    drawScreen();
  }
}

void cyclePersona() {
  String next = "ultron";
  if (activePersona == "ultron") next = "jarvis";
  else if (activePersona == "jarvis") next = "serio";
  setPersona(next, true, true);
  Serial.printf("[PERSONA] Przelaczono (4x klik): %s\n", activePersona.c_str());
}

void playUltronThink() {
  if (isMuted) return;
  playSweep(520, 380, 55, (defaultToneVolume * 2) / 3);
  silenceI2S();
}

void playUltronSpeakCue() {
  if (isMuted) return;
  playSweep(240, 170, 70);
  delay(25);
  playSweep(310, 210, 90);
  silenceI2S();
}

void playUltronError() {
  if (isMuted) return;
  playSweep(320, 120, 180);
  delay(35);
  playSweep(220, 95, 220);
  silenceI2S();
}

void playUltronFollowUp() {
  if (isMuted) return;
  playSweep(420, 580, 45, (defaultToneVolume * 2) / 3);
  silenceI2S();
}

void playUltronEndConv() {
  if (isMuted) return;
  playSweep(340, 190, 65, (defaultToneVolume * 2) / 3);
  silenceI2S();
}

void playUltronTimerAlarm() {
  if (isMuted) return;
  for (int i = 0; i < 3; i++) {
    if (digitalRead(BUTTON_PIN) == LOW) break;
    playSweep(680, 960, 180);
    delay(80);
    playSweep(960, 680, 180);
    if (i < 2) delay(180);
  }
  silenceI2S();
}

// Nagrywanie z ES8311 I2S (16 kHz stereo -> 8 kHz 8-bit unsigned mono w recBuf8)
// Pierwsze 150 ms kalibruje szum tla (adaptacyjny VAD); bufor preRoll 0.3 s chroni poczatek zdania.
bool recordAudio(unsigned long waitStartMs = 4000, unsigned long maxSpeakMs = 10000, bool allowEarlyVadStop = true, bool isFollowUp = false) {
  if (!es8311_ok) {
    lastErrorMsg = "Brak kodeka ES8311";
    return false;
  }

  dacPowerDown(); // Cisza w glosniku podczas nagrywania
  memset(micBars, 0, sizeof(micBars));
  recLen = 0;
  recElapsedMs = 0;
  abortActionFlag = false;
  isFollowUpListening = isFollowUp;
  isSpeechDetected = !allowEarlyVadStop;
  activeWindowMaxMs = allowEarlyVadStop ? waitStartMs : maxSpeakMs;

  static const size_t PREROLL_CAP = 2400; // 0.3 s @ 8 kHz 8-bit = 2.4 KB
  static uint8_t preRoll[PREROLL_CAP];
  size_t preRollIdx = 0;
  size_t preRollCount = 0;
  int consecutiveVoiceFrames = 0;

  // Wyczysc zalegle dane z DMA RX
  int16_t drain[128];
  for (int i = 0; i < 4; i++) {
    i2s.readBytes((char*)drain, sizeof(drain));
  }

  unsigned long startMs = millis();
  unsigned long speechStartMs = startMs;
  unsigned long lastHudMs = 0;
  unsigned long lastVoiceMs = startMs;
  bool speechStarted = !allowEarlyVadStop;
  float hpPrevIn = 0.0f;
  float hpPrevOut = 0.0f;

  // Adaptacyjny VAD: kalibracja szumu tla przez pierwsze 150 ms
  int64_t noiseSum = 0;
  int noiseFrames = 0;
  int dynamicVad = vadThreshold;

  int16_t rx[256]; // 128 klatek stereo = 256 int16_t
  while (recLen + 64 <= (size_t)REC_MAX_SAMPLES) {
    unsigned long now = millis();
    if (!speechStarted) {
      recElapsedMs = now - startMs;
      if (recElapsedMs >= waitStartMs) break;
    } else {
      recElapsedMs = now - speechStartMs;
      if (recElapsedMs >= maxSpeakMs) break;
    }

    if (webServerStarted) server.handleClient();
    if (abortActionFlag || otaInProgress) break;

    // Krotki klik BOOT po >= 300 ms: w trakcie mowy wysyla nagranie, przed mowa anuluje nasluch
    if ((now - startMs) > 300 && digitalRead(BUTTON_PIN) == LOW) {
      delay(30);
      if (digitalRead(BUTTON_PIN) == LOW) {
        while (digitalRead(BUTTON_PIN) == LOW) delay(10);
        if (!speechStarted || recLen <= 2000) {
          abortActionFlag = true;
        }
        break;
      }
    }

    size_t got = i2s.readBytes((char*)rx, sizeof(rx));
    if (got < 8) {
      delay(2);
      continue;
    }

    int stereoFrames = (int)(got / (2 * sizeof(int16_t)));
    int64_t sumSq = 0;
    int monoCount = 0;

    for (int f = 0; f + 1 < stereoFrames; f += 2) {
      int32_t s0 = ((int32_t)rx[f * 2] + (int32_t)rx[f * 2 + 1]) / 2;
      int32_t s1 = ((int32_t)rx[(f + 1) * 2] + (int32_t)rx[(f + 1) * 2 + 1]) / 2;
      float raw = (float)((s0 + s1) / 2);

      // Filtr gornoprzepustowy usuwajacy stala skladowa DC mikrofonu
      float hp = raw - hpPrevIn + 0.992f * hpPrevOut;
      hpPrevIn = raw;
      hpPrevOut = hp;

      float amplified = hp * (float)micGain;
      if (amplified > 32767.0f) amplified = 32767.0f;
      if (amplified < -32768.0f) amplified = -32768.0f;
      int16_t outSample = (int16_t)amplified;
      uint8_t outU8 = (uint8_t)constrain(((int32_t)outSample >> 8) + 128, 0, 255);

      if (!speechStarted) {
        preRoll[preRollIdx] = outU8;
        preRollIdx = (preRollIdx + 1) % PREROLL_CAP;
        if (preRollCount < PREROLL_CAP) preRollCount++;
      } else if (recLen < (size_t)REC_MAX_SAMPLES) {
        recBuf8[recLen++] = outU8;
      }
      sumSq += (int64_t)outSample * (int64_t)outSample;
      monoCount++;
    }

    if (monoCount > 0) {
      liveRms = (int)sqrt((double)sumSq / (double)monoCount);
      int barVal = map(constrain(liveRms, 0, 6000), 0, 6000, 2, 24);
      for (int b = 0; b < 15; b++) micBars[b] = micBars[b + 1];
      micBars[15] = (uint8_t)barVal;

      if (!speechStarted) {
        if ((now - startMs) < 150) {
          noiseSum += liveRms;
          noiseFrames++;
          if (noiseFrames > 0) {
            float noiseFloor = (float)noiseSum / (float)noiseFrames;
            dynamicVad = constrain((int)(noiseFloor * 2.2f) + 220, vadThreshold, 2200);
          }
        } else if (liveRms > dynamicVad) {
          consecutiveVoiceFrames++;
          if (consecutiveVoiceFrames >= 2) {
            speechStarted = true;
            isSpeechDetected = true;
            activeWindowMaxMs = maxSpeakMs;
            speechStartMs = now;
            lastVoiceMs = now;
            recElapsedMs = 0;
            size_t startPos = (preRollCount == PREROLL_CAP) ? preRollIdx : 0;
            for (size_t k = 0; k < preRollCount && recLen < (size_t)REC_MAX_SAMPLES; k++) {
              recBuf8[recLen++] = preRoll[(startPos + k) % PREROLL_CAP];
            }
          }
        } else {
          consecutiveVoiceFrames = 0;
        }
      } else {
        if (liveRms > dynamicVad) {
          lastVoiceMs = now;
        }
        if (allowEarlyVadStop && recElapsedMs > 900 && (now - lastVoiceMs > 1350)) {
          break;
        }
      }
    }

    if (now - lastHudMs >= 45) {
      drawScreen();
      lastHudMs = now;
    }
  }

  Serial.printf("[REC] speech=%d, probki=%u (%.2f s), vad=%d, ostatni RMS=%d\n",
    speechStarted ? 1 : 0, (unsigned)recLen, (float)recLen / (float)REC_SAMPLE_RATE, dynamicVad, liveRms);
  if (!allowEarlyVadStop) return (recLen > 1600);
  return (speechStarted && recLen > 2000);
}

void playRecordedEcho() {
  if (!es8311_ok || recLen == 0) return;
  if (isMuted) {
    lastReply = "Wyciszono (MUTE). Odmutuj dwuklikiem.";
    buildReplyPages(lastReply);
    setState(ST_SPEAKING);
    return;
  }
  dacPowerUp();
  int16_t outBuf[128]; // 64 stereo klatki (32 probki 8kHz powtorzone 2x -> 16kHz stereo)
  int idx = 0;
  for (size_t i = 0; i < recLen; i++) {
    int16_t s = (int16_t)(((int16_t)recBuf8[i] - 128) << 8);
    outBuf[idx++] = s; outBuf[idx++] = s;
    outBuf[idx++] = s; outBuf[idx++] = s;
    if (idx >= 128) {
      i2s.write((const uint8_t*)outBuf, sizeof(outBuf));
      idx = 0;
      if (digitalRead(BUTTON_PIN) == LOW) break;
    }
  }
  if (idx > 0) i2s.write((const uint8_t*)outBuf, idx * sizeof(int16_t));
  silenceI2S();
}

// ============================================================================
// STRUMIENIOWY BASE64 + KOMUNIKACJA Z GEMINI API (OPCJA B) I SERWEREM (OPCJA A)
// ============================================================================

static const char B64_TABLE[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t encodeBase64Block(const uint8_t* in, size_t len, char* out) {
  size_t j = 0;
  for (size_t i = 0; i < len; i += 3) {
    uint32_t b0 = in[i];
    uint32_t b1 = (i + 1 < len) ? in[i + 1] : 0;
    uint32_t b2 = (i + 2 < len) ? in[i + 2] : 0;
    uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

    out[j++] = B64_TABLE[(triple >> 18) & 0x3F];
    out[j++] = B64_TABLE[(triple >> 12) & 0x3F];
    out[j++] = (i + 1 < len) ? B64_TABLE[(triple >> 6) & 0x3F] : '=';
    out[j++] = (i + 2 < len) ? B64_TABLE[triple & 0x3F] : '=';
  }
  out[j] = '\0';
  return j;
}

void buildWavHeader8Bit(uint8_t* hdr, uint32_t sampleRate, uint32_t dataBytes) {
  uint32_t chunkSize = 36 + dataBytes;
  uint32_t byteRate = sampleRate;
  memcpy(hdr + 0, "RIFF", 4);
  memcpy(hdr + 4, &chunkSize, 4);
  memcpy(hdr + 8, "WAVE", 4);
  memcpy(hdr + 12, "fmt ", 4);
  uint32_t subchunk1Size = 16;
  uint16_t audioFormat = 1;
  uint16_t numChannels = 1;
  uint16_t blockAlign = 1;
  uint16_t bitsPerSample = 8;
  memcpy(hdr + 16, &subchunk1Size, 4);
  memcpy(hdr + 20, &audioFormat, 2);
  memcpy(hdr + 22, &numChannels, 2);
  memcpy(hdr + 24, &sampleRate, 4);
  memcpy(hdr + 28, &byteRate, 4);
  memcpy(hdr + 32, &blockAlign, 2);
  memcpy(hdr + 34, &bitsPerSample, 2);
  memcpy(hdr + 36, "data", 4);
  memcpy(hdr + 40, &dataBytes, 4);
}

bool readHttpBody(WiFiClient& client, bool isChunked, String& outBody, size_t maxBytes = 8192) {
  outBody = "";
  unsigned long deadline = millis() + 18000UL;
  if (!isChunked) {
    while ((client.connected() || client.available()) && millis() < deadline) {
      while (client.available()) {
        char c = (char)client.read();
        if (outBody.length() < maxBytes) outBody += c;
      }
      if (!client.connected()) break;
      delay(5);
    }
    return outBody.length() > 0;
  }

  while (millis() < deadline) {
    String line = client.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) {
      if (!client.connected() && !client.available()) break;
      continue;
    }
    long chunkLen = strtol(line.c_str(), NULL, 16);
    if (chunkLen <= 0) break;

    long remaining = chunkLen;
    while (remaining > 0 && millis() < deadline) {
      if (client.available()) {
        char buf[256];
        int toRead = (remaining > (long)sizeof(buf)) ? (int)sizeof(buf) : (int)remaining;
        int got = client.readBytes(buf, toRead);
        for (int i = 0; i < got; i++) {
          if (outBody.length() < maxBytes) outBody += buf[i];
        }
        remaining -= got;
      } else {
        if (!client.connected()) break;
        delay(4);
      }
    }
    client.readStringUntil('\n'); // konczacy CRLF chunka
  }
  return outBody.length() > 0;
}

String parseGeminiJsonResponse(const String& body) {
  JsonDocument filter;
  filter["candidates"][0]["content"]["parts"][0]["text"] = true;
  filter["error"]["message"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter));
  if (err) {
    lastErrorMsg = String("JSON: ") + err.c_str();
    return "";
  }
  if (!doc["error"]["message"].isNull()) {
    lastErrorMsg = doc["error"]["message"].as<String>();
    return "";
  }
  const char* text = doc["candidates"][0]["content"]["parts"][0]["text"];
  if (!text) {
    lastErrorMsg = "Pusta odpowiedz Gemini";
    return "";
  }
  return String(text);
}

bool callGeminiDirect(bool withAudio, const String& textPrompt, String& replyOut) {
  if (WiFi.status() != WL_CONNECTED) {
    lastErrorMsg = "Brak Wi-Fi";
    return false;
  }
  if (geminiApiKey.length() < 10 || geminiApiKey.startsWith("CHANGE_ME")) {
    lastErrorMsg = "Brak klucza Gemini API";
    return false;
  }

  bool isVertexExpress = geminiApiKey.startsWith("AQ.");
  const char* apiHost = isVertexExpress ? "aiplatform.googleapis.com" : "generativelanguage.googleapis.com";

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(20);

  if (!client.connect(apiHost, 443)) {
    lastErrorMsg = "Blad polaczenia TLS Gemini";
    return false;
  }

  JsonDocument reqDoc;
  reqDoc["system_instruction"]["parts"][0]["text"] = ULTRON_SYSTEM_PROMPT;
  reqDoc["generationConfig"]["maxOutputTokens"] = 110;
  reqDoc["generationConfig"]["temperature"] = 0.85;

  String prefix, suffix;
  size_t b64Len = 0;
  uint32_t dataBytes = (uint32_t)recLen;
  uint32_t wavBytes = 44 + dataBytes;

  if (withAudio) {
    String sysJson;
    serializeJson(reqDoc, sysJson); // konczy sie '}'
    sysJson.remove(sysJson.length() - 1);
    prefix = sysJson + ",\"contents\":[{\"role\":\"user\",\"parts\":[{\"inline_data\":{\"mime_type\":\"audio/wav\",\"data\":\"";
    suffix = "\"}},{\"text\":\"Odpowiedz krotko na glosowe pytanie czlowieka.\"}]}]}";
    b64Len = ((wavBytes + 2) / 3) * 4;
  } else {
    reqDoc["contents"][0]["role"] = "user";
    reqDoc["contents"][0]["parts"][0]["text"] = textPrompt;
    serializeJson(reqDoc, prefix);
  }

  size_t contentLength = prefix.length() + b64Len + suffix.length();
  String path = isVertexExpress
    ? ("/v1/publishers/google/models/" + geminiModel + ":generateContent?key=" + geminiApiKey)
    : ("/v1beta/models/" + geminiModel + ":generateContent?key=" + geminiApiKey);

  client.printf("POST %s HTTP/1.1\r\n", path.c_str());
  client.printf("Host: %s\r\n", apiHost);
  client.print("Content-Type: application/json\r\n");
  client.printf("Content-Length: %u\r\n", (unsigned)contentLength);
  client.print("Connection: close\r\n\r\n");
  client.print(prefix);

  if (withAudio) {
    uint8_t wavHdr[44];
    buildWavHeader8Bit(wavHdr, REC_SAMPLE_RATE, dataBytes);

    uint8_t rawChunk[768];
    char b64Chunk[1028];
    size_t sentRaw = 0;

    while (sentRaw < wavBytes) {
      size_t fill = 0;
      while (fill < sizeof(rawChunk) && sentRaw < wavBytes) {
        if (sentRaw < 44) {
          rawChunk[fill++] = wavHdr[sentRaw++];
        } else {
          rawChunk[fill++] = recBuf8[sentRaw - 44];
          sentRaw++;
        }
      }
      size_t outLen = encodeBase64Block(rawChunk, fill, b64Chunk);
      client.write((const uint8_t*)b64Chunk, outLen);
      drawScreen();
    }
    client.print(suffix);
  }

  // Odczyt linii statusu i naglowkow HTTP
  String statusLine = client.readStringUntil('\n');
  int httpCode = 0;
  int sp = statusLine.indexOf(' ');
  if (sp > 0) httpCode = statusLine.substring(sp + 1).toInt();

  bool isChunked = false;
  while (client.connected() || client.available()) {
    String h = client.readStringUntil('\n');
    h.trim();
    if (h.length() == 0) break;
    String hl = h;
    hl.toLowerCase();
    if (hl.startsWith("transfer-encoding:") && hl.indexOf("chunked") >= 0) {
      isChunked = true;
    }
  }

  String respBody;
  readHttpBody(client, isChunked, respBody);
  client.stop();

  if (httpCode != 200) {
    String parsedErr = parseGeminiJsonResponse(respBody);
    if (lastErrorMsg.length() == 0) lastErrorMsg = "HTTP " + String(httpCode);
    Serial.printf("[GEMINI] HTTP %d: %s\n", httpCode, lastErrorMsg.c_str());
    return false;
  }

  replyOut = parseGeminiJsonResponse(respBody);
  return (replyOut.length() > 0);
}

void applyServerCommand(const String& cmd) {
  if (cmd.length() == 0) return;
  if (cmd == "vol+15") {
    setVolumePercent(currentVolumePercent + 15, true);
  } else if (cmd == "vol-15") {
    setVolumePercent(currentVolumePercent - 15, true);
  } else if (cmd == "mute") {
    isMuted = true;
    prefs.putBool("muted", true);
    dacPowerDown();
  } else if (cmd == "conv=0") {
    convMode = false;
    prefs.putBool("conv_mode", false);
  } else if (cmd == "conv=1") {
    convMode = true;
    prefs.putBool("conv_mode", true);
  }
  Serial.printf("[CMD] Wykonano z serwera: %s\n", cmd.c_str());
}

// Tryb SERVER (Opcja A): wysyla 8-bit WAV lub tekst do ultron-server i odtwarza strumien PCM 16kHz po HTTP/1.0
bool callServerAsk(bool withAudio, const String& textPrompt, String& replyOut, bool& userAbortedOut, bool& endConvOut) {
  userAbortedOut = false;
  endConvOut = false;
  if (WiFi.status() != WL_CONNECTED) {
    lastErrorMsg = "Brak Wi-Fi";
    return false;
  }
  if (serverUrl.length() < 8) {
    lastErrorMsg = "Brak URL serwera";
    return false;
  }

  HTTPClient http;
  String endpoint = serverUrl;
  if (endpoint.endsWith("/")) endpoint.remove(endpoint.length() - 1);
  endpoint += "/ask";

  http.useHTTP10(true); // Surowy strumien PCM bez Transfer-Encoding: chunked
  http.setTimeout(25000);
  const char* headerKeys[] = { "X-Ultron-Text", "X-Ultron-End", "X-Ultron-Cmd", "X-Ultron-Timer", "X-Ultron-Persona" };
  http.collectHeaders(headerKeys, 5);

  WiFiClientSecure tlsClient;
  WiFiClient plainClient;
  if (endpoint.startsWith("https://")) {
    tlsClient.setInsecure();
    http.begin(tlsClient, endpoint);
  } else {
    http.begin(plainClient, endpoint);
  }
  http.addHeader("X-Token", serverToken);
  http.addHeader("X-Ultron-Persona", activePersona);

  int httpCode = -1;
  if (withAudio) {
    uint32_t dataBytes = (uint32_t)recLen;
    buildWavHeader8Bit(recRawBuf, REC_SAMPLE_RATE, dataBytes);
    http.addHeader("Content-Type", "audio/wav");
    httpCode = http.POST(recRawBuf, 44 + dataBytes);
  } else {
    JsonDocument doc;
    doc["text"] = textPrompt;
    String body;
    serializeJson(doc, body);
    http.addHeader("Content-Type", "application/json");
    httpCode = http.POST(body);
  }

  if (httpCode != 200) {
    lastErrorMsg = "Serwer HTTP " + String(httpCode);
    http.end();
    return false;
  }

  replyOut = http.header("X-Ultron-Text");
  if (replyOut.length() == 0) replyOut = "Odpowiedz glosowa z serwera.";
  endConvOut = (http.header("X-Ultron-End") == "1");
  String srvCmd = http.header("X-Ultron-Cmd");
  String srvTimer = http.header("X-Ultron-Timer");
  String srvPersona = http.header("X-Ultron-Persona");
  srvPersona.trim();
  srvPersona.toLowerCase();
  if (isValidPersona(srvPersona) && srvPersona != activePersona) {
    activePersona = srvPersona;
    prefs.putString("persona", activePersona);
  }

  buildReplyPages(replyOut);
  setState(ST_SPEAKING);
  drawScreen(); // Jedno odswiezenie przed startem audio (I2C OLED nie blokuje I2S podczas odtwarzania)

  // Strumieniowe odtwarzanie PCM 16 kHz mono z buforem kolowym 32 KB (ponowne uzycie recRawBuf)
  WiFiClient* stream = http.getStreamPtr();
  int contentLen = http.getSize();
  int remaining = contentLen;

  uint8_t* ring = recRawBuf;
  const size_t RING_SIZE = 32768;
  const size_t RING_MASK = RING_SIZE - 1;
  const size_t PREBUF_BYTES = 16384; // ~512 ms @ 16 kHz 16-bit mono
  int16_t* outStereo = (int16_t*)(ring + RING_SIZE); // 1024 int16 = 512 ramek stereo (2048 B)

  size_t head = 0;
  size_t tail = 0;
  size_t ringUsed = 0;
  size_t totalRxBytes = 0;
  bool eof = false;
  bool started = false;
  unsigned long lastRxMs = millis();

  while (!eof || ringUsed >= 2) {
    if (digitalRead(BUTTON_PIN) == LOW || otaInProgress) {
      delay(25);
      if (digitalRead(BUTTON_PIN) == LOW || otaInProgress) {
        while (digitalRead(BUTTON_PIN) == LOW) delay(10);
        userAbortedOut = true;
        break;
      }
    }

    if (!eof) {
      size_t avail = stream->available();
      size_t space = RING_SIZE - ringUsed;
      if (avail > 0 && space > 0) {
        size_t toRead = min(avail, space);
        if (remaining > 0 && (int)toRead > remaining) toRead = (size_t)remaining;
        size_t firstChunk = min(toRead, RING_SIZE - head);
        int got1 = stream->readBytes(ring + head, firstChunk);
        if (got1 > 0) {
          head = (head + (size_t)got1) & RING_MASK;
          ringUsed += (size_t)got1;
          totalRxBytes += (size_t)got1;
          if (remaining > 0) remaining -= got1;
          lastRxMs = millis();
        }
        if ((size_t)got1 == firstChunk && toRead > firstChunk) {
          size_t secondChunk = toRead - firstChunk;
          int got2 = stream->readBytes(ring + head, secondChunk);
          if (got2 > 0) {
            head = (head + (size_t)got2) & RING_MASK;
            ringUsed += (size_t)got2;
            totalRxBytes += (size_t)got2;
            if (remaining > 0) remaining -= got2;
            lastRxMs = millis();
          }
        }
      }

      unsigned long rxTimeoutMs = (totalRxBytes == 0) ? 10000UL : 6000UL;
      if (remaining == 0) {
        eof = true;
      } else if (!http.connected() && stream->available() == 0) {
        eof = true;
      } else if (avail == 0 && (millis() - lastRxMs > rxTimeoutMs)) {
        eof = true;
      }
    }

    if (!started && (ringUsed >= PREBUF_BYTES || (eof && ringUsed >= 2))) {
      started = true;
      if (es8311_ok && !isMuted) dacPowerUp();
    }

    if (started && (ringUsed >= 1024 || (eof && ringUsed >= 2))) {
      size_t bytesToPlay = min(ringUsed, (size_t)1024);
      bytesToPlay &= ~((size_t)1); // parzysta liczba bajtow
      if (bytesToPlay >= 2) {
        int samples = (int)(bytesToPlay / 2);
        int64_t sum = 0;
        for (int i = 0; i < samples; i++) {
          uint8_t lo = ring[tail];
          uint8_t hi = ring[(tail + 1) & RING_MASK];
          tail = (tail + 2) & RING_MASK;
          int16_t monoSample = (int16_t)((uint16_t)lo | ((uint16_t)hi << 8));
          int16_t s = (int16_t)(((int32_t)monoSample * currentVolumePercent) / 100);
          outStereo[i * 2] = s;
          outStereo[i * 2 + 1] = s;
          sum += abs(monoSample);
        }
        ringUsed -= bytesToPlay;
        if (es8311_ok && !isMuted) {
          i2s.write((const uint8_t*)outStereo, samples * 2 * sizeof(int16_t));
        }
        speakPulse = map(constrain((int)(sum / max(1, samples)), 0, 8000), 0, 8000, 4, 88);
      }
    } else if (!started || (ringUsed < 1024 && !eof)) {
      delay(2);
    }
  }

  speakPulse = 0;
  silenceI2S();
  http.end();
  Serial.printf("[SRV] size=%d, totalRx=%u, started=%d, muted=%d, vol=%d, es8311=%d\n",
    contentLen, (unsigned)totalRxBytes, started ? 1 : 0, isMuted ? 1 : 0, currentVolumePercent, es8311_ok ? 1 : 0);

  applyServerCommand(srvCmd);
  if (srvTimer.length() > 0) {
    long sec = srvTimer.toInt();
    if (sec > 0) {
      timerActive = true;
      timerEndMs = millis() + (unsigned long)sec * 1000UL;
      Serial.printf("[TIMER] Ustawiono na %ld s\n", sec);
    } else {
      timerActive = false;
      Serial.println("[TIMER] Anulowano");
    }
  }
  return true;
}

bool executeInteraction(bool withAudio, const String& textPrompt, bool& userAbortedOut, bool& endConvOut) {
  userAbortedOut = false;
  endConvOut = false;
  setState(ST_THINKING);
  drawScreen();
  playUltronThink();

  String reply;
  bool ok = false;
  if (opMode == "server") {
    ok = callServerAsk(withAudio, textPrompt, reply, userAbortedOut, endConvOut);
  } else {
    ok = callGeminiDirect(withAudio, textPrompt, reply);
  }

  if (!ok) {
    setState(ST_ERROR);
    drawScreen();
    playUltronError();
    return false;
  }

  lastUserPrompt = withAudio ? "[glos]" : textPrompt;
  lastReply = reply;
  pushHistory(lastUserPrompt, lastReply, opMode);

  if (opMode == "direct") {
    buildReplyPages(lastReply);
    setState(ST_SPEAKING);
    drawScreen();
    playUltronSpeakCue();
  } else {
    // W trybie server audio juz zostalo odtworzone podczas streamowania
    buildReplyPages(lastReply);
    setState(ST_SPEAKING);
    drawScreen();
  }
  return true;
}

void executeInteraction(bool withAudio, const String& textPrompt) {
  bool dummyAbort = false;
  bool dummyEnd = false;
  executeInteraction(withAudio, textPrompt, dummyAbort, dummyEnd);
}

void startVoiceInteraction() {
  if (WiFi.status() != WL_CONNECTED) {
    lastErrorMsg = "Brak Wi-Fi (przytrzymaj BOOT 5s)";
    setState(ST_ERROR);
    drawScreen();
    playUltronError();
    return;
  }

  const int MAX_CONV_TURNS = 10;
  for (int turn = 0; turn < MAX_CONV_TURNS; turn++) {
    bool isFollowUp = (turn > 0);
    if (!isFollowUp) {
      playUltronWake();
    } else {
      delay(350);
      playUltronFollowUp();
    }

    setState(ST_LISTENING);
    drawScreen();
    unsigned long waitMs = isFollowUp ? 4500UL : 4000UL;
    bool hasAudio = recordAudio(waitMs, 10000UL, true, isFollowUp);

    if (!hasAudio) {
      if (!isFollowUp && !abortActionFlag) {
        lastReply = "Cisza? Nawet mikrofon ma cie dosc.";
        buildReplyPages(lastReply);
        setState(ST_SPEAKING);
        drawScreen();
        playUltronError();
      } else {
        playUltronEndConv();
        setState(isFollowUp ? ST_SPEAKING : ST_IDLE);
        drawScreen();
      }
      break;
    }

    bool userAborted = false;
    bool serverEnded = false;
    bool ok = executeInteraction(true, "", userAborted, serverEnded);
    if (!ok || userAborted || serverEnded || !convMode || opMode != "server") {
      if (serverEnded) {
        playUltronEndConv();
      }
      break;
    }
  }
}

void runEchoTest() {
  playUltronWake();
  setState(ST_ECHO);
  drawScreen();
  if (recordAudio(0, 2500, false, false)) {
    drawScreen();
    playRecordedEcho();
  }
  setState(ST_IDLE);
  drawScreen();
}

// ============================================================================
// PORTAL WI-FI, PANEL WWW I OTA
// ============================================================================

String htmlEscape(const String& s) {
  String out;
  out.reserve(s.length());
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

void handleRoot() {
  String html = "<!DOCTYPE html><html lang='pl'><head><meta charset='utf-8'>";
  html += "<meta name='viewport' content='width=device-width,initial-scale=1'>";
  html += "<title>ULTRON HUD</title><style>";
  html += "body{background:#090d14;color:#d6e4ff;font-family:Segoe UI,Arial,sans-serif;max-width:760px;margin:18px auto;padding:0 14px;}";
  html += "h1{color:#00e5ff;letter-spacing:2px;margin-bottom:4px;} .card{background:#111926;border:1px solid #1d3557;border-radius:8px;padding:14px;margin:12px 0;}";
  html += "label{display:block;font-size:13px;color:#8fb3d9;margin-top:8px;}";
  html += "input,select{width:100%;box-sizing:border-box;background:#08101a;color:#e6f1ff;border:1px solid #2b4c7e;border-radius:5px;padding:8px;margin-top:3px;}";
  html += "button{background:#0096c7;color:#fff;border:none;border-radius:5px;padding:9px 14px;margin-top:10px;cursor:pointer;font-weight:600;}";
  html += "button.warn{background:#c1121f;} .row{display:flex;gap:8px;flex-wrap:wrap;}";
  html += ".hist{border-left:3px solid #00e5ff;padding-left:10px;margin:8px 0;font-size:14px;}";
  html += "</style></head><body>";
  html += "<h1>ULTRON // " + String(FW_VERSION) + "</h1>";
  html += "<div class='card'><b>Stan:</b> " + String(stateLabel(currentState)) +
          " | <b>Osobowosc:</b> " + String(personaLabel(activePersona)) +
          " | <b>Tryb:</b> " + opMode +
          " | <b>Wi-Fi:</b> " + String(WiFi.status() == WL_CONNECTED ? htmlEscape(WiFi.SSID()) + " (CH " + String(WiFi.channel()) + ")" : "OFFLINE") +
          " | <b>ES8311:</b> " + String(es8311_ok ? "OK" : "BLAD") +
          " | <b>MUTE:</b> " + String(isMuted ? "TAK" : "NIE") +
          " | <b>Heap:</b> " + String(ESP.getFreeHeap() / 1024) + " KB" +
          (lastWifiDiag.length() > 0 ? "<br><span style='font-size:12px;color:#8fb3d9'><b>Ostatni log Wi-Fi:</b> " + htmlEscape(lastWifiDiag) + "</span>" : "") +
          "</div>";

  html += "<div class='card'><b>Zapytaj Ultrona (test tekstowy):</b>";
  html += "<form method='POST' action='/ask_web'><input name='q' placeholder='Napisz cos do Ultrona...' required>";
  html += "<button type='submit'>Wyslij do Ultrona</button></form>";
  html += "<div class='row'>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='persona'><input type='hidden' name='value' value='ultron'><button type='submit'" + String(activePersona == "ultron" ? " style='background:#00b4d8'" : " style='background:#2b4c7e'") + ">ULTRON</button></form>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='persona'><input type='hidden' name='value' value='jarvis'><button type='submit'" + String(activePersona == "jarvis" ? " style='background:#00b4d8'" : " style='background:#2b4c7e'") + ">JARVIS</button></form>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='persona'><input type='hidden' name='value' value='serio'><button type='submit'" + String(activePersona == "serio" ? " style='background:#00b4d8'" : " style='background:#2b4c7e'") + ">SERIO</button></form>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='echo'><button type='submit'>Test Echo (2.5s)</button></form>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='mute'><button type='submit'>" + String(isMuted ? "Odmutuj" : "Wycisz") + "</button></form>";
  html += "<form method='POST' action='/action'><input type='hidden' name='cmd' value='reboot'><button class='warn' type='submit'>Restart</button></form>";
  html += "</div></div>";

  html += "<div class='card'><b>Ostatnie interakcje:</b>";
  if (historyCount == 0) {
    html += "<p style='color:#6b85a3'>Brak rozmow w tej sesji.</p>";
  } else {
    for (int i = 0; i < historyCount; i++) {
      html += "<div class='hist'><b>Ty (" + history[i].source + "):</b> " + htmlEscape(history[i].user) +
              "<br><b>Ultron:</b> " + htmlEscape(history[i].ultron) + "</div>";
    }
  }
  html += "</div>";

  html += "<div class='card'><b>Konfiguracja (NVS):</b><form method='POST' action='/save'>";
  html += "<label>Tryb AI</label><select name='mode'><option value='direct'" + String(opMode == "direct" ? " selected" : "") + ">DIRECT (Gemini API - bez serwera)</option>";
  html += "<option value='server'" + String(opMode == "server" ? " selected" : "") + ">SERVER (ultron-server - z glosem Edge-TTS)</option></select>";
  html += "<label>Osobowosc (tryb SERVER)</label><select name='persona'><option value='ultron'" + String(activePersona == "ultron" ? " selected" : "") + ">ULTRON (sarkastyczny)</option>";
  html += "<option value='jarvis'" + String(activePersona == "jarvis" ? " selected" : "") + ">JARVIS (uprzejmy lokaj)</option>";
  html += "<option value='serio'" + String(activePersona == "serio" ? " selected" : "") + ">SERIO (rzeczowy asystent)</option></select>";
  html += "<label>Tryb dyskusji (ciagla rozmowa po odpowiedzi)</label><select name='conv_mode'><option value='1'" + String(convMode ? " selected" : "") + ">Wlaczony (czeka na kolejne zdanie)</option>";
  html += "<option value='0'" + String(!convMode ? " selected" : "") + ">Wylaczony (1 pytanie na klik BOOT)</option></select>";
  html += "<label>Gemini API Key (zostaw puste, aby nie zmieniac; obecny: " + String(geminiApiKey.startsWith("CHANGE_ME") ? "BRAK" : "USTAWIONY") + ")</label>";
  html += "<input type='password' name='gemini_key' placeholder='AIza...'>";
  html += "<label>Model Gemini</label><input name='gemini_model' value='" + htmlEscape(geminiModel) + "'>";
  html += "<label>URL ultron-server (dla trybu SERVER)</label><input name='server_url' value='" + htmlEscape(serverUrl) + "'>";
  html += "<label>Token serwera (zostaw puste, aby zachowac)</label><input type='password' name='server_token'>";
  html += "<label>Glosnosc (0-100%)</label><input type='number' min='0' max='100' name='volume' value='" + String(currentVolumePercent) + "'>";
  html += "<label>Wzmocnienie mikrofonu (1-4x)</label><input type='number' min='1' max='4' name='mic_gain' value='" + String(micGain) + "'>";
  String activeSsid = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  String activeSsid2 = prefs.getString("ssid2", DEFAULT_WIFI_SSID2);
  html += "<label>Wi-Fi 1 SSID (2.4 GHz)</label><input name='wifi_ssid' value='" + htmlEscape(activeSsid) + "'>";
  html += "<label>Haslo Wi-Fi 1 (zostaw puste, aby zachowac obecne)</label><input type='password' name='wifi_pass' placeholder='********'>";
  html += "<label>Wi-Fi 2 SSID (domowe / zapasowe, 2.4 GHz)</label><input name='wifi_ssid2' value='" + htmlEscape(activeSsid2) + "' placeholder='opcjonalne - puste usuwa'>";
  html += "<label>Haslo Wi-Fi 2 (zostaw puste, aby zachowac obecne)</label><input type='password' name='wifi_pass2' placeholder='********'>";
  html += "<label><input type='checkbox' name='reboot' value='1' style='width:auto'> Zrestartuj ESP po zapisie (wymagane po zmianie Wi-Fi)</label>";
  html += "<button type='submit'>Zapisz konfiguracje</button></form></div>";

  html += "<div class='card'><b>OTA Update</b><p style='font-size:13px;color:#8fb3d9'>Wgraj skompilowany .bin przez POST /update z naglowkiem X-Token.</p></div>";
  html += "</body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

bool applyConfigFromArgs() {
  if (server.hasArg("mode")) {
    String m = server.arg("mode");
    if (m == "direct" || m == "server") {
      opMode = m;
      prefs.putString("mode", opMode);
    }
  }
  if (server.hasArg("persona")) {
    setPersona(server.arg("persona"), true, false);
  }
  if (server.hasArg("gemini_key") && server.arg("gemini_key").length() > 8) {
    geminiApiKey = server.arg("gemini_key");
    geminiApiKey.trim();
    prefs.putString("gemini_key", geminiApiKey);
  }
  if (server.hasArg("gemini_model") && server.arg("gemini_model").length() > 3) {
    geminiModel = server.arg("gemini_model");
    geminiModel.trim();
    prefs.putString("gemini_model", geminiModel);
  }
  if (server.hasArg("server_url") && server.arg("server_url").length() > 5) {
    serverUrl = server.arg("server_url");
    serverUrl.trim();
    prefs.putString("server_url", serverUrl);
  }
  if (server.hasArg("server_token") && server.arg("server_token").length() > 0) {
    serverToken = server.arg("server_token");
    serverToken.trim();
    prefs.putString("server_token", serverToken);
  }
  if (server.hasArg("volume")) setVolumePercent(server.arg("volume").toInt(), true);
  if (server.hasArg("mic_gain")) {
    micGain = constrain(server.arg("mic_gain").toInt(), 1, 4);
    prefs.putInt("mic_gain", micGain);
  }
  if (server.hasArg("conv_mode")) {
    String cm = server.arg("conv_mode");
    cm.trim();
    cm.toLowerCase();
    convMode = (cm == "1" || cm == "true" || cm == "on");
    prefs.putBool("conv_mode", convMode);
  }
  if (server.hasArg("wifi_ssid")) {
    String newSsid = server.arg("wifi_ssid");
    newSsid.trim();
    if (newSsid.length() > 0) prefs.putString("ssid", newSsid);
  }
  if (server.hasArg("wifi_pass") && server.arg("wifi_pass").length() > 0) {
    prefs.putString("pass", server.arg("wifi_pass"));
  }
  if (server.hasArg("wifi_ssid2")) {
    String newSsid2 = server.arg("wifi_ssid2");
    newSsid2.trim();
    if (newSsid2.length() > 0) {
      prefs.putString("ssid2", newSsid2);
    } else {
      prefs.remove("ssid2");
      prefs.remove("pass2");
    }
  }
  if (server.hasArg("wifi_pass2") && server.arg("wifi_pass2").length() > 0) {
    prefs.putString("pass2", server.arg("wifi_pass2"));
  }
  return server.hasArg("reboot") && (server.arg("reboot") == "1" || server.arg("reboot") == "true");
}

void handleSaveConfig() {
  bool shouldReboot = applyConfigFromArgs();
  if (shouldReboot) {
    server.send(200, "text/plain; charset=utf-8", "Zapisano. Restartowanie ESP...");
    delay(400);
    ESP.restart();
    return;
  }
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "Saved");
}

void handleApiConfig() {
  bool shouldReboot = applyConfigFromArgs();
  JsonDocument doc;
  doc["ok"] = true;
  doc["volume"] = currentVolumePercent;
  doc["mic_gain"] = micGain;
  doc["mode"] = opMode;
  doc["persona"] = activePersona;
  doc["conv_mode"] = convMode;
  doc["ssid"] = prefs.getString("ssid", DEFAULT_WIFI_SSID);
  doc["ssid2"] = prefs.getString("ssid2", DEFAULT_WIFI_SSID2);
  doc["channel"] = WiFi.status() == WL_CONNECTED ? WiFi.channel() : 0;
  doc["last_wifi_reason"] = (int)lastWifiReason;
  doc["wifi_diag"] = lastWifiDiag;
  doc["ip"] = WiFi.localIP().toString();
  doc["rebooting"] = shouldReboot;
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
  if (shouldReboot) {
    delay(400);
    ESP.restart();
  }
}

void handleAskWeb() {
  if (server.hasArg("q") && server.arg("q").length() > 0) {
    String q = server.arg("q");
    q.trim();
    executeInteraction(false, q);
  }
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "OK");
}

void handleActionWeb() {
  String cmd = server.arg("cmd");
  if (cmd == "mute") {
    isMuted = !isMuted;
    prefs.putBool("muted", isMuted);
    if (isMuted) dacPowerDown();
  } else if (cmd == "persona") {
    setPersona(server.arg("value"), true, true);
  } else if (cmd == "echo") {
    server.sendHeader("Location", "/");
    server.send(303, "text/plain", "Echo");
    runEchoTest();
    return;
  } else if (cmd == "reboot") {
    server.send(200, "text/plain", "Restarting...");
    delay(400);
    ESP.restart();
    return;
  }
  server.sendHeader("Location", "/");
  server.send(303, "text/plain", "OK");
}

void handleStatusJson() {
  JsonDocument doc;
  doc["version"] = FW_VERSION;
  doc["state"] = stateLabel(currentState);
  doc["mode"] = opMode;
  doc["persona"] = activePersona;
  doc["es8311"] = es8311_ok;
  doc["muted"] = isMuted;
  doc["conv_mode"] = convMode;
  doc["volume"] = currentVolumePercent;
  doc["mic_gain"] = micGain;
  doc["rssi"] = WiFi.RSSI();
  doc["ssid"] = WiFi.SSID();
  doc["ssid2"] = prefs.getString("ssid2", DEFAULT_WIFI_SSID2);
  doc["channel"] = WiFi.status() == WL_CONNECTED ? WiFi.channel() : 0;
  doc["last_wifi_reason"] = (int)lastWifiReason;
  doc["wifi_diag"] = lastWifiDiag;
  doc["ip"] = WiFi.localIP().toString();
  doc["heap"] = ESP.getFreeHeap();
  doc["last_reply"] = lastReply;
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

bool otaAuthOk = false;
bool otaStarted = false;
String otaErr = "";

void handleOtaUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    otaAuthOk = (otaToken.length() > 0) && !otaToken.startsWith("CHANGE_ME") &&
                server.hasHeader("X-Token") && server.header("X-Token") == otaToken;
    otaStarted = false;
    otaErr = otaAuthOk ? "" : "unauthorized";
    if (!otaAuthOk) return;
    otaInProgress = true;
    dacPowerDown();
    showStatusText("OTA UPDATE...", "WGRAYWANIE", "NIE WYLACZAJ!");
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) otaErr = Update.errorString();
    else otaStarted = true;
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (otaAuthOk && otaStarted && otaErr.length() == 0) {
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) otaErr = Update.errorString();
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (otaAuthOk && otaStarted && otaErr.length() == 0) {
      if (!Update.end(true)) otaErr = Update.errorString();
    }
    otaInProgress = false;
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (otaStarted) Update.abort();
    otaInProgress = false;
    otaErr = "aborted";
  }
}

void handleOtaDone() {
  otaInProgress = false;
  if (!otaAuthOk) { server.send(401, "application/json", "{\"error\":\"unauthorized\"}"); return; }
  if (Update.hasError() || otaErr.length() > 0 || !otaStarted) {
    server.send(500, "application/json", "{\"error\":\"" + otaErr + "\"}");
    drawScreen();
    return;
  }
  server.send(200, "application/json", "{\"status\":\"ok\",\"rebooting\":true}");
  delay(500);
  ESP.restart();
}

void startWebPortal() {
  if (webServerStarted) return;
  const char* headers[] = { "X-Token" };
  server.collectHeaders(headers, 1);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/save", HTTP_POST, handleSaveConfig);
  server.on("/ask_web", HTTP_POST, handleAskWeb);
  server.on("/action", HTTP_POST, handleActionWeb);
  server.on("/status", HTTP_GET, handleStatusJson);
  server.on("/api/config", HTTP_POST, handleApiConfig);
  server.on("/update", HTTP_POST, handleOtaDone, handleOtaUpload);
  server.begin();
  webServerStarted = true;
  if (MDNS.begin("ultron")) Serial.println("[MDNS] http://ultron.local");
  Serial.printf("[HTTP] Panel WWW: http://%s/\n", WiFi.localIP().toString().c_str());
}

void runConfigPortal() {
  showStatusText("SETUP WIFI:", "AP: Ultron-Setup", "IP: 192.168.4.1");
  WiFi.mode(WIFI_AP_STA);
  WiFiManager wm;
  wm.setBreakAfterConfig(true);
  wm.setConfigPortalTimeout(180);
  wm.setSaveConfigCallback([]() { configPortalSaved = true; });

  WiFiManagerParameter pMode("mode", "Tryb (direct / server)", opMode.c_str(), 12);
  WiFiManagerParameter pGemKey("gem_key", "Gemini API Key", "", 64, "type='password'");
  WiFiManagerParameter pSrvUrl("srv_url", "URL ultron-server", serverUrl.c_str(), 96);
  String curSsid2 = prefs.getString("ssid2", DEFAULT_WIFI_SSID2);
  WiFiManagerParameter pSsid2("ssid2", "Wi-Fi 2 SSID (domowe/zapasowe)", curSsid2.c_str(), 64);
  WiFiManagerParameter pPass2("pass2", "Haslo Wi-Fi 2 (opcjonalne)", "", 64, "type='password'");
  wm.addParameter(&pMode);
  wm.addParameter(&pGemKey);
  wm.addParameter(&pSrvUrl);
  wm.addParameter(&pSsid2);
  wm.addParameter(&pPass2);

  configPortalSaved = false;
  if (wm.startConfigPortal("Ultron-Setup")) {
    String m = String(pMode.getValue());
    if (m == "direct" || m == "server") { opMode = m; prefs.putString("mode", opMode); }
    String gk = String(pGemKey.getValue()); gk.trim();
    if (gk.length() > 8) { geminiApiKey = gk; prefs.putString("gemini_key", geminiApiKey); }
    String su = String(pSrvUrl.getValue()); su.trim();
    if (su.length() > 5) { serverUrl = su; prefs.putString("server_url", serverUrl); }
    prefs.putString("ssid", WiFi.SSID());
    prefs.putString("pass", WiFi.psk());
    String s2 = String(pSsid2.getValue()); s2.trim();
    String ps2 = String(pPass2.getValue());
    if (s2.length() > 0) {
      prefs.putString("ssid2", s2);
      if (ps2.length() > 0) prefs.putString("pass2", ps2);
    }
  }
}

const char* txPowerLabel(wifi_power_t p) {
  switch (p) {
    case WIFI_POWER_7dBm:   return "7dBm";
    case WIFI_POWER_8_5dBm: return "8.5dBm";
    case WIFI_POWER_11dBm:  return "11dBm";
    case WIFI_POWER_13dBm:  return "13dBm";
    default:                return "TX";
  }
}

void configureWifiRadio(wifi_power_t txPwr) {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_country_code("PL", false);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.setTxPower(txPwr);
}

void startWifiConnect(const String& ssid, const String& pass, wifi_power_t txPwr, bool forceWpa2) {
  configureWifiRadio(txPwr);
  WiFi.disconnect(false);
  delay(60);
  WiFi.begin(ssid.c_str(), pass.c_str(), 0, NULL, false);
  wifi_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
    cfg.sta.failure_retry_cnt = 3;
    cfg.sta.threshold.authmode = (pass.length() > 0) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    if (forceWpa2) {
      cfg.sta.pmf_cfg.capable = false;
      cfg.sta.pmf_cfg.required = false;
      cfg.sta.disable_wpa3_compatible_mode = 1;
    } else {
      cfg.sta.pmf_cfg.capable = true;
      cfg.sta.pmf_cfg.required = false;
      cfg.sta.disable_wpa3_compatible_mode = 0;
      cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    }
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
  }
  esp_wifi_connect();
}

void loadWifiCreds(String& s1, String& p1, String& s2, String& p2) {
  s1 = prefs.getString("ssid", "");
  p1 = prefs.getString("pass", "");
  if (s1.length() == 0 && String(DEFAULT_WIFI_SSID).length() > 0) {
    s1 = DEFAULT_WIFI_SSID;
    p1 = DEFAULT_WIFI_PASS;
  }
  s2 = prefs.getString("ssid2", "");
  p2 = prefs.getString("pass2", "");
  if (s2.length() == 0 && String(DEFAULT_WIFI_SSID2).length() > 0) {
    s2 = DEFAULT_WIFI_SSID2;
    p2 = DEFAULT_WIFI_PASS2;
  }
}

void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    lastWifiChannel = info.wifi_sta_connected.channel;
    Serial.printf("[WIFI-EVT] L2 OK (CH=%u)\n", (unsigned)lastWifiChannel);
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    uint8_t prev = lastWifiReason;
    lastWifiReason = info.wifi_sta_disconnected.reason;
    unsigned long now = millis();
    if (lastWifiReason != prev || now - lastDiscLogMs > 3000UL) {
      lastDiscLogMs = now;
      Serial.printf("[WIFI-EVT] Rozlaczono (reason=%u)\n", (unsigned)lastWifiReason);
    }
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    wifiRetryCount = 0;
    Serial.printf("[WIFI-EVT] GOT_IP=%s RSSI=%d CH=%d\n",
      WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
  }
}

void printWifiScan() {
  if (WiFi.status() != WL_CONNECTED) {
    configureWifiRadio(WIFI_POWER_8_5dBm);
    WiFi.disconnect(false);
    delay(100);
  } else {
    esp_wifi_set_country_code("PL", false);
  }
  int n = WiFi.scanNetworks();
  Serial.printf("[WIFI] Znaleziono %d sieci (kanaly 1-13 PL):\n", n);
  for (int i = 0; i < n && i < 15; i++) {
    Serial.printf("  - '%s' (RSSI=%d, CH=%d, ENC=%d)\n",
      WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i), (int)WiFi.encryptionType(i));
  }
  WiFi.scanDelete();
}

void recordWifiDiag(const String& targetSsid, bool doScan) {
  String diag = "S=" + targetSsid;
  if (doScan) {
    if (WiFi.status() != WL_CONNECTED) {
      configureWifiRadio(WIFI_POWER_8_5dBm);
      WiFi.disconnect(false);
      delay(60);
    } else {
      esp_wifi_set_country_code("PL", false);
    }
    int n = WiFi.scanNetworks();
    int bestRssi = -999, bestCh = 0, bestEnc = -1;
    for (int i = 0; i < n; i++) {
      if (WiFi.SSID(i) == targetSsid && WiFi.RSSI(i) > bestRssi) {
        bestRssi = WiFi.RSSI(i);
        bestCh = WiFi.channel(i);
        bestEnc = (int)WiFi.encryptionType(i);
      }
    }
    WiFi.scanDelete();
    if (bestCh > 0) {
      diag += " CH=" + String(bestCh) + " RSSI=" + String(bestRssi) + " E=" + String(bestEnc);
    } else {
      diag += " NOT_FOUND(n=" + String(n) + ")";
    }
  }
  diag += " Rsn=" + String((unsigned)lastWifiReason);
  unsigned long now = millis();
  if (diag != lastWifiDiag || lastDiagWriteMs == 0 || (now - lastDiagWriteMs >= 60000UL)) {
    lastWifiDiag = diag;
    lastDiagWriteMs = now;
    prefs.putString("wifi_diag", lastWifiDiag);
    Serial.printf("[WIFILOG] Zapisano: %s\n", lastWifiDiag.c_str());
  }
}

void ensureNetworkServices() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!ntpConfigured) {
    configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
    ntpConfigured = true;
  }
  if (!webServerStarted) {
    startWebPortal();
  }
}

bool tryConnectBlocking(const String& targetSsid, const String& targetPass, wifi_power_t txPwr, bool forceWpa2, unsigned long timeoutMs) {
  if (targetSsid.length() == 0) return false;
  showStatusText("LACZENIE WI-FI", targetSsid.c_str(), forceWpa2 ? "WPA2..." : "WPA3...");
  Serial.printf("[WIFI] Laczenie z '%s' (TX=%s, %s, PL 1-13)...\n",
    targetSsid.c_str(), txPowerLabel(txPwr), forceWpa2 ? "WPA2" : "WPA3-H2E");
  startWifiConnect(targetSsid, targetPass, txPwr, forceWpa2);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    delay(200);
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WIFI] Polaczono! SSID='%s', IP=%s, RSSI=%d dBm, CH=%d\n",
      WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    return true;
  }
  Serial.printf("[WIFI] Nieudane '%s' (status=%d, reason=%u)\n",
    targetSsid.c_str(), (int)WiFi.status(), (unsigned)lastWifiReason);
  return false;
}

void maintainWifiInLoop() {
  unsigned long now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    ensureNetworkServices();
    lastWifiAttemptMs = now;
    return;
  }
  if (otaInProgress) return;
  if (currentState != ST_IDLE && currentState != ST_SYS_INFO && currentState != ST_ERROR) return;
  if (now - lastWifiAttemptMs < 18000UL) return;

  lastWifiAttemptMs = now;
  String s1, p1, s2, p2;
  loadWifiCreds(s1, p1, s2, p2);
  if (s1.length() == 0 && s2.length() == 0) return;

  String target = s1;
  String targetPass = p1;
  if (s1.length() > 0 && s2.length() > 0 && s1 != s2) {
    if (wifiNextSlot % 2 == 1) {
      target = s2;
      targetPass = p2;
    }
    wifiNextSlot++;
  } else if (s1.length() == 0) {
    target = s2;
    targetPass = p2;
  }

  bool forceWpa2 = ((wifiRetryCount % 2) == 0);
  wifi_power_t pwr = WIFI_TX_LADDER[wifiRetryCount % 4];
  if (wifiRetryCount == 2 || (wifiRetryCount > 2 && (wifiRetryCount % 5) == 0)) {
    recordWifiDiag(target, true);
  }
  wifiRetryCount++;

  startWifiConnect(target, targetPass, pwr, forceWpa2);
  Serial.printf("[WIFI-BG] Proba #%u -> '%s' (TX=%s, %s, ost.reason=%u)\n",
    wifiRetryCount, target.c_str(), txPowerLabel(pwr), forceWpa2 ? "WPA2" : "WPA3-H2E", (unsigned)lastWifiReason);
}

// ============================================================================
// KOMENDY SERIAL & PRZYCISK BOOT
// ============================================================================

void handleSerialCommands() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd.length() == 0) return;

  if (cmd == "status") {
    String cfgSsid2 = prefs.getString("ssid2", DEFAULT_WIFI_SSID2);
    Serial.printf("[STATUS] FW=%s, Mode=%s, Persona=%s, WiFi=%s, SSID=%s, CH=%d, LastRsn=%u, SSID2=%s, IP=%s, RSSI=%d, ES8311=%s, Muted=%d, Vol=%d, Conv=%d, Heap=%u",
      FW_VERSION, opMode.c_str(), activePersona.c_str(),
      WiFi.status() == WL_CONNECTED ? "OK" : "OFF",
      WiFi.status() == WL_CONNECTED ? WiFi.SSID().c_str() : "-",
      WiFi.status() == WL_CONNECTED ? WiFi.channel() : 0,
      (unsigned)lastWifiReason,
      cfgSsid2.length() > 0 ? cfgSsid2.c_str() : "-",
      WiFi.localIP().toString().c_str(), WiFi.RSSI(),
      es8311_ok ? "OK" : "ERR", isMuted ? 1 : 0, currentVolumePercent, convMode ? 1 : 0, (unsigned)ESP.getFreeHeap());
    if (lastWifiDiag.length() > 0) Serial.printf(", Diag=%s", lastWifiDiag.c_str());
    Serial.println();
  } else if (cmd == "mute") {
    isMuted = true;
    prefs.putBool("muted", true);
    dacPowerDown();
    Serial.println("[AUDIO] Wyciszono (MUTE=1)");
  } else if (cmd == "unmute") {
    isMuted = false;
    prefs.putBool("muted", false);
    playUltronWake();
    Serial.println("[AUDIO] Odmutowano (MUTE=0)");
  } else if (cmd == "mic") {
    Serial.println("[MIC] Test 3 s odczytu RMS...");
    for (int t = 0; t < 30; t++) {
      int16_t rx[256];
      size_t got = i2s.readBytes((char*)rx, sizeof(rx));
      int frames = (int)(got / (2 * sizeof(int16_t)));
      int64_t sL = 0, sR = 0;
      for (int i = 0; i < frames; i++) {
        sL += abs(rx[i * 2]);
        sR += abs(rx[i * 2 + 1]);
      }
      Serial.printf("  L_avg=%lld  R_avg=%lld\n", frames ? sL / frames : 0, frames ? sR / frames : 0);
      delay(100);
    }
  } else if (cmd == "echo") {
    runEchoTest();
  } else if (cmd == "audio") {
    playUltronBoot();
  } else if (cmd.startsWith("ask ")) {
    executeInteraction(false, cmd.substring(4));
  } else if (cmd.startsWith("url ")) {
    String newUrl = cmd.substring(4);
    newUrl.trim();
    if (newUrl.length() > 7) {
      serverUrl = newUrl;
      prefs.putString("server_url", serverUrl);
      Serial.printf("[URL] Zapisano: %s\n", serverUrl.c_str());
    }
  } else if (cmd.startsWith("vol ")) {
    setVolumePercent(cmd.substring(4).toInt(), true);
    Serial.printf("[VOL] Glosnosc=%d%%\n", currentVolumePercent);
  } else if (cmd.startsWith("persona ")) {
    String np = cmd.substring(8);
    np.trim();
    np.toLowerCase();
    if (isValidPersona(np)) {
      setPersona(np, true, true);
      Serial.printf("[PERSONA] Ustawiono: %s\n", activePersona.c_str());
    } else {
      Serial.println("[CLI] Uzycie: persona <ultron|jarvis|serio>");
    }
  } else if (cmd == "scan") {
    printWifiScan();
  } else if (cmd == "wifilog") {
    Serial.printf("[WIFILOG] %s\n", lastWifiDiag.length() > 0 ? lastWifiDiag.c_str() : "(brak)");
  } else if (cmd == "wifilog clear") {
    lastWifiDiag = "";
    prefs.remove("wifi_diag");
    Serial.println("[WIFILOG] Wyczyszczono.");
  } else if (cmd.startsWith("wifi2 ")) {
    String rest = cmd.substring(6);
    rest.trim();
    if (rest == "clear") {
      prefs.remove("ssid2");
      prefs.remove("pass2");
      Serial.println("[WIFI2] Usunieto druga siec z NVS.");
    } else {
      int sp = rest.indexOf(' ');
      if (sp > 0) {
        String newSsid2 = rest.substring(0, sp);
        String newPass2 = rest.substring(sp + 1);
        newSsid2.trim();
        prefs.putString("ssid2", newSsid2);
        prefs.putString("pass2", newPass2);
        Serial.printf("[WIFI2] Zapisano '%s' w NVS (bez restartu).\n", newSsid2.c_str());
      } else {
        Serial.println("[CLI] Uzycie: wifi2 <ssid> <haslo> | wifi2 clear");
      }
    }
  } else if (cmd.startsWith("wifi ")) {
    String rest = cmd.substring(5);
    rest.trim();
    int sp = rest.indexOf(' ');
    if (sp > 0) {
      String newSsid = rest.substring(0, sp);
      String newPass = rest.substring(sp + 1);
      newSsid.trim();
      prefs.putString("ssid", newSsid);
      prefs.putString("pass", newPass);
      Serial.printf("[WIFI] Zapisano '%s'. Restart...\n", newSsid.c_str());
      delay(400);
      ESP.restart();
    } else {
      Serial.println("[CLI] Uzycie: wifi <ssid> <haslo>");
    }
  } else if (cmd == "reboot") {
    ESP.restart();
  } else {
    Serial.println("[CLI] Komendy: status | scan | wifilog | mic | echo | audio | ask <tekst> | persona <ultron|jarvis|serio> | vol <0-100> | url <adres> | wifi <ssid> <haslo> | wifi2 <ssid> <haslo> | mute | unmute | reboot");
  }
}

void handleButton() {
  bool cur = digitalRead(BUTTON_PIN);
  unsigned long now = millis();

  if (lastBtnState == HIGH && cur == LOW) {
    btnDownTime = now;
    sysInfoHoldTriggered = false;
    wifiResetHoldTriggered = false;
  } else if (cur == LOW) {
    unsigned long held = now - btnDownTime;
    if (held > 5000 && !wifiResetHoldTriggered) {
      wifiResetHoldTriggered = true;
      showStatusText("RESET WIFI...", "CZYSZCZENIE NVS", "RESTART...");
      prefs.remove("ssid");
      prefs.remove("pass");
      prefs.remove("ssid2");
      prefs.remove("pass2");
      prefs.putBool("force_portal", true);
      delay(1000);
      ESP.restart();
    } else if (held > 1800 && !sysInfoHoldTriggered) {
      sysInfoHoldTriggered = true;
      clickCount = 0;
      infoScreenEndMs = now + 8000;
      setState(ST_SYS_INFO);
      drawScreen();
    }
  } else if (lastBtnState == LOW && cur == HIGH) {
    unsigned long held = now - btnDownTime;
    if (!sysInfoHoldTriggered && !wifiResetHoldTriggered && held > 30) {
      clickCount++;
      lastClickRelease = now;
    }
  }
  lastBtnState = cur;

  if (clickCount > 0 && cur == HIGH && (now - lastClickRelease > 380)) {
    int clicks = clickCount;
    clickCount = 0;

    if (clicks == 1) {
      if (currentState == ST_SPEAKING) {
        if (currentReplyPage + 1 < totalReplyPages) {
          currentReplyPage++;
          lastPageSwitchMs = now;
          drawScreen();
        } else {
          setState(ST_IDLE);
          drawScreen();
        }
      } else if (currentState == ST_SYS_INFO || currentState == ST_ERROR) {
        setState(ST_IDLE);
        drawScreen();
      } else {
        startVoiceInteraction();
      }
    } else if (clicks == 2) {
      isMuted = !isMuted;
      prefs.putBool("muted", isMuted);
      if (isMuted) dacPowerDown();
      else playUltronWake();
      drawScreen();
    } else if (clicks == 3) {
      runEchoTest();
    } else if (clicks >= 4) {
      cyclePersona();
    }
  }
}

// ============================================================================
// SETUP & LOOP
// ============================================================================

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  delay(350);
  Serial.println("\n=== ULTRON ESP32-C3 (" FW_VERSION ") ===");

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  i2cMutex = xSemaphoreCreateRecursiveMutex();

  prefs.begin("ultron-cfg", false);
  opMode = prefs.getString("mode", "server");
  geminiApiKey = prefs.getString("gemini_key", DEFAULT_GEMINI_API_KEY);
  geminiModel = prefs.getString("gemini_model", "gemini-2.5-flash");
  serverUrl = prefs.getString("server_url", DEFAULT_SERVER_URL);
  String defUrl = String(DEFAULT_SERVER_URL);
  if (defUrl.startsWith("https://") && serverUrl == ("http://" + defUrl.substring(8))) {
    serverUrl = defUrl;
    prefs.putString("server_url", serverUrl);
    Serial.println("[CONFIG] Zmigrowano URL serwera na HTTPS");
  }
  serverToken = prefs.getString("server_token", DEFAULT_SERVER_TOKEN);
  otaToken = prefs.getString("ota_token", DEFAULT_OTA_TOKEN);
  isMuted = prefs.getBool("muted", false);
  convMode = prefs.getBool("conv_mode", true);
  String savedP = prefs.getString("persona", "ultron");
  savedP.trim();
  savedP.toLowerCase();
  if (isValidPersona(savedP)) activePersona = savedP;
  micGain = constrain(prefs.getInt("mic_gain", 2), 1, 4);
  lastWifiDiag = prefs.getString("wifi_diag", "");
  setVolumePercent(prefs.getInt("volume", 65), false);

  initOLED();
  initAudio();
  WiFi.onEvent(onWiFiEvent);

  bool forcePortal = prefs.getBool("force_portal", false);
  if (digitalRead(BUTTON_PIN) == LOW) {
    prefs.remove("ssid");
    prefs.remove("pass");
    prefs.remove("ssid2");
    prefs.remove("pass2");
    forcePortal = true;
    delay(800);
  }
  if (forcePortal) {
    prefs.putBool("force_portal", false);
  }

  String s1, p1, s2, p2;
  loadWifiCreds(s1, p1, s2, p2);

  if (forcePortal || (s1.length() == 0 && s2.length() == 0)) {
    runConfigPortal();
    loadWifiCreds(s1, p1, s2, p2);
  }

  if (s1.length() > 0 || s2.length() > 0) {
    bool connected = false;
    String bgS = (s1.length() > 0) ? s1 : s2;
    String bgP = (s1.length() > 0) ? p1 : p2;
    if (s1.length() > 0 && s2.length() > 0 && s1 != s2) {
      configureWifiRadio(WIFI_POWER_8_5dBm);
      WiFi.disconnect(false);
      delay(80);
      int n = WiFi.scanNetworks();
      int rssi1 = -999, rssi2 = -999;
      for (int i = 0; i < n; i++) {
        String found = WiFi.SSID(i);
        if (found == s1 && WiFi.RSSI(i) > rssi1) rssi1 = WiFi.RSSI(i);
        if (found == s2 && WiFi.RSSI(i) > rssi2) rssi2 = WiFi.RSSI(i);
      }
      WiFi.scanDelete();
      bool s2First = (rssi2 > rssi1);
      String firstS = s2First ? s2 : s1;
      String firstP = s2First ? p2 : p1;
      String secondS = s2First ? s1 : s2;
      String secondP = s2First ? p1 : p2;
      bgS = firstS;
      bgP = firstP;
      connected = tryConnectBlocking(firstS, firstP, WIFI_POWER_8_5dBm, true, 9000UL);
      if (!connected) {
        connected = tryConnectBlocking(secondS, secondP, WIFI_POWER_11dBm, true, 9000UL);
      }
      if (!connected) {
        connected = tryConnectBlocking(firstS, firstP, WIFI_POWER_11dBm, false, 9000UL);
      }
    } else {
      String onlyS = (s1.length() > 0) ? s1 : s2;
      String onlyP = (s1.length() > 0) ? p1 : p2;
      bgS = onlyS;
      bgP = onlyP;
      connected = tryConnectBlocking(onlyS, onlyP, WIFI_POWER_8_5dBm, true, 9000UL);
      if (!connected) {
        connected = tryConnectBlocking(onlyS, onlyP, WIFI_POWER_11dBm, false, 9000UL);
      }
    }

    if (!connected) {
      printWifiScan();
      recordWifiDiag(bgS, false);
      startWifiConnect(bgS, bgP, WIFI_POWER_8_5dBm, true);
    }
  }

  lastWifiAttemptMs = millis();
  ensureNetworkServices();

  playUltronBoot();
  setState(ST_IDLE);
  drawScreen();
}

void loop() {
  handleSerialCommands();
  if (webServerStarted) server.handleClient();
  handleButton();
  maintainWifiInLoop();

  unsigned long now = millis();

  // Obsluga zakonczenia minutnika
  if (timerActive && (long)(now - timerEndMs) >= 0) {
    timerActive = false;
    lastReply = "CZAS MINAL! Twoj minutnik wlasnie sie skonczyl.";
    buildReplyPages(lastReply);
    setState(ST_SPEAKING);
    drawScreen();
    playUltronTimerAlarm();
  }

  // Auto-powrot z ekranow czasowych
  if (currentState == ST_SYS_INFO && now > infoScreenEndMs) {
    setState(ST_IDLE);
  } else if (currentState == ST_ERROR && now - stateEnteredMs > 7000) {
    setState(ST_IDLE);
  } else if (currentState == ST_SPEAKING) {
    if (totalReplyPages > 1 && now - lastPageSwitchMs > 3400) {
      currentReplyPage = (currentReplyPage + 1) % totalReplyPages;
      lastPageSwitchMs = now;
    }
    if (now - stateEnteredMs > (unsigned long)(totalReplyPages * 7000UL + 5000UL)) {
      setState(ST_IDLE);
    }
  }

  static unsigned long lastFrameMs = 0;
  unsigned long interval = (currentState == ST_IDLE) ? 80 : 55;
  if (now - lastFrameMs >= interval) {
    drawScreen();
    lastFrameMs = now;
  }
  delay(8);
}
