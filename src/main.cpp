#include <Arduino.h>
#include <LovyanGFX.hpp>

// ================= КНОПКИ ВГОРУ / ВНИЗ =================
#define BTN_UP 7
#define BTN_DOWN 8

// ================= ВЕНТИЛЯТОР ARCTIC S12038-8K =================
#define FAN_PWM 10
#define FAN_TACH 11

const uint32_t FAN_PWM_FREQ = 25000;
const uint8_t FAN_PWM_RES = 8;
const int FAN_MIN_PCT = 0;
const int FAN_MAX_PCT = 40;

// ================= ДИСПЛЕЙ 1.3" ST7789 (240x240) =================
#define TFT_SCK 40
#define TFT_MOSI 41
#define TFT_RES 42
#define TFT_DC 2
#define TFT_BLK 14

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

int fanPct = 0;
volatile uint32_t tachPulses = 0;
uint32_t fanRpm = 0;
unsigned long lastRpmMs = 0;
unsigned long lastBtnMs = 0;
const unsigned long STEP_MS = 120; // Крок по 1% при натисканні або утриманні

void IRAM_ATTR onFanTach()
{
  tachPulses++;
}

void applyFanPct(int pct)
{
  fanPct = constrain(pct, FAN_MIN_PCT, FAN_MAX_PCT);
  uint8_t duty = (uint8_t)roundf((fanPct * 255.0f) / 100.0f);
  ledcWrite(FAN_PWM, duty);
}

void drawScreen()
{
  canvas.fillScreen(0x0000);

  canvas.setTextDatum(MC_DATUM);
  canvas.setTextSize(5);
  canvas.setTextColor(0xFFE0);
  canvas.drawString(String(fanPct) + "%", 120, 82);

  canvas.setTextSize(2);
  canvas.setTextColor(0xFFFF);
  canvas.drawString(String(fanRpm) + " RPM", 120, 142);

  // Смужка шкали 0..40%
  canvas.drawRect(20, 180, 200, 20, 0x4208);
  int barW = map(fanPct, FAN_MIN_PCT, FAN_MAX_PCT, 0, 196);
  if (barW > 0)
  {
    canvas.fillRect(22, 182, barW, 16, 0x07FF);
  }

  canvas.setTextDatum(TL_DATUM);
  canvas.pushSprite(0, 0);
}

void setup()
{
  Serial.begin(115200);
  pinMode(BTN_UP, INPUT_PULLUP);
  pinMode(BTN_DOWN, INPUT_PULLUP);
  pinMode(FAN_TACH, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(FAN_TACH), onFanTach, FALLING);

  ledcAttach(FAN_PWM, FAN_PWM_FREQ, FAN_PWM_RES);
  applyFanPct(0);

  tft.init();
  tft.setRotation(2);
  tft.setBrightness(215);
  canvas.setColorDepth(16);
  canvas.createSprite(240, 240);

  lastRpmMs = millis();
  drawScreen();
}

void loop()
{
  unsigned long now = millis();
  bool changed = false;

  if (now - lastBtnMs >= STEP_MS)
  {
    if (digitalRead(BTN_UP) == LOW && fanPct < FAN_MAX_PCT)
    {
      applyFanPct(fanPct + 1);
      lastBtnMs = now;
      changed = true;
    }
    else if (digitalRead(BTN_DOWN) == LOW && fanPct > FAN_MIN_PCT)
    {
      applyFanPct(fanPct - 1);
      lastBtnMs = now;
      changed = true;
    }
  }

  if (now - lastRpmMs >= 500)
  {
    noInterrupts();
    uint32_t pulses = tachPulses;
    tachPulses = 0;
    interrupts();

    fanRpm = (pulses * 60000UL) / (2UL * (now - lastRpmMs));
    lastRpmMs = now;
    changed = true;
  }

  if (changed)
  {
    drawScreen();
  }
}
