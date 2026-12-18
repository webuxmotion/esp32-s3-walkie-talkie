#include <Arduino.h>
#include <ESP_I2S.h>
#include <codec2.h>

// Піни мікрофона ICS-43434
#define MIC_WS   4
#define MIC_SCK  5
#define MIC_SD   6

// Піни підсилювача MAX98357A
#define SPK_LRC  15
#define SPK_BCLK 16
#define SPK_DIN  17

// Зовнішня кнопка PTT (замикання на GND)
#define PTT_PIN  1

// Параметри аудіо та таймінгів
#define I2S_SAMPLE_RATE  16000  // Частота шини I2S (мікрофон і динамік)
#define MAX_RECORD_SEC   10     // Ліміт запису: 10 секунд
#define PLAYBACK_DELAY   1000   // Пауза перед відтворенням (мс)
#define MIC_GAIN         2.5f   // Підсилення мікрофона перед кодуванням (для нормального рівня Codec2)
#define SPK_VOLUME       1.3f  // Гучність відтворення на динамік
#define CHUNK_SAMPLES    256

// Вибір режиму Codec2:
// CODEC2_MODE_3200 (400 байт/с — найкраща розбірливість, чудово підходить для LoRa)
// CODEC2_MODE_2400 (300 байт/с — баланс якості та дальності)
// CODEC2_MODE_1600 (200 байт/с — максимальне стиснення)
#define CODEC_MODE       CODEC2_MODE_3200

I2SClass micI2S;
I2SClass spkI2S;
struct CODEC2 *c2 = nullptr;

// Буфери у PSRAM та глобальній пам'яті
const size_t MAX_PCM16_SAMPLES = I2S_SAMPLE_RATE * MAX_RECORD_SEC;
int16_t* rawPcm16Buffer = nullptr;
uint8_t* compressedBuffer = nullptr;

int32_t micRawBuffer[CHUNK_SAMPLES];
int16_t frame8k[320];       // Максимальний розмір кадру (для 1600/1200 — 320, для 3200/2400 — 160)
int16_t outChunk16k[640];
int16_t silence[CHUNK_SAMPLES] = {0};

// Стан фільтра високих частот (прибирає DC offset та гул < 150 Гц)
float hpPrevIn = 0.0f;
float hpPrevOut = 0.0f;

int16_t applyHighPassFilter(int16_t input) {
  const float alpha = 0.94f; // Зріз ~150 Гц на частоті 16 кГц
  float out = alpha * (hpPrevOut + (float)input - hpPrevIn);
  hpPrevIn = (float)input;
  hpPrevOut = out;

  if (out > 32767.0f) return 32767;
  if (out < -32768.0f) return -32768;
  return (int16_t)out;
}

void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(PTT_PIN, INPUT_PULLUP);

  // Ініціалізація Codec2
  c2 = codec2_create(CODEC_MODE);
  if (c2 == nullptr) {
    Serial.println("[ERROR] Не вдалося ініціалізувати Codec2!");
    while (true) delay(1000);
  }

  // Виділення пам'яті в Octal PSRAM
  rawPcm16Buffer = (int16_t*)ps_malloc(MAX_PCM16_SAMPLES * sizeof(int16_t));
  compressedBuffer = (uint8_t*)ps_malloc(32768);
  if (rawPcm16Buffer == nullptr || compressedBuffer == nullptr) {
    Serial.println("[ERROR] Не вдалося виділити PSRAM!");
    while (true) delay(1000);
  }

  // Налаштування мікрофона ICS-43434
  micI2S.setPins(MIC_SCK, MIC_WS, -1, MIC_SD);
  if (!micI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("[ERROR] Помилка ініціалізації мікрофона I2S!");
    while (true) delay(1000);
  }

  // Налаштування підсилювача MAX98357A
  spkI2S.setPins(SPK_BCLK, SPK_LRC, SPK_DIN, -1);
  if (!spkI2S.begin(I2S_MODE_STD, I2S_SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("[ERROR] Помилка ініціалізації підсилювача I2S!");
    while (true) delay(1000);
  }

  int bytesPerFrame = (codec2_bits_per_frame(c2) + 7) / 8;

  Serial.println("==================================================");
  Serial.printf("[READY] Тест Codec2 (3200 bps + HPF фільтр) готовий!\n");
  Serial.printf("        Семплів у кадрі (8 кГц): %d\n", codec2_samples_per_frame(c2));
  Serial.printf("        Розмір стисненого кадру: %d байт\n", bytesPerFrame);
  Serial.println("        Натисніть і утримуйте кнопку PTT (GPIO 1)...");
  Serial.println("==================================================");
}

void loop() {
  if (digitalRead(PTT_PIN) == LOW) {
    delay(30);
    if (digitalRead(PTT_PIN) != LOW) return;

    // Скидаємо фільтр перед новим записом
    hpPrevIn = 0.0f;
    hpPrevOut = 0.0f;

    Serial.println("\n[REC] Запис голосу (ліміт 10 сек)...");
    size_t recordedSamples16k = 0;
    int16_t peakLevel = 0;
    unsigned long startTime = millis();

    // 1. ЗАПИС СИРОГО ЗВУКУ З МІКРОФОНА + ФІЛЬТРАЦІЯ DC OFFSET
    while (digitalRead(PTT_PIN) == LOW &&
           (millis() - startTime < MAX_RECORD_SEC * 1000UL) &&
           recordedSamples16k < MAX_PCM16_SAMPLES) {

      size_t bytesRead = micI2S.readBytes((char*)micRawBuffer, sizeof(micRawBuffer));
      int samplesRead = bytesRead / sizeof(int32_t);

      for (int i = 0; i < samplesRead && recordedSamples16k < MAX_PCM16_SAMPLES; i++) {
        // Зсув 24-бітного слова ICS-43434 до 16 біт
        int32_t raw16 = micRawBuffer[i] >> 14;
        if (raw16 > 32767) raw16 = 32767;
        if (raw16 < -32768) raw16 = -32768;

        // Спочатку прибираємо DC offset та інфразвук, потім підсилюємо
        int16_t filtered = applyHighPassFilter((int16_t)raw16);
        int32_t boosted = (int32_t)(filtered * MIC_GAIN);

        if (boosted > 32767) boosted = 32767;
        if (boosted < -32768) boosted = -32768;

        int16_t finalSample = (int16_t)boosted;
        if (abs(finalSample) > peakLevel) peakLevel = abs(finalSample);

        rawPcm16Buffer[recordedSamples16k++] = finalSample;
      }
    }

    float durationSec = (float)recordedSamples16k / I2S_SAMPLE_RATE;
    size_t rawBytesSize = recordedSamples16k * sizeof(int16_t);
    Serial.printf("[STOP] Запис завершено: %.2f сек | Піковий рівень сигналу: %d / 32767\n", durationSec, peakLevel);

    // 2. КОДУВАННЯ (СТИСНЕННЯ) У CODEC2
    Serial.println("[ENCODE] Стиснення голосу через Codec2...");
    unsigned long encodeStart = micros();

    int nsam = codec2_samples_per_frame(c2);               // 160 семплів (20 мс при 8 кГц) для 3200 bps
    int nbyte = (codec2_bits_per_frame(c2) + 7) / 8;       // 8 байт на кадр при 3200 bps

    size_t totalCompressedBytes = 0;
    size_t totalFrames = 0;

    for (size_t pos = 0; pos + (nsam * 2) <= recordedSamples16k; pos += (nsam * 2)) {
      for (int j = 0; j < nsam; j++) {
        int32_t avg = ((int32_t)rawPcm16Buffer[pos + j * 2] + rawPcm16Buffer[pos + j * 2 + 1]) / 2;
        frame8k[j] = (int16_t)avg;
      }

      codec2_encode(c2, &compressedBuffer[totalCompressedBytes], frame8k);
      totalCompressedBytes += nbyte;
      totalFrames++;
    }

    unsigned long encodeTimeMs = (micros() - encodeStart) / 1000;
    float compressionRatio = (totalCompressedBytes > 0) ? ((float)rawBytesSize / totalCompressedBytes) : 0;

    Serial.println("---------------- СТАТИСТИКА СТИСНЕННЯ ----------------");
    Serial.printf("  Сирий розмір (PCM 16 кГц):   %u байт\n", rawBytesSize);
    Serial.printf("  Стиснений розмір (Codec2):   %u байт (%u кадрів по %d байт)\n", totalCompressedBytes, totalFrames, nbyte);
    Serial.printf("  Ступінь стиснення:           у %.1f разів менше!\n", compressionRatio);
    Serial.printf("  Потік для LoRa:              %.0f байт/с (3200 біт/с)\n", (float)totalCompressedBytes / durationSec);
    Serial.printf("  Час кодування на ESP32-S3:   %lu мс\n", encodeTimeMs);
    Serial.println("------------------------------------------------------");

    // 3. ПАУЗА ПЕРЕД ВІДТВОРЕННЯМ
    Serial.printf("[WAIT] Пауза %d мс перед декодуванням і відтворенням...\n", PLAYBACK_DELAY);
    delay(PLAYBACK_DELAY);

    // 4. ДЕКОДУВАННЯ ТА ВІДТВОРЕННЯ НА ДИНАМІК
    Serial.println("[DECODE & PLAY] Розшифровка Codec2 та відтворення...");
    int outSamples16k = nsam * 2; // 320 семплів 16 кГц на кадр

    for (size_t f = 0; f < totalFrames; f++) {
      codec2_decode(c2, frame8k, &compressedBuffer[f * nbyte]);

      for (int j = 0; j < nsam; j++) {
        int32_t s1 = (int32_t)(frame8k[j] * SPK_VOLUME);
        int16_t nextSample = (j + 1 < nsam) ? frame8k[j + 1] : frame8k[j];
        int32_t s2 = (int32_t)(((int32_t)frame8k[j] + nextSample) / 2 * SPK_VOLUME);

        outChunk16k[j * 2] = constrain(s1, -32768, 32767);
        outChunk16k[j * 2 + 1] = constrain(s2, -32768, 32767);
      }

      spkI2S.write((uint8_t*)outChunk16k, outSamples16k * sizeof(int16_t));
    }

    // Очищення буфера підсилювача тишею
    for (int i = 0; i < 4; i++) {
      spkI2S.write((uint8_t*)silence, sizeof(silence));
    }

    while (digitalRead(PTT_PIN) == LOW) {
      delay(20);
    }

    Serial.println("[READY] Готово. Очікую наступного натискання.");
  }

  delay(10);
}
