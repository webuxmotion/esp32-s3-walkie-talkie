#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <ESP_I2S.h>
#include <codec2.h>
#include <math.h>

// ================= ПІНИ АУДІО (I2S) =================
#define MIC_WS 4
#define MIC_SCK 5
#define MIC_SD 6

#define SPK_LRC 15
#define SPK_BCLK 16
#define SPK_DIN 17

// ================= 4 КНОПКИ (КВАДРАТ) =================
//  [1: UP]   --- [2: BACK / PTT]
//  [3: DOWN] --- [4: OK]
#define BTN_UP 7   // Кнопка 1: Вгору / +
#define BTN_BACK 1 // Кнопка 2: Назад / PTT на головному екрані
#define BTN_DOWN 8 // Кнопка 3: Вниз / -
#define BTN_OK 9   // Кнопка 4: Вибір / OK

// ================= ПІНИ ДИСПЛЕЯ 1.3" ST7789 (240x240) =================
#define TFT_SCK 40
#define TFT_MOSI 41
#define TFT_RES 42
#define TFT_DC 2
#define TFT_BLK 14

// ================= ВИМІРЮВАННЯ НАПРУГИ (ADC1_CH9) =================
#define BAT_ADC_PIN 10
// Базове значення для двох резисторів по 40 кОм: (40 + 40) / 40 = 2.0f
// За потреби відкалібруй: 2.0f * (V_mult / V_esp)
#define BAT_DIVIDER_RATIO 2.058f
#define BAT_LOW_VOLTAGE 3.4f

// ================= КОНСТАНТИ АУДІО ТА АРХІВУ =================
#define I2S_SAMPLE_RATE 16000
#define MAX_RECORD_SEC 10
#define CHUNK_SAMPLES 256
#define MAX_FRAME_8K 320
#define MAX_MESSAGES 10
#define MAX_COMP_BYTES 4096 // Макс. розмір 1 стисненого запису (10с @ 3200bps = 4000 Б)

// ================= КОЛЬОРИ ТЕМИ (DARK / GRAY / WHITE / YELLOW) =================
#define COL_BG 0x0000          // Чорний фон
#define COL_PANEL 0x18E3       // Темно-сіра панель
#define COL_ROW_SEL 0x3186     // Сірий фон виділеного рядка
#define COL_BORDER 0x4208      // Сіра рамка
#define COL_GRAY_TEXT 0x9CD3   // Світло-сірий текст
#define COL_WHITE 0xFFFF       // Білий
#define COL_YELLOW 0xFFE0      // Яскраво-жовтий акцент
#define COL_YELLOW_DARK 0x4200 // Темно-жовтий фон при редагуванні

// ================= КОНФІГУРАЦІЯ LOVYANGFX =================
class LGFX : public lgfx::LGFX_Device
{
  lgfx::Panel_ST7789 _panel_instance;
  lgfx::Bus_SPI _bus_instance;
  lgfx::Light_PWM _light_instance;

public:
  LGFX(void)
  {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host = SPI3_HOST;
      cfg.spi_mode = 3;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = true;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = TFT_SCK;
      cfg.pin_mosi = TFT_MOSI;
      cfg.pin_miso = -1;
      cfg.pin_dc = TFT_DC;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }

    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs = -1;
      cfg.pin_rst = TFT_RES;
      cfg.pin_busy = -1;
      cfg.panel_width = 240;
      cfg.panel_height = 240;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = false;
      cfg.invert = true;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;
      _panel_instance.config(cfg);
    }

    {
      auto cfg = _light_instance.config();
      cfg.pin_bl = TFT_BLK;
      cfg.invert = false;
      cfg.freq = 44100;
      cfg.pwm_channel = 7;
      _light_instance.config(cfg);
      _panel_instance.setLight(&_light_instance);
    }

    setPanel(&_panel_instance);
  }
};

LGFX tft;
LGFX_Sprite canvas(&tft);

// ================= ПРОФІЛІ ТА ПАРАМЕТРИ =================
struct RadioProfile
{
  const char *name;
  int bitrate;
  float micGain;
  float spkVol;
  float hpfAlpha;
  int delayMs;
};

RadioProfile profiles[3] = {
    {"P1:STD", 3200, 2.0f, 2.2f, 0.74f, 400},
    {"P2:LONG", 1200, 2.8f, 2.5f, 0.80f, 400},
    {"P3:LOUD", 2400, 1.5f, 3.2f, 0.86f, 250}};

int currentProfileIdx = 0;
int cfgBrightnessPct = 80; // 10..100%

float batteryVoltage = 0.0f;
unsigned long lastBatReadMs = 0;

// ================= ІСТОРІЯ ПОВІДОМЛЕНЬ (10 СЛОТІВ) =================
struct VoiceMsg
{
  bool valid;
  uint32_t id;
  int bitrate;
  float durationSec;
  size_t compBytes;
  size_t framesCount;
  int bytesPerFrame;
  uint8_t *data;
};

VoiceMsg msgHistory[MAX_MESSAGES];
int msgCount = 0;
uint32_t nextMsgId = 1;
int selectedMsgIdx = 0;
int msgScrollOffset = 0;

// ================= СТАНИ ІНТЕРФЕЙСУ =================
enum UiScreen
{
  SCREEN_HOME = 0,
  SCREEN_MESSAGES,
  SCREEN_MENU,
  SCREEN_EDIT
};

enum MenuItem
{
  MENU_PROFILE = 0,
  MENU_BITRATE,
  MENU_MIC_GAIN,
  MENU_SPK_VOL,
  MENU_HPF,
  MENU_DELAY,
  MENU_BRIGHT,
  MENU_COUNT
};

UiScreen currentScreen = SCREEN_HOME;
int selectedMenu = 0;
int menuScrollOffset = 0;
const int VISIBLE_MENU_ROWS = 5;

String radioStatus = "READY";
int lastPeakLevel = 0;

// ================= ОБ'ЄКТИ ТА БУФЕРИ =================
I2SClass micI2S;
I2SClass spkI2S;
struct CODEC2 *c2 = nullptr;
int activeCodecBitrate = 0;

const size_t MAX_PCM16_SAMPLES = I2S_SAMPLE_RATE * MAX_RECORD_SEC;
int16_t *rawPcm16Buffer = nullptr;

int32_t micRawBuffer[CHUNK_SAMPLES];
int16_t frame8k[MAX_FRAME_8K];
int16_t outChunk16k[MAX_FRAME_8K * 2];
int16_t silence[CHUNK_SAMPLES] = {0};

float hpPrevIn = 0.0f;
float hpPrevOut = 0.0f;

unsigned long lastBtnTime = 0;
const unsigned long DEBOUNCE_MS = 150;

// ================= ДОПОМІЖНІ ФУНКЦІЇ =================
void applyBrightness()
{
  uint8_t pwm = map(constrain(cfgBrightnessPct, 10, 100), 10, 100, 25, 255);
  tft.setBrightness(pwm);
}

void updateBatteryVoltage(bool force = false)
{
  unsigned long now = millis();
  if (!force && (now - lastBatReadMs < 2000))
    return;
  lastBatReadMs = now;

  uint32_t mvSum = 0;
  for (int i = 0; i < 16; i++)
  {
    mvSum += analogReadMilliVolts(BAT_ADC_PIN);
  }
  float pinVoltage = (mvSum / 16.0f) / 1000.0f;
  float measured = pinVoltage * BAT_DIVIDER_RATIO;

  if (batteryVoltage < 0.1f)
    batteryVoltage = measured;
  else
    batteryVoltage = batteryVoltage * 0.7f + measured * 0.3f;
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

void ensureCodec2(int targetBitrate)
{
  if (c2 != nullptr && activeCodecBitrate == targetBitrate)
    return;
  if (c2 != nullptr)
  {
    codec2_destroy(c2);
    c2 = nullptr;
  }
  c2 = codec2_create(getCodec2ModeFromBitrate(targetBitrate));
  activeCodecBitrate = targetBitrate;
}

int16_t applyHighPassFilter(int16_t input, float alpha)
{
  if (alpha <= 0.01f)
    return input;
  float out = alpha * (hpPrevOut + (float)input - hpPrevIn);
  hpPrevIn = (float)input;
  hpPrevOut = out;
  return (int16_t)constrain((int32_t)out, -32768, 32767);
}

// Зсув історії та збереження нового повідомлення в індекс [0]
void storeNewMessage(int16_t *pcmSamples, size_t sampleCount)
{
  if (sampleCount == 0)
    return;

  // Зберігаємо вказівник на найстаріший буфер (останній слот) для повторного використання
  uint8_t *recycledPtr = msgHistory[MAX_MESSAGES - 1].data;

  for (int i = MAX_MESSAGES - 1; i > 0; i--)
  {
    msgHistory[i] = msgHistory[i - 1];
  }

  msgHistory[0].data = recycledPtr;
  RadioProfile &prof = profiles[currentProfileIdx];
  ensureCodec2(prof.bitrate);

  int nsam = codec2_samples_per_frame(c2);
  int nbyte = (codec2_bits_per_frame(c2) + 7) / 8;
  size_t compBytes = 0;
  size_t framesCount = 0;

  for (size_t pos = 0; pos + (nsam * 2) <= sampleCount && (compBytes + nbyte) <= MAX_COMP_BYTES; pos += (nsam * 2))
  {
    for (int j = 0; j < nsam; j++)
    {
      int32_t avg = ((int32_t)pcmSamples[pos + j * 2] + pcmSamples[pos + j * 2 + 1]) / 2;
      frame8k[j] = (int16_t)avg;
    }
    codec2_encode(c2, &msgHistory[0].data[compBytes], frame8k);
    compBytes += nbyte;
    framesCount++;
  }

  msgHistory[0].valid = true;
  msgHistory[0].id = nextMsgId++;
  msgHistory[0].bitrate = prof.bitrate;
  msgHistory[0].durationSec = (float)sampleCount / I2S_SAMPLE_RATE;
  msgHistory[0].compBytes = compBytes;
  msgHistory[0].framesCount = framesCount;
  msgHistory[0].bytesPerFrame = nbyte;

  if (msgCount < MAX_MESSAGES)
    msgCount++;
  selectedMsgIdx = 0;
  msgScrollOffset = 0;
}

// ================= ВІДМАЛЬОВКА ЕКРАНІВ =================
void drawHomeScreen()
{
  canvas.fillScreen(COL_BG);
  RadioProfile &prof = profiles[currentProfileIdx];

  // Верхня шапка (Профіль та бітрейт)
  canvas.fillRect(0, 0, 240, 34, COL_PANEL);
  canvas.drawFastHLine(0, 34, 240, COL_BORDER);
  canvas.setTextSize(2);
  canvas.setTextColor(COL_YELLOW);
  canvas.setCursor(10, 9);
  canvas.print(prof.name);

  canvas.setTextColor(COL_WHITE);
  canvas.setCursor(125, 9);
  canvas.printf("%d bps", prof.bitrate);

  // Центральний індикатор статусу
  uint16_t boxBg = COL_PANEL;
  uint16_t boxBorder = COL_BORDER;
  uint16_t statusTextCol = COL_WHITE;

  if (radioStatus == "REC")
  {
    boxBg = COL_YELLOW;
    boxBorder = COL_WHITE;
    statusTextCol = COL_BG;
  }
  else if (radioStatus == "PLAY")
  {
    boxBg = COL_WHITE;
    boxBorder = COL_YELLOW;
    statusTextCol = COL_BG;
  }
  else if (radioStatus == "WAIT")
  {
    boxBg = COL_ROW_SEL;
    boxBorder = COL_YELLOW;
    statusTextCol = COL_YELLOW;
  }

  canvas.fillRoundRect(16, 44, 208, 52, 8, boxBg);
  canvas.drawRoundRect(16, 44, 208, 52, 8, boxBorder);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(3);
  canvas.setTextColor(statusTextCol);
  canvas.drawString(radioStatus, 120, 70);
  canvas.setTextDatum(TL_DATUM);

  // Інформація про останній запис
  canvas.setTextSize(2);
  if (msgCount > 0)
  {
    canvas.setTextColor(COL_WHITE);
    canvas.setCursor(14, 108);
    canvas.printf("#%lu  %.1fs", msgHistory[0].id, msgHistory[0].durationSec);

    canvas.setTextColor(COL_YELLOW);
    canvas.setCursor(14, 132);
    canvas.printf("LoRa: %u B", msgHistory[0].compBytes);
  }
  else
  {
    canvas.setTextColor(COL_GRAY_TEXT);
    canvas.setCursor(14, 118);
    canvas.print("No messages yet");
  }

  canvas.setTextSize(1);
  canvas.setTextColor(batteryVoltage < BAT_LOW_VOLTAGE ? COL_YELLOW : COL_GRAY_TEXT);
  canvas.setCursor(14, 158);
  canvas.printf("MIC:%.1fx SPK:%.1fx BL:%d%% %.2fV",
                prof.micGain, prof.spkVol, cfgBrightnessPct, batteryVoltage);

  // VU-метр (Сіра рамка + жовта шкала)
  canvas.drawRect(14, 174, 212, 18, COL_BORDER);
  int barW = map(constrain(lastPeakLevel, 0, 32767), 0, 32767, 0, 208);
  if (barW > 0)
  {
    canvas.fillRect(16, 176, barW, 14, (lastPeakLevel > 29000) ? COL_WHITE : COL_YELLOW);
  }

  // Нижня панель навігації
  canvas.fillRect(0, 204, 240, 36, COL_PANEL);
  canvas.drawFastHLine(0, 204, 240, COL_BORDER);
  canvas.setTextSize(1);
  canvas.setTextColor(COL_GRAY_TEXT);
  canvas.setCursor(8, 210);
  canvas.printf("[1/3] History (%d)", msgCount);
  canvas.setTextColor(COL_YELLOW);
  canvas.setCursor(142, 210);
  canvas.print("[2] PTT (Hold)");
  canvas.setTextColor(COL_WHITE);
  canvas.setCursor(142, 224);
  canvas.print("[4] Settings");
}

void drawMessagesScreen()
{
  canvas.fillScreen(COL_BG);
  // Шапка
  canvas.fillRect(0, 0, 240, 34, COL_PANEL);
  canvas.drawFastHLine(0, 34, 240, COL_BORDER);
  canvas.setTextSize(2);
  canvas.setTextColor(COL_YELLOW);
  canvas.setCursor(10, 9);
  canvas.printf("HISTORY (%d/%d)", msgCount, MAX_MESSAGES);
  if (msgCount == 0)
  {
    canvas.setTextDatum(MC_DATUM);
    canvas.setTextColor(COL_GRAY_TEXT);
    canvas.drawString("EMPTY", 120, 120);
    canvas.setTextDatum(TL_DATUM);
  }
  else
  {
    if (selectedMsgIdx < msgScrollOffset)
      msgScrollOffset = selectedMsgIdx;
    if (selectedMsgIdx >= msgScrollOffset + VISIBLE_MENU_ROWS)
    {
      msgScrollOffset = selectedMsgIdx - VISIBLE_MENU_ROWS + 1;
    }
    canvas.setTextSize(2);
    for (int row = 0; row < VISIBLE_MENU_ROWS; row++)
    {
      int idx = msgScrollOffset + row;
      if (idx >= msgCount)
        break;
      int yPos = 42 + row * 32;
      bool isSel = (idx == selectedMsgIdx);
      if (isSel)
      {
        canvas.fillRoundRect(6, yPos - 4, 228, 26, 4, COL_ROW_SEL);
        canvas.drawRoundRect(6, yPos - 4, 228, 26, 4, COL_YELLOW);
        canvas.setTextColor(COL_YELLOW);
        canvas.setCursor(10, yPos + 1);
        canvas.print(">");
      }
      canvas.setTextColor(isSel ? COL_WHITE : COL_GRAY_TEXT);
      canvas.setCursor(26, yPos + 1);
      canvas.printf("#%lu", msgHistory[idx].id);
      canvas.setCursor(82, yPos + 1);
      canvas.printf("%.1fs", msgHistory[idx].durationSec);
      canvas.setTextColor(isSel ? COL_YELLOW : COL_GRAY_TEXT);
      canvas.setCursor(152, yPos + 1);
      canvas.printf("%d", msgHistory[idx].bitrate);
    }
  }
  // Підвал
  canvas.fillRect(0, 212, 240, 28, COL_PANEL);
  canvas.drawFastHLine(0, 212, 240, COL_BORDER);
  canvas.setTextSize(1);
  canvas.setTextColor(COL_WHITE);
  canvas.setCursor(8, 222);
  canvas.print("[1/3] Select  [2] Back  [4] Play");
}

void drawMenuScreen()
{
  canvas.fillScreen(COL_BG);
  RadioProfile &prof = profiles[currentProfileIdx];
  // Шапка
  canvas.fillRect(0, 0, 240, 34, COL_PANEL);
  canvas.drawFastHLine(0, 34, 240, COL_BORDER);
  canvas.setTextSize(2);
  canvas.setTextColor(currentScreen == SCREEN_EDIT ? COL_YELLOW : COL_WHITE);
  canvas.setCursor(10, 9);
  canvas.print(currentScreen == SCREEN_EDIT ? "EDIT PARAM" : "SETTINGS");
  const char *labels[MENU_COUNT] = {
      "Profile:",
      "Codec2:",
      "Mic Gain:",
      "Spk Vol:",
      "HPF Flt:",
      "Delay:",
      "Bright:"};
  char values[MENU_COUNT][16];
  snprintf(values[0], sizeof(values[0]), "%s", prof.name);
  snprintf(values[1], sizeof(values[1]), "%d", prof.bitrate);
  snprintf(values[2], sizeof(values[2]), "%.1fx", prof.micGain);
  snprintf(values[3], sizeof(values[3]), "%.1fx", prof.spkVol);
  snprintf(values[4], sizeof(values[4]), "%.2f", prof.hpfAlpha);
  snprintf(values[5], sizeof(values[5]), "%dms", prof.delayMs);
  snprintf(values[6], sizeof(values[6]), "%d%%", cfgBrightnessPct);
  if (selectedMenu < menuScrollOffset)
    menuScrollOffset = selectedMenu;
  if (selectedMenu >= menuScrollOffset + VISIBLE_MENU_ROWS)
  {
    menuScrollOffset = selectedMenu - VISIBLE_MENU_ROWS + 1;
  }
  canvas.setTextSize(2);
  for (int row = 0; row < VISIBLE_MENU_ROWS; row++)
  {
    int idx = menuScrollOffset + row;
    if (idx >= MENU_COUNT)
      break;
    int yPos = 42 + row * 32;
    bool isSel = (idx == selectedMenu);
    if (isSel)
    {
      uint16_t bg = (currentScreen == SCREEN_EDIT) ? COL_YELLOW_DARK : COL_ROW_SEL;
      canvas.fillRoundRect(6, yPos - 4, 228, 26, 4, bg);
      canvas.drawRoundRect(6, yPos - 4, 228, 26, 4, COL_YELLOW);
      canvas.setTextColor(COL_YELLOW);
      canvas.setCursor(10, yPos + 1);
      canvas.print(currentScreen == SCREEN_EDIT ? "*" : ">");
    }
    canvas.setTextColor(isSel ? COL_WHITE : COL_GRAY_TEXT);
    canvas.setCursor(26, yPos + 1);
    canvas.print(labels[idx]);
    canvas.setTextColor(isSel ? COL_YELLOW : COL_WHITE);
    canvas.setCursor(138, yPos + 1);
    canvas.print(values[idx]);
  }
  // Підвал
  canvas.fillRect(0, 212, 240, 28, COL_PANEL);
  canvas.drawFastHLine(0, 212, 240, COL_BORDER);
  canvas.setTextSize(1);
  if (currentScreen == SCREEN_EDIT)
  {
    canvas.setTextColor(COL_YELLOW);
    canvas.setCursor(8, 222);
    canvas.print("[1] +   [3] -       [2/4] DONE");
  }
  else
  {
    canvas.setTextColor(COL_WHITE);
    canvas.setCursor(8, 222);
    canvas.print("[1/3] Move   [2] Back   [4] Edit");
  }
}

void updateDisplay()
{
  if (currentScreen == SCREEN_HOME)
  {
    drawHomeScreen();
  }
  else if (currentScreen == SCREEN_MESSAGES)
  {
    drawMessagesScreen();
  }
  else
  {
    drawMenuScreen();
  }
  canvas.pushSprite(0, 0);
}

// ================= ЗМІНА ПАРАМЕТРІВ =================
void changeMenuValue(int dir)
{
  RadioProfile &prof = profiles[currentProfileIdx];
  switch (selectedMenu)
  {
  case MENU_PROFILE:
    currentProfileIdx = (currentProfileIdx + dir + 3) % 3;
    ensureCodec2(profiles[currentProfileIdx].bitrate);
    break;
  case MENU_BITRATE:
  {
    const int rates[] = {1200, 1600, 2400, 3200};
    int idx = 3;
    for (int i = 0; i < 4; i++)
    {
      if (rates[i] == prof.bitrate)
        idx = i;
    }
    idx = (idx + dir + 4) % 4;
    prof.bitrate = rates[idx];
    ensureCodec2(prof.bitrate);
    break;
  }
  case MENU_MIC_GAIN:
    prof.micGain = constrain(prof.micGain + dir * 0.2f, 0.2f, 6.0f);
    break;
  case MENU_SPK_VOL:
    prof.spkVol = constrain(prof.spkVol + dir * 0.2f, 0.2f, 5.0f);
    break;
  case MENU_HPF:
    prof.hpfAlpha = constrain(prof.hpfAlpha + dir * 0.04f, 0.0f, 0.96f);
    break;
  case MENU_DELAY:
    prof.delayMs = constrain(prof.delayMs + dir * 200, 0, 3000);
    break;
  case MENU_BRIGHT:
    cfgBrightnessPct = constrain(cfgBrightnessPct + dir * 10, 10, 100);
    applyBrightness();
    break;
  }
}

// ================= ВІДТВОРЕННЯ ЗВУКУ =================
void playMessageByIndex(int msgIdx)
{
  if (msgIdx < 0 || msgIdx >= msgCount || !msgHistory[msgIdx].valid)
    return;
  VoiceMsg &msg = msgHistory[msgIdx];
  ensureCodec2(msg.bitrate);
  if (c2 == nullptr)
    return;
  UiScreen prevScreen = currentScreen;
  radioStatus = "PLAY";
  if (prevScreen == SCREEN_HOME)
    updateDisplay();
  int nsam = codec2_samples_per_frame(c2);
  int nbyte = msg.bytesPerFrame;
  int outSamples16k = nsam * 2;
  float vol = profiles[currentProfileIdx].spkVol;
  for (size_t f = 0; f < msg.framesCount; f++)
  {
    codec2_decode(c2, frame8k, &msg.data[f * nbyte]);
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
  radioStatus = "READY";
  updateDisplay();
}

// ================= ЗАПИС ЗВУКУ (PTT) =================
void handlePttRecording()
{
  delay(25);
  if (digitalRead(BTN_BACK) != LOW)
    return;
  RadioProfile &prof = profiles[currentProfileIdx];
  hpPrevIn = 0.0f;
  hpPrevOut = 0.0f;
  radioStatus = "REC";
  updateDisplay();
  size_t recordedSamples = 0;
  int16_t peakLevel = 0;
  unsigned long startTime = millis();
  float gain = prof.micGain;
  float alpha = prof.hpfAlpha;
  while (digitalRead(BTN_BACK) == LOW &&
         (millis() - startTime < MAX_RECORD_SEC * 1000UL) &&
         recordedSamples < MAX_PCM16_SAMPLES)
  {
    size_t bytesRead = micI2S.readBytes((char *)micRawBuffer, sizeof(micRawBuffer));
    int samplesRead = bytesRead / sizeof(int32_t);
    for (int i = 0; i < samplesRead && recordedSamples < MAX_PCM16_SAMPLES; i++)
    {
      int32_t raw16 = constrain(micRawBuffer[i] >> 14, -32768, 32767);
      int16_t filtered = applyHighPassFilter((int16_t)raw16, alpha);
      int16_t finalSample = (int16_t)constrain((int32_t)(filtered * gain), -32768, 32767);
      if (abs(finalSample) > peakLevel)
        peakLevel = abs(finalSample);
      rawPcm16Buffer[recordedSamples++] = finalSample;
    }
  }
  lastPeakLevel = peakLevel;
  storeNewMessage(rawPcm16Buffer, recordedSamples);
  if (prof.delayMs > 0)
  {
    radioStatus = "WAIT";
    updateDisplay();
    delay(prof.delayMs);
  }
  playMessageByIndex(0);
  while (digitalRead(BTN_BACK) == LOW)
  {
    delay(20);
  }
  lastBtnTime = millis();
}

// ================= SETUP =================
void setup()
{
  Serial.begin(115200);
  pinMode(BTN_UP, INPUT_PULLUP);
  pinMode(BTN_BACK, INPUT_PULLUP);
  pinMode(BTN_DOWN, INPUT_PULLUP);
  pinMode(BTN_OK, INPUT_PULLUP);

  analogReadResolution(12);
  analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);
  updateBatteryVoltage(true);

  tft.init();
  tft.setRotation(2); // Орієнтація дисплея (180°)
  applyBrightness();
  canvas.setColorDepth(16);
  canvas.createSprite(240, 240);
  ensureCodec2(profiles[currentProfileIdx].bitrate);
  rawPcm16Buffer = (int16_t *)ps_malloc(MAX_PCM16_SAMPLES * sizeof(int16_t));
  bool allocOk = (rawPcm16Buffer != nullptr);
  // Виділяємо пам'ять у PSRAM під 10 збережених повідомлень
  for (int i = 0; i < MAX_MESSAGES; i++)
  {
    msgHistory[i].valid = false;
    msgHistory[i].data = (uint8_t *)ps_malloc(MAX_COMP_BYTES);
    if (msgHistory[i].data == nullptr)
      allocOk = false;
  }
  if (!allocOk)
  {
    canvas.fillScreen(COL_BG);
    canvas.setTextColor(COL_YELLOW);
    canvas.setTextSize(2);
    canvas.setCursor(10, 100);
    canvas.print("PSRAM ERROR!");
    canvas.pushSprite(0, 0);
    while (true)
      delay(1000);
  }
  micI2S.setPins(MIC_SCK, MIC_WS, -1, MIC_SD);
  micI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  spkI2S.setPins(SPK_BCLK, SPK_LRC, SPK_DIN, -1);
  spkI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
  updateDisplay();
}

// ================= LOOP =================
void loop()
{
  float prevBat = batteryVoltage;
  updateBatteryVoltage();
  if (currentScreen == SCREEN_HOME && fabsf(batteryVoltage - prevBat) >= 0.02f)
  {
    updateDisplay();
  }

  unsigned long now = millis();
  // На головному екрані Кнопка 2 (BTN_BACK) працює як PTT
  if (currentScreen == SCREEN_HOME && digitalRead(BTN_BACK) == LOW)
  {
    handlePttRecording();
    return;
  }
  if (now - lastBtnTime > DEBOUNCE_MS)
  {
    bool upPressed = (digitalRead(BTN_UP) == LOW);
    bool downPressed = (digitalRead(BTN_DOWN) == LOW);
    bool backPressed = (digitalRead(BTN_BACK) == LOW);
    bool okPressed = (digitalRead(BTN_OK) == LOW);
    if (upPressed || downPressed || backPressed || okPressed)
    {
      lastBtnTime = now;
      if (currentScreen == SCREEN_HOME)
      {
        if (okPressed)
        {
          currentScreen = SCREEN_MENU;
          updateDisplay();
        }
        else if (upPressed || downPressed)
        {
          selectedMsgIdx = 0;
          msgScrollOffset = 0;
          currentScreen = SCREEN_MESSAGES;
          updateDisplay();
        }
      }
      else if (currentScreen == SCREEN_MESSAGES)
      {
        if (upPressed && msgCount > 0)
        {
          selectedMsgIdx = (selectedMsgIdx - 1 + msgCount) % msgCount;
          updateDisplay();
        }
        else if (downPressed && msgCount > 0)
        {
          selectedMsgIdx = (selectedMsgIdx + 1) % msgCount;
          updateDisplay();
        }
        else if (okPressed && msgCount > 0)
        {
          playMessageByIndex(selectedMsgIdx);
        }
        else if (backPressed)
        {
          while (digitalRead(BTN_BACK) == LOW)
            delay(10);
          lastBtnTime = millis();
          currentScreen = SCREEN_HOME;
          updateDisplay();
        }
      }
      else if (currentScreen == SCREEN_MENU)
      {
        if (upPressed)
        {
          selectedMenu = (selectedMenu - 1 + MENU_COUNT) % MENU_COUNT;
          updateDisplay();
        }
        else if (downPressed)
        {
          selectedMenu = (selectedMenu + 1) % MENU_COUNT;
          updateDisplay();
        }
        else if (okPressed)
        {
          currentScreen = SCREEN_EDIT;
          updateDisplay();
        }
        else if (backPressed)
        {
          while (digitalRead(BTN_BACK) == LOW)
            delay(10);
          lastBtnTime = millis();
          currentScreen = SCREEN_HOME;
          updateDisplay();
        }
      }
      else if (currentScreen == SCREEN_EDIT)
      {
        if (upPressed)
        {
          changeMenuValue(1);
          updateDisplay();
        }
        else if (downPressed)
        {
          changeMenuValue(-1);
          updateDisplay();
        }
        else if (okPressed || backPressed)
        {
          while (digitalRead(BTN_BACK) == LOW || digitalRead(BTN_OK) == LOW)
            delay(10);
          lastBtnTime = millis();
          currentScreen = SCREEN_MENU;
          updateDisplay();
        }
      }
    }
  }
  delay(5);
}
