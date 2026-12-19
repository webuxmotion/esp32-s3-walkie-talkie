#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <ESP_I2S.h>
#include <codec2.h>
#include "web_ui.h"

// ================= НАЛАШТУВАННЯ WI-FI =================
// http://192.168.4.1
const char *STA_SSID = "";
const char *STA_PASS = "";

const char *AP_SSID = "ESP32-WalkieTalkie";
const char *AP_PASS = "12345678";

// ================= ПІНИ ЗАЛІЗА =================
#define MIC_WS 4
#define MIC_SCK 5
#define MIC_SD 6

#define SPK_LRC 15
#define SPK_BCLK 16
#define SPK_DIN 17

#define PTT_PIN 1

// ================= ПІНИ ДИСПЛЕЯ 1.3" ST7789 (240x240) =================
#define TFT_SCK 40
#define TFT_MOSI 41
#define TFT_RES 42
#define TFT_DC 2
#define TFT_BLK 14

// ================= КОНСТАНТИ АУДІО =================
#define I2S_SAMPLE_RATE 16000
#define MAX_RECORD_SEC 10
#define CHUNK_SAMPLES 256
#define WAVE_POINTS 120

// ================= ЖИВІ ПАРАМЕТРИ (ЗМІНЮЮТЬСЯ З WEB UI) =================
volatile float cfgMicGain = 2.1f;
volatile float cfgSpkVolume = 2.2f;
volatile float cfgHpfAlpha = 0.74f;
volatile int cfgPlayDelayMs = 1000;
volatile int cfgCodecBitrate = 3200;
bool codecNeedsReinit = false;
volatile bool triggerReplay = false;

// ================= СТАТИСТИКА ТА ТЕЛЕМЕТРІЯ =================
String currentStatus = "READY";
String ipAddressStr = "192.168.4.1";
float lastDurationSec = 0.0f;
int lastPeakLevel = 0;
size_t lastRawBytes = 0;
size_t lastCompBytes = 0;
size_t lastFramesCount = 0;
int lastBytesPerFrame = 8;
float lastCompressionRatio = 0.0f;
float lastBitrateBps = 0.0f;
unsigned long lastEncodeMs = 0;
int16_t waveHistory[WAVE_POINTS] = {0};

#define LOG_LINES 18
String logBuffer[LOG_LINES];
int logIndex = 0;

// Окремий контролер SPI для екрана (не заважає основному FSPI для майбутнього LoRa)
SPIClass tftSPI(HSPI);
Adafruit_ST7789 tft = Adafruit_ST7789(&tftSPI, -1, TFT_DC, TFT_RES);

WebServer server(80);
I2SClass micI2S;
I2SClass spkI2S;
struct CODEC2 *c2 = nullptr;

const size_t MAX_PCM16_SAMPLES = I2S_SAMPLE_RATE * MAX_RECORD_SEC;
int16_t *rawPcm16Buffer = nullptr;
uint8_t *compressedBuffer = nullptr;

int32_t micRawBuffer[CHUNK_SAMPLES];
int16_t frame8k[320];
int16_t outChunk16k[640];
int16_t silence[CHUNK_SAMPLES] = {0};

float hpPrevIn = 0.0f;
float hpPrevOut = 0.0f;

void addLog(const String &msg)
{
  Serial.println(msg);
  logBuffer[logIndex] = msg;
  logIndex = (logIndex + 1) % LOG_LINES;
}

// ================= ОНОВЛЕННЯ ІНТЕРФЕЙСУ НА IPS-ЕКРАНІ =================
void updateDisplay()
{
  // Верхня панель (бітрейт і IP-адреса)
  tft.fillRect(0, 0, 240, 36, 0x10A2);
  tft.setTextSize(2);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(8, 10);
  tft.printf("C2:%d", cfgCodecBitrate);

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(135, 14);
  tft.print(ipAddressStr);

  // Центральний індикатор статусу
  uint16_t badgeColor = 0x05E0; // Зелений (READY)
  uint16_t textColor = ST77XX_BLACK;
  if (currentStatus == "REC")
  {
    badgeColor = ST77XX_RED;
    textColor = ST77XX_WHITE;
  }
  if (currentStatus == "WAIT")
  {
    badgeColor = ST77XX_YELLOW;
    textColor = ST77XX_BLACK;
  }
  if (currentStatus == "PLAY")
  {
    badgeColor = ST77XX_CYAN;
    textColor = ST77XX_BLACK;
  }

  tft.fillRoundRect(16, 48, 208, 56, 10, badgeColor);
  tft.setTextSize(3);
  tft.setTextColor(textColor);
  int16_t x1, y1;
  uint16_t w, h;
  tft.getTextBounds(currentStatus, 0, 0, &x1, &y1, &w, &h);
  tft.setCursor((240 - w) / 2, 65);
  tft.print(currentStatus);

  // Нижня панель телеметрії
  tft.fillRect(0, 114, 240, 126, ST77XX_BLACK);
  tft.setTextSize(2);
  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(12, 120);
  tft.printf("Time: %.2f s", lastDurationSec);

  tft.setCursor(12, 146);
  tft.setTextColor(0x07FF);
  tft.printf("LoRa: %u B", lastCompBytes);

  tft.setTextSize(1);
  tft.setTextColor(0xBDF7);
  tft.setCursor(12, 174);
  tft.printf("MIC:%.1f  SPK:%.1f  HPF:%.2f", cfgMicGain, cfgSpkVolume, cfgHpfAlpha);

  // Шкала пікового рівня мікрофона (VU-метр)
  tft.drawRect(12, 196, 216, 22, ST77XX_WHITE);
  int barW = map(constrain(lastPeakLevel, 0, 32767), 0, 32767, 0, 212);
  uint16_t barCol = ST77XX_GREEN;
  if (lastPeakLevel > 22000)
    barCol = ST77XX_YELLOW;
  if (lastPeakLevel > 30000)
    barCol = ST77XX_RED;
  if (barW > 0)
    tft.fillRect(14, 198, barW, 18, barCol);
}

int getCodec2ModeFromBitrate(int bps)
{
  if (bps == 1200)
    return CODEC2_MODE_1200;
  if (bps == 1600)
    return CODEC2_MODE_1600;
  if (bps == 2400)
    return CODEC2_MODE_2400;
  return CODEC2_MODE_3200;
}

void initCodec2()
{
  if (c2 != nullptr)
  {
    codec2_destroy(c2);
    c2 = nullptr;
  }
  c2 = codec2_create(getCodec2ModeFromBitrate(cfgCodecBitrate));
  if (c2 != nullptr)
  {
    lastBytesPerFrame = (codec2_bits_per_frame(c2) + 7) / 8;
    addLog("[CODEC2] Режим " + String(cfgCodecBitrate) + " bps (" + String(lastBytesPerFrame) + " Б/кадр)");
  }
}

int16_t applyHighPassFilter(int16_t input)
{
  float alpha = cfgHpfAlpha;
  if (alpha <= 0.01f)
    return input;
  float out = alpha * (hpPrevOut + (float)input - hpPrevIn);
  hpPrevIn = (float)input;
  hpPrevOut = out;
  return (int16_t)constrain((int32_t)out, -32768, 32767);
}

void setupWebServer()
{
  server.on("/", HTTP_GET, []()
            { server.send_P(200, "text/html", INDEX_HTML); });

  server.on("/api/config", HTTP_GET, []()
            {
    if (server.hasArg("mic"))   cfgMicGain = server.arg("mic").toFloat();
    if (server.hasArg("spk"))   cfgSpkVolume = server.arg("spk").toFloat();
    if (server.hasArg("hpf"))   cfgHpfAlpha = server.arg("hpf").toFloat();
    if (server.hasArg("delay")) cfgPlayDelayMs = server.arg("delay").toInt();
    if (server.hasArg("bitrate")) {
      int newBr = server.arg("bitrate").toInt();
      if (newBr != cfgCodecBitrate) {
        cfgCodecBitrate = newBr;
        codecNeedsReinit = true;
      }
    }
    addLog("[CFG] MIC=" + String(cfgMicGain, 1) + " | SPK=" + String(cfgSpkVolume, 1) + " | HPF=" + String(cfgHpfAlpha, 2) + " | " + String(cfgCodecBitrate) + "bps");
    updateDisplay();
    server.send(200, "text/plain", "OK"); });

  server.on("/api/replay", HTTP_GET, []()
            {
    if (lastFramesCount > 0) {
      triggerReplay = true;
      addLog("[WEB] Запит на повторне відтворення...");
    }
    server.send(200, "text/plain", "OK"); });

  server.on("/api/state", HTTP_GET, []()
            {
    JsonDocument doc;
    doc["status"] = currentStatus;
    doc["rawBytes"] = lastRawBytes;
    doc["duration"] = lastDurationSec;
    doc["compBytes"] = lastCompBytes;
    doc["frames"] = lastFramesCount;
    doc["bpf"] = lastBytesPerFrame;
    doc["ratio"] = lastCompressionRatio;
    doc["loraRate"] = lastBitrateBps;
    doc["encMs"] = lastEncodeMs;
    doc["peak"] = lastPeakLevel;

    doc["cfgMic"] = cfgMicGain;
    doc["cfgSpk"] = cfgSpkVolume;
    doc["cfgHpf"] = cfgHpfAlpha;
    doc["cfgDelay"] = cfgPlayDelayMs;
    doc["cfgBitrate"] = cfgCodecBitrate;

    JsonArray waveArr = doc["wave"].to<JsonArray>();
    for (int i = 0; i < WAVE_POINTS; i++) {
      waveArr.add(waveHistory[i]);
    }

    JsonArray logsArr = doc["logs"].to<JsonArray>();
    for (int i = 0; i < LOG_LINES; i++) {
      int idx = (logIndex + i) % LOG_LINES;
      if (logBuffer[idx].length() > 0) {
        logsArr.add(logBuffer[idx]);
      }
    }

    String jsonOut;
    serializeJson(doc, jsonOut);
    server.send(200, "application/json", jsonOut); });

  server.begin();
}

void playDecodedAudio()
{
  if (lastFramesCount == 0 || c2 == nullptr)
    return;

  currentStatus = "PLAY";
  updateDisplay();
  addLog("[PLAY] Розшифровка Codec2 та відтворення...");

  int nsam = codec2_samples_per_frame(c2);
  int nbyte = lastBytesPerFrame;
  int outSamples16k = nsam * 2;
  float vol = cfgSpkVolume;

  for (size_t f = 0; f < lastFramesCount; f++)
  {
    server.handleClient();
    codec2_decode(c2, frame8k, &compressedBuffer[f * nbyte]);

    for (int j = 0; j < nsam; j++)
    {
      int32_t s1 = (int32_t)(frame8k[j] * vol);
      int16_t nextSample = (j + 1 < nsam) ? frame8k[j + 1] : frame8k[j];
      int32_t s2 = (int32_t)(((int32_t)frame8k[j] + nextSample) / 2 * vol);

      outChunk16k[j * 2] = constrain(s1, -32768, 32767);
      outChunk16k[j * 2 + 1] = constrain(s2, -32768, 32767);
    }

    spkI2S.write((uint8_t *)outChunk16k, outSamples16k * sizeof(int16_t));
  }

  for (int i = 0; i < 4; i++)
  {
    spkI2S.write((uint8_t *)silence, sizeof(silence));
  }

  currentStatus = "READY";
  updateDisplay();
  addLog("[READY] Готово.");
}

void setup()
{
  Serial.begin(115200);
  delay(500);

  pinMode(PTT_PIN, INPUT_PULLUP);

  // Ініціалізація 1.3" IPS-дисплея ST7789 (240x240, SPI_MODE3 без CS)
  pinMode(TFT_BLK, OUTPUT);
  digitalWrite(TFT_BLK, HIGH);
  tftSPI.begin(TFT_SCK, -1, TFT_MOSI, -1);
  tft.init(240, 240, SPI_MODE3);
  tft.setRotation(0); // Якщо зображення перевернуте — змініть 0 на 1, 2 або 3
  tft.fillScreen(ST77XX_BLACK);

  initCodec2();

  rawPcm16Buffer = (int16_t *)ps_malloc(MAX_PCM16_SAMPLES * sizeof(int16_t));
  compressedBuffer = (uint8_t *)ps_malloc(32768);
  if (rawPcm16Buffer == nullptr || compressedBuffer == nullptr)
  {
    Serial.println("[ERROR] Помилка виділення PSRAM!");
    while (true)
      delay(1000);
  }

  micI2S.setPins(MIC_SCK, MIC_WS, -1, MIC_SD);
  micI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);

  spkI2S.setPins(SPK_BCLK, SPK_LRC, SPK_DIN, -1);
  spkI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);

  if (strlen(STA_SSID) > 0)
  {
    WiFi.mode(WIFI_STA);
    WiFi.begin(STA_SSID, STA_PASS);
    addLog("[WIFI] Підключення до " + String(STA_SSID) + "...");
    int tries = 0;
    while (WiFi.status() != WL_CONNECTED && tries++ < 20)
      delay(500);
  }

  if (WiFi.status() == WL_CONNECTED)
  {
    ipAddressStr = WiFi.localIP().toString();
    addLog("[WIFI] Підключено! Web UI: http://" + ipAddressStr);
  }
  else
  {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    ipAddressStr = WiFi.softAPIP().toString();
    addLog("[WIFI] Точка доступу: " + String(AP_SSID) + " (пароль: " + String(AP_PASS) + ")");
    addLog("[WIFI] Відкрийте в браузері: http://" + ipAddressStr);
  }
  setupWebServer();
  updateDisplay();
  addLog("[READY] Система готова. Натисніть кнопку PTT на GPIO 1...");
}
void loop()
{
  server.handleClient();
  if (codecNeedsReinit)
  {
    codecNeedsReinit = false;
    lastFramesCount = 0;
    initCodec2();
    updateDisplay();
  }
  if (triggerReplay)
  {
    triggerReplay = false;
    playDecodedAudio();
  }
  if (digitalRead(PTT_PIN) == LOW)
  {
    delay(30);
    if (digitalRead(PTT_PIN) != LOW)
      return;
    hpPrevIn = 0.0f;
    hpPrevOut = 0.0f;
    currentStatus = "REC";
    updateDisplay();
    addLog("[REC] Запис голосу...");
    size_t recordedSamples16k = 0;
    int16_t peakLevel = 0;
    unsigned long startTime = millis();
    float gain = cfgMicGain;
    while (digitalRead(PTT_PIN) == LOW &&
           (millis() - startTime < MAX_RECORD_SEC * 1000UL) &&
           recordedSamples16k < MAX_PCM16_SAMPLES)
    {
      size_t bytesRead = micI2S.readBytes((char *)micRawBuffer, sizeof(micRawBuffer));
      int samplesRead = bytesRead / sizeof(int32_t);
      for (int i = 0; i < samplesRead && recordedSamples16k < MAX_PCM16_SAMPLES; i++)
      {
        int32_t raw16 = constrain(micRawBuffer[i] >> 14, -32768, 32767);
        int16_t filtered = applyHighPassFilter((int16_t)raw16);
        int16_t finalSample = (int16_t)constrain((int32_t)(filtered * gain), -32768, 32767);
        if (abs(finalSample) > peakLevel)
          peakLevel = abs(finalSample);
        rawPcm16Buffer[recordedSamples16k++] = finalSample;
      }
    }
    lastDurationSec = (float)recordedSamples16k / I2S_SAMPLE_RATE;
    lastRawBytes = recordedSamples16k * sizeof(int16_t);
    lastPeakLevel = peakLevel;
    memset(waveHistory, 0, sizeof(waveHistory));
    if (recordedSamples16k > 0)
    {
      size_t step = max((size_t)1, recordedSamples16k / WAVE_POINTS);
      for (int p = 0; p < WAVE_POINTS; p++)
      {
        int16_t localMax = 0;
        size_t sStart = p * step;
        size_t sEnd = min(recordedSamples16k, sStart + step);
        for (size_t k = sStart; k < sEnd; k++)
        {
          if (abs(rawPcm16Buffer[k]) > localMax)
            localMax = abs(rawPcm16Buffer[k]);
        }
        waveHistory[p] = localMax;
      }
    }
    addLog("[STOP] Запис: " + String(lastDurationSec, 2) + " с | Пік: " + String(peakLevel));
    unsigned long encodeStart = micros();
    int nsam = codec2_samples_per_frame(c2);
    int nbyte = lastBytesPerFrame;
    lastCompBytes = 0;
    lastFramesCount = 0;
    for (size_t pos = 0; pos + (nsam * 2) <= recordedSamples16k; pos += (nsam * 2))
    {
      for (int j = 0; j < nsam; j++)
      {
        int32_t avg = ((int32_t)rawPcm16Buffer[pos + j * 2] + rawPcm16Buffer[pos + j * 2 + 1]) / 2;
        frame8k[j] = (int16_t)avg;
      }
      codec2_encode(c2, &compressedBuffer[lastCompBytes], frame8k);
      lastCompBytes += nbyte;
      lastFramesCount++;
    }
    lastEncodeMs = (micros() - encodeStart) / 1000;
    lastCompressionRatio = (lastCompBytes > 0) ? ((float)lastRawBytes / lastCompBytes) : 0.0f;
    lastBitrateBps = (lastDurationSec > 0) ? ((float)lastCompBytes / lastDurationSec) : 0.0f;
    addLog("[CODEC2] " + String(lastRawBytes) + " Б -> " + String(lastCompBytes) + " Б (" + String(lastCompressionRatio, 1) + "x, " + String(lastEncodeMs) + " мс)");
    currentStatus = "WAIT";
    updateDisplay();
    unsigned long waitStart = millis();
    while (millis() - waitStart < (unsigned long)cfgPlayDelayMs)
    {
      server.handleClient();
      delay(10);
    }
    playDecodedAudio();
    while (digitalRead(PTT_PIN) == LOW)
    {
      server.handleClient();
      delay(20);
    }
  }
  delay(5);
}