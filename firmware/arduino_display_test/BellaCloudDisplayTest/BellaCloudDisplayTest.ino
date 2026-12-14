#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <driver/i2s_std.h>
#include <mbedtls/base64.h>
#include <cstring>
#include <ctime>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

// This demo is for the classic ESP32 Dev Module, not an Arduino Uno.
// It draws Bella and reacts to four touch pads locally, checks Render /health,
// and streams Serial Monitor text to GPT Audio Mini. The returned PCM is sent
// TX-only to the MAX98357A. It has no microphone, servo, motor, or camera path.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#define BELLA_WIFI_SSID "ADD_WIFI_NAME_IN_secrets.h"
#define BELLA_WIFI_PASSWORD "ADD_WIFI_PASSWORD_IN_secrets.h"
#endif
#ifndef BELLA_DEVICE_ID
#define BELLA_DEVICE_ID "bella-display-demo"
#endif
#ifndef BELLA_DEVICE_TOKEN
#define BELLA_DEVICE_TOKEN ""
#endif

constexpr int TFT_CS = 5;
constexpr int TFT_DC = 2;
constexpr int TFT_RST = 4;
constexpr int TFT_MOSI = 23;
constexpr int TFT_SCK = 18;
constexpr int TFT_MISO = 19;

constexpr char BACKEND_BASE_URL[] = "https://pet-companion-ha0f.onrender.com";
constexpr char HEALTH_URL[] = "https://pet-companion-ha0f.onrender.com/health";
constexpr int I2S_BCLK_PIN = 26;
constexpr int I2S_WS_PIN = 25;
constexpr int SPEAKER_DIN_PIN = 22;
constexpr int SPEAKER_SAMPLE_RATE_HZ = 24000;
constexpr size_t MAX_AUDIO_EVENT_BYTES = 3072;
constexpr uint32_t HEALTH_CONNECT_TIMEOUT_MS = 12000;
constexpr uint32_t HEALTH_RESPONSE_TIMEOUT_MS = 15000;
constexpr uint32_t HEALTH_REFRESH_INTERVAL_MS = 5UL * 60UL * 1000UL;

Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);

constexpr uint16_t BG = 0x0841;
constexpr uint16_t PANEL = 0x10A2;
constexpr uint16_t VIOLET = 0xB2DF;
constexpr uint16_t VIOLET_DARK = 0x4915;
constexpr uint16_t IRIS_BLUE = 0x355F;
constexpr uint16_t IRIS_CYAN = 0x5EFF;
constexpr uint16_t WHITE = ILI9341_WHITE;
constexpr uint16_t MUTED = 0xBDF7;
constexpr uint16_t GREEN = ILI9341_GREEN;
constexpr uint16_t AMBER = ILI9341_YELLOW;
constexpr uint16_t RED = ILI9341_RED;
constexpr size_t CAPTION_MAX_LINE_CHARS = 47;
constexpr size_t CAPTION_VISIBLE_LINE_COUNT = 6;
constexpr size_t CAPTION_LINE_BUFFER_SIZE = CAPTION_MAX_LINE_CHARS + 1;

enum class CloudState : uint8_t {
  Starting,
  NeedsWifiConfig,
  WifiConnecting,
  WifiOffline,
  CheckingBackend,
  BackendOnline,
  Thinking,
  Speaking,
  Error
};

enum class FaceExpression : uint8_t {
  Idle,
  Love,
  LookLeft,
  LookRight,
  Happy
};

struct TouchPad {
  int pin;
  const char* name;
  FaceExpression expression;
  bool rawState;
  bool stableState;
  uint32_t lastChangeAt;
};

struct NetworkResult {
  uint8_t operation;
  int httpStatus;
  bool ok;
  bool streamCompleted;
  uint32_t audioBytes;
  char text[640];
  char sessionId[129];
};

enum class NetworkOperation : uint8_t {
  Health = 0,
  TextAudio = 1
};

CloudState cloudState = CloudState::Starting;
FaceExpression faceExpression = FaceExpression::Idle;
String caption;
bool backendReachable = false;
bool healthCheckStarted = false;
uint8_t healthAttempts = 0;
uint32_t nextHealthAttemptAt = 0;
bool wifiTimeoutReported = false;
bool networkTaskRunning = false;
uint32_t wifiStartedAt = 0;
uint32_t faceExpressionUntil = 0;
uint32_t nextBlinkAt = 0;
uint32_t blinkEndsAt = 0;
bool eyesClosed = false;
char pendingChatPrompt[161]{};
String deviceSessionId;
volatile bool networkSpeaking = false;
i2s_chan_handle_t speakerTxHandle = nullptr;
bool audioReady = false;
char streamedReplyText[640]{};
portMUX_TYPE streamedReplyMux = portMUX_INITIALIZER_UNLOCKED;
volatile bool streamedReplyChanged = false;
bool firstPartialCaptionDrawn = false;
uint32_t lastPartialCaptionDrawAt = 0;
NetworkOperation activeNetworkOperation = NetworkOperation::Health;
QueueHandle_t networkResultQueue = nullptr;
char renderedCaptionLines[CAPTION_VISIBLE_LINE_COUNT][CAPTION_LINE_BUFFER_SIZE]{};
bool captionPanelInitialized = false;

TouchPad touchPads[] = {
  {14, "HEAD", FaceExpression::Love, false, false, 0},
  {33, "LEFT", FaceExpression::LookLeft, false, false, 0},
  {32, "RIGHT", FaceExpression::LookRight, false, false, 0},
  {27, "CHEST", FaceExpression::Happy, false, false, 0}
};

const char* stateLabel() {
  switch (cloudState) {
    case CloudState::NeedsWifiConfig: return "SET WIFI CONFIG";
    case CloudState::WifiConnecting: return "CONNECTING WIFI";
    case CloudState::WifiOffline: return "WIFI OFFLINE";
    case CloudState::CheckingBackend: return "CHECKING BELLA CLOUD";
    case CloudState::BackendOnline: return "BELLA CLOUD READY";
    case CloudState::Thinking: return "BELLA IS THINKING";
    case CloudState::Speaking: return "BELLA IS SPEAKING";
    case CloudState::Error: return "REQUEST FAILED";
    default: return "STARTING";
  }
}

uint16_t stateColor() {
  switch (cloudState) {
    case CloudState::BackendOnline: return GREEN;
    case CloudState::Thinking: return AMBER;
    case CloudState::Error:
    case CloudState::WifiOffline: return RED;
    default: return VIOLET;
  }
}

void drawOpenEye(int16_t cx, int16_t cy, int8_t gazeX = 0, int8_t gazeY = 0) {
  tft.fillRoundRect(cx - 38, cy - 30, 76, 60, 27, WHITE);
  tft.drawRoundRect(cx - 38, cy - 30, 76, 60, 27, VIOLET);
  tft.fillCircle(cx + gazeX, cy + gazeY, 25, VIOLET_DARK);
  tft.fillCircle(cx + gazeX, cy + 2 + gazeY, 20, IRIS_BLUE);
  tft.fillCircle(cx + gazeX, cy + 9 + gazeY, 13, IRIS_CYAN);
  tft.fillCircle(cx + gazeX, cy + 1 + gazeY, 10, 0x10A2);
  tft.fillCircle(cx - 8 + gazeX, cy - 11 + gazeY, 7, WHITE);
  tft.fillCircle(cx + 9 + gazeX, cy + 11 + gazeY, 3, WHITE);
  // Small upper lash accents and a softly outlined lower lid.
  tft.drawLine(cx - 35, cy - 19, cx - 29, cy - 28, VIOLET);
  tft.drawLine(cx + 35, cy - 19, cx + 29, cy - 28, VIOLET);
  tft.drawFastHLine(cx - 25, cy + 27, 50, VIOLET);
}

void drawClosedEye(int16_t cx, int16_t cy) {
  tft.drawLine(cx - 33, cy + 5, cx - 18, cy - 6, VIOLET);
  tft.drawLine(cx - 18, cy - 6, cx, cy - 9, VIOLET);
  tft.drawLine(cx, cy - 9, cx + 18, cy - 6, VIOLET);
  tft.drawLine(cx + 18, cy - 6, cx + 33, cy + 5, VIOLET);
  tft.drawFastHLine(cx - 18, cy + 9, 36, VIOLET_DARK);
}

void drawHeart(int16_t cx, int16_t cy, uint16_t color, int16_t size = 7) {
  tft.fillCircle(cx - size / 2, cy - size / 3, size / 2, color);
  tft.fillCircle(cx + size / 2, cy - size / 3, size / 2, color);
  tft.fillTriangle(cx - size, cy - size / 4, cx + size, cy - size / 4,
                   cx, cy + size, color);
}

void drawSmile(bool happy) {
  if (happy) {
    tft.drawLine(151, 145, 160, 151, VIOLET);
    tft.drawLine(160, 151, 169, 145, VIOLET);
    tft.drawPixel(150, 144, VIOLET);
    tft.drawPixel(170, 144, VIOLET);
  } else {
    tft.drawLine(155, 145, 160, 149, VIOLET);
    tft.drawLine(160, 149, 165, 145, VIOLET);
  }
}

void drawExpressionAccents() {
  switch (faceExpression) {
    case FaceExpression::Love:
      // Heart-shaped pupils and small floating hearts make the touch reaction
      // distinct even on the small 320x240 panel.
      drawHeart(105, 94, 0xF1BF, 9);
      drawHeart(215, 94, 0xF1BF, 9);
      drawHeart(68, 58, 0xF1BF, 7);
      drawHeart(252, 58, 0xF1BF, 7);
      break;
    case FaceExpression::LookLeft:
      tft.fillTriangle(60, 95, 70, 90, 70, 100, IRIS_CYAN);
      break;
    case FaceExpression::LookRight:
      tft.fillTriangle(260, 95, 250, 90, 250, 100, IRIS_CYAN);
      break;
    case FaceExpression::Happy:
      tft.fillCircle(63, 128, 8, 0xF1BF);
      tft.fillCircle(257, 128, 8, 0xF1BF);
      break;
    case FaceExpression::Idle:
      break;
  }
}

void drawCaption(bool forceRedraw = false) {
  const int16_t left = 18;
  constexpr int16_t firstLineY = 174;

  // Adafruit_GFX's built-in font is ASCII-only. Convert common UTF-8
  // punctuation before drawing so a curly quote or em dash cannot corrupt
  // the rest of a line. Unsupported scripts are represented by '?' rather
  // than being rendered as several unrelated UTF-8 bytes.
  String printable;
  printable.reserve(caption.length() + 8);
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(caption.c_str());
  const size_t byteCount = caption.length();
  for (size_t i = 0; i < byteCount;) {
    const uint8_t lead = bytes[i];
    if (lead < 0x80) {
      if (lead == '\n' || lead == '\t' || (lead >= 0x20 && lead <= 0x7e)) {
        printable += lead == '\t' ? ' ' : static_cast<char>(lead);
      }
      ++i;
      continue;
    }

    size_t sequenceLength = 0;
    if (lead >= 0xc2 && lead <= 0xdf) sequenceLength = 2;
    else if (lead >= 0xe0 && lead <= 0xef) sequenceLength = 3;
    else if (lead >= 0xf0 && lead <= 0xf4) sequenceLength = 4;
    bool validSequence = sequenceLength > 0 && i + sequenceLength <= byteCount;
    for (size_t j = 1; validSequence && j < sequenceLength; ++j) {
      validSequence = (bytes[i + j] & 0xc0) == 0x80;
    }
    if (!validSequence) {
      printable += '?';
      ++i;
      continue;
    }

    if (sequenceLength == 3 && lead == 0xe2 && bytes[i + 1] == 0x80) {
      switch (bytes[i + 2]) {
        case 0x98: case 0x99: printable += '\''; break;  // ‘ ’
        case 0x9c: case 0x9d: printable += '"'; break;  // “ ”
        case 0x93: case 0x94: printable += '-'; break;  // – —
        case 0xa6: printable += "..."; break;           // …
        case 0xa2: printable += '*'; break;              // •
        default: printable += '?'; break;
      }
    } else {
      printable += '?';
    }
    i += sequenceLength;
  }

  // Keep the most recent six wrapped lines. This makes longer streamed
  // replies scroll naturally instead of leaving only their opening words.
  char visibleLines[CAPTION_VISIBLE_LINE_COUNT][CAPTION_LINE_BUFFER_SIZE]{};
  char currentLine[CAPTION_LINE_BUFFER_SIZE]{};
  size_t lineLength = 0;
  size_t lineCount = 0;
  size_t nextLine = 0;
  auto pushLine = [&]() {
    while (lineLength && currentLine[lineLength - 1] == ' ') --lineLength;
    currentLine[lineLength] = '\0';
    std::strncpy(visibleLines[nextLine], currentLine, CAPTION_LINE_BUFFER_SIZE - 1);
    visibleLines[nextLine][CAPTION_LINE_BUFFER_SIZE - 1] = '\0';
    nextLine = (nextLine + 1) % CAPTION_VISIBLE_LINE_COUNT;
    if (lineCount < CAPTION_VISIBLE_LINE_COUNT) ++lineCount;
    lineLength = 0;
    currentLine[0] = '\0';
  };
  const char* text = printable.c_str();
  for (size_t i = 0; text[i]; ++i) {
    const char character = text[i];
    if (character == '\n') {
      pushLine();
    } else if (character == ' ') {
      if (lineLength && lineLength < CAPTION_MAX_LINE_CHARS) {
        currentLine[lineLength++] = ' ';
        currentLine[lineLength] = '\0';
      }
    } else {
      if (lineLength >= CAPTION_MAX_LINE_CHARS) pushLine();
      currentLine[lineLength++] = character;
      currentLine[lineLength] = '\0';
    }
  }
  if (lineLength || lineCount == 0) pushLine();

  if (forceRedraw || !captionPanelInitialized) {
    tft.fillRoundRect(10, 164, 300, 67, 8, PANEL);
    for (size_t index = 0; index < CAPTION_VISIBLE_LINE_COUNT; ++index) {
      renderedCaptionLines[index][0] = '\0';
    }
    captionPanelInitialized = true;
  }
  tft.setTextSize(1);
  tft.setTextColor(WHITE, PANEL);
  tft.setTextWrap(false);
  const size_t firstVisible = lineCount == CAPTION_VISIBLE_LINE_COUNT ? nextLine : 0;
  for (size_t index = 0; index < CAPTION_VISIBLE_LINE_COUNT; ++index) {
    const bool lineIsVisible = index < lineCount;
    const size_t lineIndex = lineIsVisible
                                 ? (firstVisible + index) % CAPTION_VISIBLE_LINE_COUNT
                                 : 0;
    const char* nextText = lineIsVisible ? visibleLines[lineIndex] : "";
    if (forceRedraw || std::strcmp(renderedCaptionLines[index], nextText) != 0) {
      const int16_t y = firstLineY + static_cast<int16_t>(index * 9);
      // Clear only this row, not the full panel, so streamed deltas do not
      // make the whole caption area flash on every update.
      tft.fillRect(12, y - 1, 296, 10, PANEL);
      tft.setCursor(left, y);
      tft.print(nextText);
      std::strncpy(renderedCaptionLines[index], nextText,
                   CAPTION_LINE_BUFFER_SIZE - 1);
      renderedCaptionLines[index][CAPTION_LINE_BUFFER_SIZE - 1] = '\0';
    }
  }
}

void resetStreamedReply() {
  portENTER_CRITICAL(&streamedReplyMux);
  streamedReplyText[0] = '\0';
  streamedReplyChanged = false;
  portEXIT_CRITICAL(&streamedReplyMux);
  firstPartialCaptionDrawn = false;
  lastPartialCaptionDrawAt = 0;
}

bool takeStreamedReplySnapshot(char* destination, size_t capacity) {
  if (!destination || capacity == 0) return false;
  bool changed = false;
  portENTER_CRITICAL(&streamedReplyMux);
  changed = streamedReplyChanged;
  if (changed) {
    std::strncpy(destination, streamedReplyText, capacity - 1);
    destination[capacity - 1] = '\0';
    streamedReplyChanged = false;
  }
  portEXIT_CRITICAL(&streamedReplyMux);
  return changed;
}

void drawStatusHeader() {
  tft.fillRoundRect(8, 7, 304, 24, 7, PANEL);
  tft.setTextSize(1);
  tft.setTextColor(WHITE, PANEL);
  tft.setCursor(16, 15);
  tft.print("BELLA");
  tft.setCursor(78, 15);
  tft.setTextColor(stateColor(), PANEL);
  tft.print(stateLabel());
  tft.fillCircle(298, 19, 4, stateColor());
}

void drawFace() {
  // Localize expression/blink redraws to the face, rather than clearing the
  // whole display while a long response is streaming.
  tft.fillRect(48, 48, 224, 108, BG);
  const bool happy = faceExpression == FaceExpression::Happy;
  if (eyesClosed || happy) {
    drawClosedEye(105, 94);
    drawClosedEye(215, 94);
  } else {
    int8_t gazeX = 0;
    int8_t gazeY = 0;
    if (faceExpression == FaceExpression::LookLeft) gazeX = -9;
    else if (faceExpression == FaceExpression::LookRight) gazeX = 9;
    else if (faceExpression == FaceExpression::Idle && cloudState == CloudState::Thinking) {
      gazeX = 5;
      gazeY = -3;
    }
    drawOpenEye(105, 94, gazeX, gazeY);
    drawOpenEye(215, 94, gazeX, gazeY);
  }

  tft.fillTriangle(155, 137, 165, 137, 160, 143, VIOLET);
  drawSmile(happy || faceExpression == FaceExpression::Love);
  drawExpressionAccents();
}

void drawStatusAndCaption() {
  drawStatusHeader();
  if (caption.length()) drawCaption();
}

void drawScreen() {
  tft.fillScreen(BG);
  drawStatusHeader();
  drawFace();
  if (caption.length()) drawCaption(true);
}

bool wifiConfigured() {
  return std::strlen(BELLA_WIFI_SSID) > 0 &&
         std::strncmp(BELLA_WIFI_SSID, "ADD_WIFI_", 9) != 0 &&
         std::strlen(BELLA_WIFI_PASSWORD) > 0 &&
         std::strncmp(BELLA_WIFI_PASSWORD, "ADD_WIFI_", 9) != 0;
}

void startWifi() {
  if (!wifiConfigured()) {
    cloudState = CloudState::NeedsWifiConfig;
    caption = "Add Wi-Fi details to secrets.h; touch expressions work offline.";
    drawScreen();
    Serial.println("Set BELLA_WIFI_SSID and BELLA_WIFI_PASSWORD in local secrets.h.");
    return;
  }

  cloudState = CloudState::WifiConnecting;
  caption = "Joining Wi-Fi. Touch reactions and the face run locally.";
  drawScreen();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(BELLA_WIFI_SSID, BELLA_WIFI_PASSWORD);
  wifiStartedAt = millis();
}

uint32_t healthRetryDelayMs() {
  if (healthAttempts <= 1) return 3000;
  if (healthAttempts == 2) return 5000;
  if (healthAttempts == 3) return 10000;
  return 15000;
}

bool synchronizeClock(NetworkResult& result) {
  constexpr time_t validEpoch = 1700000000;  // An unset ESP32 clock is near the Unix epoch.
  time_t now = time(nullptr);
  if (now >= validEpoch) return true;

  Serial.println("Syncing ESP32 clock with NTP before HTTPS certificate validation...");
  configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
  const uint32_t started = millis();
  while (now < validEpoch && millis() - started < 20000) {
    vTaskDelay(pdMS_TO_TICKS(250));  // Network task waits; display/touch loop stays live.
    now = time(nullptr);
  }
  if (now < validEpoch) {
    result.httpStatus = -2;
    std::strncpy(result.text, "NTP clock sync timed out; HTTPS was not attempted.",
                 sizeof(result.text) - 1);
    Serial.println(result.text);
    return false;
  }

  struct tm utc {};
  gmtime_r(&now, &utc);
  Serial.printf("ESP32 clock synced (UTC): %04d-%02d-%02d %02d:%02d:%02d\n",
                utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                utc.tm_hour, utc.tm_min, utc.tm_sec);
  return true;
}

bool setupSpeakerOutput() {
  i2s_chan_config_t channelConfig = I2S_CHANNEL_DEFAULT_CONFIG(
      I2S_NUM_0, I2S_ROLE_MASTER);
  channelConfig.auto_clear = true;

  esp_err_t status = i2s_new_channel(&channelConfig, &speakerTxHandle, nullptr);
  if (status != ESP_OK) {
    Serial.printf("Speaker I2S channel creation failed: %d\n", (int)status);
    return false;
  }

  i2s_std_config_t standardConfig = {};
  standardConfig.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SPEAKER_SAMPLE_RATE_HZ);
  // The provider sends mono PCM16. ESP-IDF's 16-bit mono TX mode swaps the
  // sample order in each pair; transmit duplicated L/R stereo frames instead
  // so the MAX98357A receives clean, correctly ordered samples on either
  // channel-selection setting.
  standardConfig.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
      I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  standardConfig.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
  standardConfig.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  standardConfig.gpio_cfg.bclk = (gpio_num_t)I2S_BCLK_PIN;
  standardConfig.gpio_cfg.ws = (gpio_num_t)I2S_WS_PIN;
  standardConfig.gpio_cfg.dout = (gpio_num_t)SPEAKER_DIN_PIN;
  standardConfig.gpio_cfg.din = I2S_GPIO_UNUSED;
  standardConfig.gpio_cfg.invert_flags.mclk_inv = false;
  standardConfig.gpio_cfg.invert_flags.bclk_inv = false;
  standardConfig.gpio_cfg.invert_flags.ws_inv = false;

  status = i2s_channel_init_std_mode(speakerTxHandle, &standardConfig);
  if (status == ESP_OK) status = i2s_channel_enable(speakerTxHandle);
  if (status != ESP_OK) {
    Serial.printf("Speaker I2S TX initialization failed: %d\n", (int)status);
    i2s_del_channel(speakerTxHandle);
    speakerTxHandle = nullptr;
    return false;
  }

  Serial.println("MAX98357A speaker TX ready: GPIO26 BCLK, GPIO25 WS, GPIO22 DIN; 24 kHz mono PCM duplicated to L/R I2S slots.");
  return true;
}

class NdjsonSpeakerSink : public Stream {
 public:
  explicit NdjsonSpeakerSink(NetworkResult& result) : result_(result) {
    line_.reserve(4600);
  }

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

  size_t write(uint8_t value) override {
    return write(&value, 1);
  }

  size_t write(const uint8_t* data, size_t length) override {
    for (size_t index = 0; index < length; ++index) {
      const char value = static_cast<char>(data[index]);
      if (value == '\n') {
        processLine();
        line_ = "";
      } else if (line_.length() < 4500) {
        line_ += value;
      } else {
        fail("Audio stream event exceeded the local safety limit.");
      }
    }
    return length;
  }

  bool finish() {
    if (line_.length()) processLine();
    if (!result_.streamCompleted && !failed_) {
      fail("Render ended before Bella completed the text/audio stream.");
    }
    return result_.ok;
  }

 private:
  void fail(const char* message) {
    failed_ = true;
    result_.ok = false;
    std::strncpy(result_.text, message, sizeof(result_.text) - 1);
    result_.text[sizeof(result_.text) - 1] = '\0';
  }

  void appendReply(const char* text) {
    if (failed_ || !text || !text[0]) return;
    const size_t used = std::strlen(result_.text);
    if (used + 1 >= sizeof(result_.text)) return;
    std::strncat(result_.text, text, sizeof(result_.text) - used - 1);
    portENTER_CRITICAL(&streamedReplyMux);
    const size_t liveUsed = std::strlen(streamedReplyText);
    if (liveUsed + 1 < sizeof(streamedReplyText)) {
      std::strncat(streamedReplyText, text, sizeof(streamedReplyText) - liveUsed - 1);
      streamedReplyChanged = true;
    }
    portEXIT_CRITICAL(&streamedReplyMux);
  }

  void processLine() {
    line_.trim();
    if (!line_.length() || result_.streamCompleted) return;

    JsonDocument event;
    const DeserializationError parseError = deserializeJson(event, line_);
    if (parseError) {
      fail("Bella audio stream returned invalid event JSON.");
      return;
    }
    const char* type = event["type"] | "";
    if (std::strcmp(type, "ready") == 0) {
      const char* codec = event["codec"] | "";
      const bool formatOk = std::strcmp(codec, "pcm_s16le") == 0 &&
          event["sample_rate_hz"] == SPEAKER_SAMPLE_RATE_HZ &&
          event["channels"] == 1 && event["bits_per_sample"] == 16;
      if (!formatOk) fail("Bella audio format did not match the speaker setup.");
      formatReady_ = formatOk;
    } else if (std::strcmp(type, "text_delta") == 0) {
      const char* fragment = event["text"] | "";
      appendReply(fragment);
    } else if (std::strcmp(type, "audio") == 0) {
      if (failed_) return;
      if (!formatReady_ || !audioReady || !speakerTxHandle) {
        fail("Speaker is not ready for the streamed audio.");
        return;
      }
      const char* encoded = event["data"] | "";
      const size_t encodedLength = std::strlen(encoded);
      static uint8_t pcm[MAX_AUDIO_EVENT_BYTES * 2]{};
      size_t decodedLength = 0;
      const int decodeStatus = mbedtls_base64_decode(
          pcm, MAX_AUDIO_EVENT_BYTES, &decodedLength,
          reinterpret_cast<const unsigned char*>(encoded), encodedLength);
      if (decodeStatus != 0 || decodedLength == 0 || decodedLength % 2 != 0) {
        fail("Bella audio chunk could not be decoded as PCM16.");
        return;
      }
      // Expand mono PCM16 into [left,right] stereo frames in place. Iterate
      // backwards so expansion cannot overwrite samples not yet copied.
      for (size_t source = decodedLength; source >= 2; source -= 2) {
        const uint8_t lowByte = pcm[source - 2];
        const uint8_t highByte = pcm[source - 1];
        const size_t destination = (source - 2) * 2;
        pcm[destination] = lowByte;
        pcm[destination + 1] = highByte;
        pcm[destination + 2] = lowByte;
        pcm[destination + 3] = highByte;
      }
      const size_t stereoLength = decodedLength * 2;
      size_t bytesWritten = 0;
      const esp_err_t writeStatus = i2s_channel_write(
          speakerTxHandle, pcm, stereoLength, &bytesWritten, portMAX_DELAY);
      if (writeStatus != ESP_OK || bytesWritten != stereoLength) {
        fail("Could not send the PCM audio chunk to the speaker.");
        return;
      }
      result_.audioBytes += static_cast<uint32_t>(decodedLength);
      networkSpeaking = true;
    } else if (std::strcmp(type, "complete") == 0) {
      const char* session = event["session_id"] | "";
      std::strncpy(result_.sessionId, session, sizeof(result_.sessionId) - 1);
      result_.sessionId[sizeof(result_.sessionId) - 1] = '\0';
      result_.streamCompleted = true;
      result_.ok = !failed_ && formatReady_ && result_.audioBytes > 0 && result_.text[0] != '\0';
      if (!result_.ok && !failed_) fail("Bella finished without both reply text and speaker audio.");
    } else if (std::strcmp(type, "error") == 0) {
      const char* message = event["message"] | "Bella could not finish this turn.";
      fail(message);
    }
  }

  NetworkResult& result_;
  String line_;
  bool formatReady_ = false;
  bool failed_ = false;
};

void networkRequestTask(void*) {
  const NetworkOperation operation = activeNetworkOperation;
  NetworkResult result{};
  result.operation = static_cast<uint8_t>(operation);
  result.httpStatus = -1;

  if (WiFi.status() != WL_CONNECTED) {
    result.httpStatus = -1;
    std::strncpy(result.text, "Wi-Fi is not connected.", sizeof(result.text) - 1);
  } else if (!synchronizeClock(result)) {
    // Never skip TLS certificate verification when time synchronization fails.
  } else {
    WiFiClientSecure client;
    client.useBuiltinCACertBundle();
    HTTPClient https;
    https.setConnectTimeout(operation == NetworkOperation::Health
                                ? HEALTH_CONNECT_TIMEOUT_MS : 20000);
    https.setTimeout(operation == NetworkOperation::Health
                         ? HEALTH_RESPONSE_TIMEOUT_MS : 120000);
    const String textAudioUrl = String(BACKEND_BASE_URL) + "/api/device/" +
                                BELLA_DEVICE_ID + "/text-audio";
    const char* url = operation == NetworkOperation::Health
                          ? HEALTH_URL
                          : textAudioUrl.c_str();

    if (https.begin(client, url)) {
      if (operation == NetworkOperation::Health) {
        result.httpStatus = https.GET();
        if (result.httpStatus == HTTP_CODE_OK) {
          // Read through HTTPClient so Content-Length/chunked framing is fully
          // consumed before ArduinoJson parses the response body. Parsing the
          // raw socket stream immediately after GET can see zero bytes and
          // report InvalidInput even when Render returned valid JSON.
          const String responseBody = https.getString();
          JsonDocument response;
          const DeserializationError error = deserializeJson(response, responseBody);
          result.ok = !error && response["status"] == "ok";
          std::strncpy(result.text,
                       result.ok ? "Render health check passed." : "Unexpected health response.",
                       sizeof(result.text) - 1);
          if (error) {
            const uint8_t firstByte = responseBody.isEmpty()
                                          ? 0
                                          : static_cast<uint8_t>(responseBody[0]);
            Serial.printf(
                "Render /health returned HTTP 200, but JSON parsing failed: %s "
                "(body bytes=%u, first byte=0x%02X).\n",
                error.c_str(), static_cast<unsigned>(responseBody.length()), firstByte);
          } else if (!result.ok) {
            Serial.println("Render /health JSON did not contain status=ok.");
          }
        }
      } else {
        JsonDocument requestBody;
        requestBody["text"] = pendingChatPrompt;
        requestBody["session_id"] = deviceSessionId;
        String payload;
        serializeJson(requestBody, payload);
        https.addHeader("Content-Type", "application/json");
        https.addHeader("Accept", "application/x-ndjson");
        if (std::strlen(BELLA_DEVICE_TOKEN) > 0) {
          https.addHeader("Authorization", String("Bearer ") + BELLA_DEVICE_TOKEN);
        }
        result.httpStatus = https.POST(payload);
        if (result.httpStatus == HTTP_CODE_OK) {
          NdjsonSpeakerSink sink(result);
          const int streamedBytes = https.writeToStream(&sink);
          sink.finish();
          if (streamedBytes < 0) {
            result.ok = false;
            std::snprintf(result.text, sizeof(result.text),
                          "Could not read Bella's audio stream (HTTP client %d).",
                          streamedBytes);
          }
        }
      }
      if (result.httpStatus < 0) {
        const String reason = HTTPClient::errorToString(result.httpStatus);
        std::snprintf(result.text, sizeof(result.text), "HTTPS error %d: %s",
                      result.httpStatus, reason.c_str());
        Serial.printf("HTTPS request failed: %s\n", result.text);
      } else if (result.httpStatus != HTTP_CODE_OK && !result.text[0]) {
        std::snprintf(result.text, sizeof(result.text), "HTTP status %d from Render.",
                      result.httpStatus);
        Serial.printf("Render returned HTTP status %d.\n", result.httpStatus);
      }
      https.end();
    } else {
      result.httpStatus = -3;
      std::strncpy(result.text, "HTTPS client could not start the request.",
                   sizeof(result.text) - 1);
      Serial.println(result.text);
    }
  }

  if (!result.text[0]) {
    std::snprintf(result.text, sizeof(result.text), "HTTP request failed (status %d).",
                  result.httpStatus);
  }
  networkSpeaking = false;
  // Only the main Arduino loop touches the TFT. The network task reports its
  // result through a queue, keeping all touch scanning and animation responsive.
  xQueueSend(networkResultQueue, &result, portMAX_DELAY);
  vTaskDelete(nullptr);
}

bool startNetworkRequest(NetworkOperation operation) {
  if (!networkResultQueue || networkTaskRunning) return false;
  activeNetworkOperation = operation;
  networkTaskRunning = true;
  const BaseType_t created = xTaskCreate(
      networkRequestTask, "bellaNet", 8192, nullptr, 1, nullptr);
  if (created != pdPASS) {
    networkTaskRunning = false;
    return false;
  }
  return true;
}

void startHealthCheck() {
  if (healthCheckStarted || WiFi.status() != WL_CONNECTED ||
      static_cast<int32_t>(millis() - nextHealthAttemptAt) < 0) return;
  healthCheckStarted = true;
  if (healthAttempts < 255) ++healthAttempts;
  cloudState = CloudState::CheckingBackend;
  caption = "Checking Render securely. The face keeps running locally.";
  drawStatusAndCaption();
  if (!startNetworkRequest(NetworkOperation::Health)) {
    cloudState = CloudState::Error;
    healthCheckStarted = false;
    nextHealthAttemptAt = millis() + 3000;
    caption = "Health check could not start; retrying shortly. Touch still works.";
    drawStatusAndCaption();
    Serial.println("Could not create the health-check task; retry scheduled in 3 seconds.");
  }
}

void handleNetworkResults() {
  if (!networkResultQueue) return;
  NetworkResult result{};
  while (xQueueReceive(networkResultQueue, &result, 0) == pdTRUE) {
    networkTaskRunning = false;
    if (result.operation == static_cast<uint8_t>(NetworkOperation::Health)) {
      backendReachable = result.ok;
      cloudState = result.ok ? CloudState::BackendOnline : CloudState::Error;
      if (result.ok) {
        healthCheckStarted = false;
        healthAttempts = 0;
        // An inbound health check every few minutes keeps a presentation
        // session warm when the ESP32 remains powered and connected.
        nextHealthAttemptAt = millis() + HEALTH_REFRESH_INTERVAL_MS;
        caption = "Cloud ready. Enter text in Serial Monitor; Bella streams speech to the speaker.";
      } else if (WiFi.status() == WL_CONNECTED) {
        const uint32_t retryDelay = healthRetryDelayMs();
        healthCheckStarted = false;
        nextHealthAttemptAt = millis() + retryDelay;
        caption = String("Render is slow/unavailable; retrying in ") +
                  (retryDelay / 1000) + "s. Touch still works.";
        Serial.printf("Render health check failed; next retry in %lu seconds.\n",
                      static_cast<unsigned long>(retryDelay / 1000));
      } else {
        cloudState = CloudState::WifiOffline;
        healthCheckStarted = false;
        nextHealthAttemptAt = 0;
        caption = "Wi-Fi is offline; waiting to reconnect. Touch still works.";
      }
      Serial.printf("Render /health HTTP status: %d; healthy=%s\n",
                    result.httpStatus, result.ok ? "yes" : "no");
      if (!result.ok) Serial.printf("Health diagnostic: %s\n", result.text);
    } else if (result.ok) {
      cloudState = CloudState::BackendOnline;
      caption = result.text;
      Serial.println("Bella reply:");
      Serial.println(result.text);
      if (result.sessionId[0]) deviceSessionId = result.sessionId;
      Serial.printf("Streamed %lu PCM bytes to MAX98357A at %d Hz.\n",
                    static_cast<unsigned long>(result.audioBytes), SPEAKER_SAMPLE_RATE_HZ);
    } else {
      cloudState = CloudState::Error;
      caption = result.text[0] ? result.text : "Cloud audio request failed; see Serial Monitor.";
      Serial.printf("Text/audio request failed; HTTP status: %d; detail: %s\n",
                    result.httpStatus, result.text);
      if (result.httpStatus < 0 && WiFi.status() == WL_CONNECTED) {
        // Recheck connectivity after a transport failure, but never repeat a
        // text/audio call automatically because it may already have been billed.
        backendReachable = false;
        healthCheckStarted = false;
        healthAttempts = 0;
        nextHealthAttemptAt = millis() + 1500;
        caption = "Network interrupted; checking Render again. No paid retry sent.";
      }
    }
    drawStatusAndCaption();
  }
}

void requestTextAudioTurn(const String& prompt) {
  if (prompt.isEmpty() || prompt.length() > 160) {
    Serial.println("Enter a non-empty prompt of at most 160 characters.");
    return;
  }
  if (!audioReady) {
    Serial.println("Speaker I2S is not ready; no paid model request was sent.");
    return;
  }
  if (!backendReachable || WiFi.status() != WL_CONNECTED) {
    Serial.println("Cloud is not ready; no model request was sent.");
    return;
  }
  if (networkTaskRunning) {
    Serial.println("A cloud request is still running; wait for it to finish.");
    return;
  }

  std::strncpy(pendingChatPrompt, prompt.c_str(), sizeof(pendingChatPrompt) - 1);
  pendingChatPrompt[sizeof(pendingChatPrompt) - 1] = '\0';
  resetStreamedReply();
  cloudState = CloudState::Thinking;
  networkSpeaking = false;
  caption = "Sending text to GPT Audio Mini; the reply will stream to the speaker.";
  drawStatusAndCaption();
  if (startNetworkRequest(NetworkOperation::TextAudio)) {
    Serial.println("One GPT Audio Mini request started; text and speaker audio stream from Render.");
  } else {
    cloudState = CloudState::Error;
    caption = "Could not start the background chat request.";
    drawStatusAndCaption();
    Serial.println("Could not create the chat task; no HTTP request was sent.");
  }
}

void scanTouchPads(uint32_t now) {
  constexpr uint32_t debounceMs = 45;
  constexpr uint32_t expressionMs = 2300;
  for (TouchPad& pad : touchPads) {
    const bool reading = digitalRead(pad.pin) == HIGH;
    if (reading != pad.rawState) {
      pad.rawState = reading;
      pad.lastChangeAt = now;
    }
    if (reading != pad.stableState && now - pad.lastChangeAt >= debounceMs) {
      pad.stableState = reading;
      if (pad.stableState) {
        faceExpression = pad.expression;
        faceExpressionUntil = now + expressionMs;
        eyesClosed = false;
        drawFace();
        Serial.printf("Touch %s on GPIO%d -> %s expression (local)\n",
                      pad.name, pad.pin,
                      pad.expression == FaceExpression::Love ? "love" :
                      pad.expression == FaceExpression::LookLeft ? "look-left" :
                      pad.expression == FaceExpression::LookRight ? "look-right" : "happy");
      }
    }
  }
  if (faceExpression != FaceExpression::Idle &&
      static_cast<int32_t>(now - faceExpressionUntil) >= 0) {
    faceExpression = FaceExpression::Idle;
    eyesClosed = false;
    drawFace();
  }
}

void pollWifiAndBackend() {
  const uint32_t now = millis();
  if (!wifiConfigured()) return;

  if (WiFi.status() == WL_CONNECTED) {
    if (cloudState == CloudState::WifiConnecting || cloudState == CloudState::WifiOffline) {
      Serial.print("Wi-Fi connected; local address: ");
      Serial.println(WiFi.localIP());
      if (cloudState == CloudState::WifiOffline) {
        caption = "Wi-Fi restored; reconnecting to Bella Cloud.";
        drawStatusAndCaption();
      }
    }
    wifiTimeoutReported = false;
    startHealthCheck();
  } else {
    if (healthCheckStarted && !networkTaskRunning) {
      healthCheckStarted = false;
      backendReachable = false;
      healthAttempts = 0;
      nextHealthAttemptAt = 0;
    }
    if (cloudState == CloudState::WifiConnecting &&
        now - wifiStartedAt >= 25000 && !wifiTimeoutReported) {
      wifiTimeoutReported = true;
      cloudState = CloudState::WifiOffline;
      caption = "Wi-Fi not ready. Face and touch expressions still work locally.";
      drawStatusAndCaption();
      Serial.println("Wi-Fi connection timed out; local touch display remains active.");
    } else if (cloudState != CloudState::WifiConnecting &&
               cloudState != CloudState::WifiOffline) {
      backendReachable = false;
      cloudState = CloudState::WifiOffline;
      caption = "Wi-Fi dropped; waiting for automatic reconnect. Touch still works.";
      drawStatusAndCaption();
      Serial.println("Wi-Fi disconnected; ESP32 auto-reconnect remains enabled.");
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(30);
  delay(300);
  for (TouchPad& pad : touchPads) {
    pinMode(pad.pin, INPUT);  // TTP223 digital outputs: HIGH while touched.
    const bool initial = digitalRead(pad.pin) == HIGH;
    pad.rawState = initial;
    pad.stableState = initial;
    pad.lastChangeAt = millis();
  }
  networkResultQueue = xQueueCreate(2, sizeof(NetworkResult));

  SPI.begin(TFT_SCK, TFT_MISO, TFT_MOSI, TFT_CS);
  tft.begin(10000000);
  tft.setRotation(1);  // Expected panel view: 320 x 240 landscape.
  tft.setTextWrap(false);
  drawScreen();
  audioReady = setupSpeakerOutput();
  deviceSessionId = String("bella-") + BELLA_DEVICE_ID;
  nextBlinkAt = millis() + 3500;
  Serial.println();
  Serial.println("Bella cloud + TFT + local touch + speaker test (classic ESP32 only).");
  Serial.println("Touch mapping: GPIO14=head/love, GPIO33=left/look-left, GPIO32=right/look-right, GPIO27=chest/happy.");
  Serial.println("Touch expressions are local. No microphone, servo, motor, or camera code is active.");
  Serial.println("Enter a short prompt and press Enter to send one GPT Audio Mini text-to-audio turn.");
  Serial.println("Each entered prompt makes one paid OpenRouter model request; health checks do not.");
  if (!audioReady) Serial.println("Speaker output is unavailable; text prompts will not be sent.");
  if (!networkResultQueue) Serial.println("Warning: could not create network-result queue; touch remains local.");

  startWifi();
}

void loop() {
  const uint32_t now = millis();
  scanTouchPads(now);
  handleNetworkResults();
  pollWifiAndBackend();

  if (networkTaskRunning && networkSpeaking && cloudState != CloudState::Speaking) {
    cloudState = CloudState::Speaking;
    drawStatusHeader();
  }

  char liveReply[640]{};
  if (takeStreamedReplySnapshot(liveReply, sizeof(liveReply))) {
    if (!firstPartialCaptionDrawn || now - lastPartialCaptionDrawAt >= 180) {
      caption = liveReply;
      drawCaption();  // Repaint only caption rows whose text changed.
      firstPartialCaptionDrawn = true;
      lastPartialCaptionDrawAt = now;
    }
  }

  if (faceExpression != FaceExpression::Happy) {
    if (!eyesClosed && now >= nextBlinkAt) {
      eyesClosed = true;
      drawFace();
      blinkEndsAt = now + 145;
    } else if (eyesClosed && now >= blinkEndsAt) {
      eyesClosed = false;
      drawFace();
      nextBlinkAt = now + 2600 + random(0, 2400);
    }
  }

  if (Serial.available()) {
    String prompt = Serial.readStringUntil('\n');
    prompt.trim();
    if (prompt.length()) requestTextAudioTurn(prompt);
  }
  delay(5);
}
