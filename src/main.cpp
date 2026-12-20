#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <ESP_I2S.h>
#include <codec2.h>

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

// ================= КОНСТАНТИ АУДІО =================
#define I2S_SAMPLE_RATE 16000
#define MAX_RECORD_SEC 10
#define CHUNK_SAMPLES 256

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

// ================= ПАРАМЕТРИ СИСТЕМИ =================
float cfgMicGain = 2.1f;
float cfgSpkVolume = 2.2f;
float cfgHpfAlpha = 0.74f;
int cfgPlayDelayMs = 500;
int cfgCodecBitrate = 3200;

// ================= СТАНИ ІНТЕРФЕЙСУ =================
enum UiScreen
{
  SCREEN_HOME = 0,
  SCREEN_MENU,
  SCREEN_EDIT
};

enum MenuItem
{
  MENU_BITRATE = 0,
  MENU_MIC_GAIN,
  MENU_SPK_VOL,
  MENU_HPF,
  MENU_DELAY,
  MENU_COUNT
};

UiScreen currentScreen = SCREEN_HOME;
int selectedMenu = 0;

String radioStatus = "READY";
float lastDurationSec = 0.0f;
int lastPeakLevel = 0;
size_t lastRawBytes = 0;
size_t lastCompBytes = 0;
size_t lastFramesCount = 0;
size_t lastRecordedSamples = 0;
int lastBytesPerFrame = 8;

// ================= ОБ'ЄКТИ ТА БУФЕРИ =================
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

unsigned long lastBtnTime = 0;
const unsigned long DEBOUNCE_MS = 160;

// ================= CODEC2 ТА ФІЛЬТР =================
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
  }
}

void encodeRecordedAudio()
{
  if (lastRecordedSamples == 0 || c2 == nullptr)
    return;

  int nsam = codec2_samples_per_frame(c2);
  int nbyte = lastBytesPerFrame;
  lastCompBytes = 0;
  lastFramesCount = 0;

  for (size_t pos = 0; pos + (nsam * 2) <= lastRecordedSamples; pos += (nsam * 2))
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
}

int16_t applyHighPassFilter(int16_t input)
{
  if (cfgHpfAlpha <= 0.01f)
    return input;
  float out = cfgHpfAlpha * (hpPrevOut + (float)input - hpPrevIn);
  hpPrevIn = (float)input;
  hpPrevOut = out;
  return (int16_t)constrain((int32_t)out, -32768, 32767);
}

// ================= ВІДМАЛЬОВКА ЕКРАНІВ =================
void drawHomeScreen()
{
  canvas.fillScreen(TFT_BLACK);

  canvas.fillRect(0, 0, 240, 34, 0x10A2);
  canvas.setTextSize(2);
  canvas.setTextColor(TFT_CYAN);
  canvas.setCursor(10, 9);
  canvas.printf("C2: %d bps", cfgCodecBitrate);

  uint16_t badgeColor = 0x05E0;
  uint16_t textColor = TFT_BLACK;
  if (radioStatus == "REC")
  {
    badgeColor = TFT_RED;
    textColor = TFT_WHITE;
  }
  else if (radioStatus == "WAIT")
  {
    badgeColor = TFT_YELLOW;
    textColor = TFT_BLACK;
  }
  else if (radioStatus == "PLAY")
  {
    badgeColor = TFT_CYAN;
    textColor = TFT_BLACK;
  }

  canvas.fillRoundRect(16, 44, 208, 54, 10, badgeColor);
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(3);
  canvas.setTextColor(textColor);
  canvas.drawString(radioStatus, 120, 71);
  canvas.setTextDatum(TL_DATUM);

  canvas.setTextSize(2);
  canvas.setTextColor(TFT_WHITE);
  canvas.setCursor(14, 110);
  canvas.printf("Time: %.2f s", lastDurationSec);

  canvas.setCursor(14, 134);
  canvas.setTextColor(0x07FF);
  canvas.printf("LoRa: %u B", lastCompBytes);

  canvas.setTextSize(1);
  canvas.setTextColor(0xBDF7);
  canvas.setCursor(14, 160);
  canvas.printf("MIC:%.1fx  SPK:%.1fx  HPF:%.2f", cfgMicGain, cfgSpkVolume, cfgHpfAlpha);

  canvas.drawRect(14, 178, 212, 20, TFT_WHITE);
  int barW = map(constrain(lastPeakLevel, 0, 32767), 0, 32767, 0, 208);
  uint16_t barCol = TFT_GREEN;
  if (lastPeakLevel > 22000)
    barCol = TFT_YELLOW;
  if (lastPeakLevel > 30000)
    barCol = TFT_RED;
  if (barW > 0)
    canvas.fillRect(16, 180, barW, 16, barCol);

  canvas.fillRect(0, 212, 240, 28, 0x18E3);
  canvas.setTextSize(1);
  canvas.setTextColor(TFT_YELLOW);
  canvas.setCursor(8, 216);
  canvas.print("[1/3] Replay");
  canvas.setCursor(145, 216);
  canvas.print("[2] PTT");
  canvas.setTextColor(TFT_CYAN);
  canvas.setCursor(145, 228);
  canvas.print("[4] MENU");
}

void drawMenuScreen()
{
  canvas.fillScreen(TFT_BLACK);

  canvas.fillRect(0, 0, 240, 36, 0x2124);
  canvas.setTextSize(2);
  canvas.setTextColor(currentScreen == SCREEN_EDIT ? TFT_YELLOW : TFT_WHITE);
  canvas.setCursor(10, 10);
  canvas.print(currentScreen == SCREEN_EDIT ? "EDIT VALUE" : "SETTINGS");

  canvas.setTextSize(2);
  const char *labels[MENU_COUNT] = {
      "Codec2:",
      "Mic Gain:",
      "Spk Vol:",
      "HPF Flt:",
      "Delay:"};

  char values[MENU_COUNT][16];
  snprintf(values[0], sizeof(values[0]), "%d", cfgCodecBitrate);
  snprintf(values[1], sizeof(values[1]), "%.1fx", cfgMicGain);
  snprintf(values[2], sizeof(values[2]), "%.1fx", cfgSpkVolume);
  snprintf(values[3], sizeof(values[3]), "%.2f", cfgHpfAlpha);
  snprintf(values[4], sizeof(values[4]), "%dms", cfgPlayDelayMs);

  for (int i = 0; i < MENU_COUNT; i++)
  {
    int yPos = 44 + i * 32;
    bool isSelected = (i == selectedMenu);

    if (isSelected)
    {
      uint16_t rowBg = (currentScreen == SCREEN_EDIT) ? 0x0320 : 0x2124;
      canvas.fillRoundRect(6, yPos - 4, 228, 26, 5, rowBg);
      canvas.setTextColor(TFT_YELLOW);
      canvas.setCursor(10, yPos + 1);
      canvas.print(currentScreen == SCREEN_EDIT ? "*" : ">");
    }
    else
    {
      canvas.setTextColor(0xBDF7);
    }

    canvas.setCursor(26, yPos + 1);
    canvas.print(labels[i]);

    canvas.setTextColor(isSelected ? TFT_WHITE : 0xCE79);
    canvas.setCursor(142, yPos + 1);
    canvas.print(values[i]);
  }

  canvas.fillRect(0, 212, 240, 28, 0x18E3);
  canvas.setTextSize(1);
  if (currentScreen == SCREEN_EDIT)
  {
    canvas.setTextColor(TFT_GREEN);
    canvas.setCursor(8, 222);
    canvas.print("[1] +   [3] -       [2/4] DONE");
  }
  else
  {
    canvas.setTextColor(TFT_WHITE);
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
  else
  {
    drawMenuScreen();
  }
  canvas.pushSprite(0, 0);
}

// ================= ЗМІНА ПАРАМЕТРІВ =================
void changeMenuValue(int dir)
{
  bool bitrateChanged = false;

  switch (selectedMenu)
  {
  case MENU_BITRATE:
  {
    const int rates[] = {1200, 1600, 2400, 3200};
    int idx = 3;
    for (int i = 0; i < 4; i++)
    {
      if (rates[i] == cfgCodecBitrate)
        idx = i;
    }
    idx = (idx + dir + 4) % 4;
    cfgCodecBitrate = rates[idx];
    bitrateChanged = true;
    break;
  }
  case MENU_MIC_GAIN:
    cfgMicGain = constrain(cfgMicGain + dir * 0.2f, 0.2f, 6.0f);
    break;
  case MENU_SPK_VOL:
    cfgSpkVolume = constrain(cfgSpkVolume + dir * 0.2f, 0.2f, 5.0f);
    break;
  case MENU_HPF:
    cfgHpfAlpha = constrain(cfgHpfAlpha + dir * 0.04f, 0.0f, 0.96f);
    break;
  case MENU_DELAY:
    cfgPlayDelayMs = constrain(cfgPlayDelayMs + dir * 250, 0, 3000);
    break;
  }

  if (bitrateChanged)
  {
    initCodec2();
    if (lastRecordedSamples > 0)
    {
      encodeRecordedAudio();
    }
  }
}
// ================= ВІДТВОРЕННЯ ЗВУКУ =================
void playDecodedAudio()
{
  if (lastFramesCount == 0 || c2 == nullptr)
    return;
  radioStatus = "PLAY";
  updateDisplay();
  int nsam = codec2_samples_per_frame(c2);
  int nbyte = lastBytesPerFrame;
  int outSamples16k = nsam * 2;
  float vol = cfgSpkVolume;
  for (size_t f = 0; f < lastFramesCount; f++)
  {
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
  radioStatus = "READY";
  updateDisplay();
}
// ================= ЗАПИС ЗВУКУ (PTT) =================
void handlePttRecording()
{
  delay(25);
  if (digitalRead(BTN_BACK) != LOW)
    return;
  hpPrevIn = 0.0f;
  hpPrevOut = 0.0f;
  radioStatus = "REC";
  updateDisplay();
  lastRecordedSamples = 0;
  int16_t peakLevel = 0;
  unsigned long startTime = millis();
  float gain = cfgMicGain;
  while (digitalRead(BTN_BACK) == LOW &&
         (millis() - startTime < MAX_RECORD_SEC * 1000UL) &&
         lastRecordedSamples < MAX_PCM16_SAMPLES)
  {
    size_t bytesRead = micI2S.readBytes((char *)micRawBuffer, sizeof(micRawBuffer));
    int samplesRead = bytesRead / sizeof(int32_t);
    for (int i = 0; i < samplesRead && lastRecordedSamples < MAX_PCM16_SAMPLES; i++)
    {
      int32_t raw16 = constrain(micRawBuffer[i] >> 14, -32768, 32767);
      int16_t filtered = applyHighPassFilter((int16_t)raw16);
      int16_t finalSample = (int16_t)constrain((int32_t)(filtered * gain), -32768, 32767);
      if (abs(finalSample) > peakLevel)
        peakLevel = abs(finalSample);
      rawPcm16Buffer[lastRecordedSamples++] = finalSample;
    }
  }
  lastDurationSec = (float)lastRecordedSamples / I2S_SAMPLE_RATE;
  lastRawBytes = lastRecordedSamples * sizeof(int16_t);
  lastPeakLevel = peakLevel;
  encodeRecordedAudio();
  if (cfgPlayDelayMs > 0)
  {
    radioStatus = "WAIT";
    updateDisplay();
    delay(cfgPlayDelayMs);
  }
  playDecodedAudio();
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
  tft.init();
  tft.setRotation(2);
  tft.setBrightness(255);
  canvas.setColorDepth(16);
  canvas.createSprite(240, 240);
  initCodec2();
  rawPcm16Buffer = (int16_t *)ps_malloc(MAX_PCM16_SAMPLES * sizeof(int16_t));
  compressedBuffer = (uint8_t *)ps_malloc(32768);
  if (rawPcm16Buffer == nullptr || compressedBuffer == nullptr)
  {
    canvas.fillScreen(TFT_BLACK);
    canvas.setTextColor(TFT_RED);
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
  unsigned long now = millis();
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
          playDecodedAudio();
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
          while (digitalRead(BTN_BACK) == LOW)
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