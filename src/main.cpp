#include <Arduino.h>
#include <ESP_I2S.h>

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
#define SAMPLE_RATE      16000
#define MAX_RECORD_SEC   10     // Автоматична зупинка запису через 10 секунд
#define PLAYBACK_DELAY   1000   // Пауза перед відтворенням
#define VOLUME_SCALE     1.5f  // Гучність
#define CHUNK_SAMPLES    256

I2SClass micI2S;
I2SClass spkI2S;

const size_t MAX_SAMPLES = SAMPLE_RATE * MAX_RECORD_SEC;
int16_t* audioBuffer = nullptr;
int32_t micRawBuffer[CHUNK_SAMPLES];

void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(PTT_PIN, INPUT_PULLUP);

  // Виділення пам'яті в Octal PSRAM (320 КБ під 10 секунд звуку)
  audioBuffer = (int16_t*)ps_malloc(MAX_SAMPLES * sizeof(int16_t));
  if (audioBuffer == nullptr) {
    Serial.println("[ERROR] Не вдалося виділити PSRAM! Перевірте налаштування в platformio.ini");
    while (true) {
      delay(1000);
    }
  }

  // Налаштування мікрофона ICS-43434 (32-бітний фрейм, лівий канал)
  micI2S.setPins(MIC_SCK, MIC_WS, -1, MIC_SD);
  if (!micI2S.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("[ERROR] Помилка ініціалізації мікрофона I2S!");
    while (true) delay(1000);
  }

  // Налаштування підсилювача MAX98357A (16-бітний моно вихід)
  spkI2S.setPins(SPK_BCLK, SPK_LRC, SPK_DIN, -1);
  if (!spkI2S.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT)) {
    Serial.println("[ERROR] Помилка ініціалізації підсилювача I2S!");
    while (true) delay(1000);
  }

  Serial.println("[READY] Система готова. Натисніть і утримуйте кнопку PTT (GPIO 1)...");
}

void loop() {
  if (digitalRead(PTT_PIN) == LOW) {
    delay(30); // Антибрязкіт контактів
    if (digitalRead(PTT_PIN) != LOW) return;

    Serial.println("[REC] Запис розпочато (ліміт 10 сек)...");
    size_t recordedSamples = 0;
    unsigned long startTime = millis();

    while (digitalRead(PTT_PIN) == LOW &&
           (millis() - startTime < MAX_RECORD_SEC * 1000UL) &&
           recordedSamples < MAX_SAMPLES) {

      size_t bytesToRead = sizeof(micRawBuffer);
      size_t bytesRead = micI2S.readBytes((char*)micRawBuffer, bytesToRead);
      int samplesRead = bytesRead / sizeof(int32_t);

      for (int i = 0; i < samplesRead && recordedSamples < MAX_SAMPLES; i++) {
        int32_t sample16 = micRawBuffer[i] >> 14;
        sample16 = (int32_t)(sample16 * VOLUME_SCALE);

        if (sample16 > 32767) sample16 = 32767;
        if (sample16 < -32768) sample16 = -32768;

        audioBuffer[recordedSamples++] = (int16_t)sample16;
      }
    }

    if (recordedSamples >= MAX_SAMPLES || (millis() - startTime >= MAX_RECORD_SEC * 1000UL)) {
      Serial.println("[STOP] Досягнуто ліміт 10 секунд — запис зупинено автоматично.");
    } else {
      Serial.printf("[STOP] Кнопку відпущено. Записано %.2f сек.\n", (float)recordedSamples / SAMPLE_RATE);
    }

    Serial.printf("[WAIT] Пауза %d мс перед відтворенням...\n", PLAYBACK_DELAY);
    delay(PLAYBACK_DELAY);

    Serial.println("[PLAY] Відтворення...");
    size_t offset = 0;
    while (offset < recordedSamples) {
      size_t chunkSamples = min((size_t)CHUNK_SAMPLES, recordedSamples - offset);
      spkI2S.write((uint8_t*)&audioBuffer[offset], chunkSamples * sizeof(int16_t));
      offset += chunkSamples;
    }

    // Очищення буфера підсилювача тишею після завершення
    int16_t silence[CHUNK_SAMPLES] = {0};
    for (int i = 0; i < 4; i++) {
      spkI2S.write((uint8_t*)silence, sizeof(silence));
    }

    // Чекаємо відпускання кнопки, якщо запис перервався по таймеру 10 секунд
    while (digitalRead(PTT_PIN) == LOW) {
      delay(20);
    }

    Serial.println("[READY] Готово. Очікую наступного натискання.");
  }

  delay(10);
}
