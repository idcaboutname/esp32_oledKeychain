#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Preferences.h>
#include "esp_sleep.h"
#include "esp_task_wdt.h"
#include "driver/rtc_io.h"
#include "driver/gpio.h"

#define SCREEN_WIDTH      128
#define SCREEN_HEIGHT     64
#define OLED_RESET        -1
#define SCREEN_ADDRESS    0x3C

#define OLED_SDA_PIN      21            // D21 (S) - I2C SDA
#define OLED_SCL_PIN      22            // D22 (S) - I2C SCL

#define LDR_PIN           33            // D33 (S & G) - Sensor cahaya GL5516
#define LDR_GPIO_NUM      GPIO_NUM_33

#define SWITCH_PIN        26            // D26 (S, V, G) - Saklar geser soft-power
#define SWITCH_GPIO_NUM   GPIO_NUM_26

#define TOUCH_PIN         27            // D27 (S, V, G) - Sensor sentuh TTP223
#define TOUCH_GPIO_NUM    GPIO_NUM_27

#define BUZZER_PIN        23            // D23 (S, V, G) - Buzzer Aktif 3-Pin
#define BUZZER_GPIO_NUM   GPIO_NUM_23

#define BUZZER_IS_ACTIVE_TYPE true
#define BUZZER_ACTIVE_LOW     true

const int DARK_CONFIRM_COUNT      = 6;        // 6 x 250 ms = 1.5 detik gelap baru tidur
const unsigned long IDLE_TIMEOUT_MS = 120000UL; // 2 menit (ubah ke 15000UL untuk tes cepat)

int dynamicDarkThreshold   = 3600;
int dynamicBrightThreshold = 3450;
bool ldrConnected          = true;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Preferences prefs;

enum Mood {
  MOOD_NORMAL,
  MOOD_HAPPY,
  MOOD_SUPER_HAPPY,
  MOOD_ANGRY,
  MOOD_BORED,
  MOOD_SLEEP
};

enum SleepReason {
  SLEEP_NONE,
  SLEEP_DARK,
  SLEEP_IDLE
};

Mood currentMood = MOOD_NORMAL;
unsigned long lastMoodChange = 0;
unsigned long moodInterval = 7000;
unsigned long lastInteractionTime = 0;

unsigned long lastBlink = 0;
bool isBlinking = false;
int animFrame = 0;
unsigned long lastAnimTime = 0;

volatile bool touchTriggered = false;
volatile int64_t lastTouchIsrUs = 0;

unsigned long lastLdrRead = 0;
unsigned long lastDebugPrint = 0;
int currentLdrValue = 800;
int darkCounter = 0;
uint32_t totalPetCount = 0;

struct ToneNote {
  uint16_t freq;
  uint16_t durationMs;
};

const ToneNote* activeMelody = nullptr;
uint8_t melodyLength = 0;
uint8_t melodyIndex = 0;
unsigned long noteStartTime = 0;

const ToneNote SFX_WAKE[]      = {{523, 70}, {0, 45}, {784, 110}};
const ToneNote SFX_PET[]       = {{880, 75}, {0, 45}, {1175, 95}};
const ToneNote SFX_SUPER_PET[] = {{1047, 65}, {0, 35}, {1319, 65}, {0, 35}, {1568, 110}};
const ToneNote SFX_ANGRY[]     = {{190, 160}, {0, 60}, {150, 200}};
const ToneNote SFX_SLEEP[]     = {{523, 90}, {0, 45}, {330, 140}};

void setBuzzerOutput(uint32_t freq) {
#if BUZZER_IS_ACTIVE_TYPE
  if (freq == 0) {
    digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_LOW ? HIGH : LOW);
  } else {
    digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_LOW ? LOW : HIGH);
  }
#else
  if (freq == 0) {
    noTone(BUZZER_PIN);
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, BUZZER_ACTIVE_LOW ? HIGH : LOW);
  } else {
    tone(BUZZER_PIN, freq);
  }
#endif
}

void buzzerInit() {
  gpio_hold_dis(BUZZER_GPIO_NUM);
  pinMode(BUZZER_PIN, OUTPUT);
  setBuzzerOutput(0);
}

void playSfx(const ToneNote* melody, uint8_t len) {
  activeMelody = melody;
  melodyLength = len;
  melodyIndex = 0;
  noteStartTime = millis();
  setBuzzerOutput(activeMelody[0].freq);
}

void updateBuzzer() {
  if (activeMelody == nullptr) return;

  unsigned long now = millis();
  if (now - noteStartTime >= activeMelody[melodyIndex].durationMs) {
    melodyIndex++;
    if (melodyIndex >= melodyLength) {
      setBuzzerOutput(0);
      activeMelody = nullptr;
    } else {
      noteStartTime = now;
      setBuzzerOutput(activeMelody[melodyIndex].freq);
    }
  }
}

void playSfxBlocking(const ToneNote* melody, uint8_t len) {
  for (uint8_t i = 0; i < len; i++) {
    setBuzzerOutput(melody[i].freq);
    delay(melody[i].durationMs);
  }
  setBuzzerOutput(0);
  activeMelody = nullptr;
}

void IRAM_ATTR onTouchISR() {
  int64_t nowUs = esp_timer_get_time();
  if (nowUs - lastTouchIsrUs > 220000) {
    touchTriggered = true;
    lastTouchIsrUs = nowUs;
  }
}

void setupTouchDigitalPin() {
  rtc_gpio_deinit(TOUCH_GPIO_NUM);
  pinMode(TOUCH_PIN, INPUT_PULLDOWN);
}

void configureLdrPin() {
  rtc_gpio_pullup_en(LDR_GPIO_NUM);
  rtc_gpio_pulldown_dis(LDR_GPIO_NUM);
}

int readFilteredLDR() {
  // Panggil analogRead sekali untuk memastikan kanal ADC1 terpasang,
  // lalu aktifkan kembali RTC pull-up agar tidak ter-reset oleh driver ADC.
  (void)analogRead(LDR_PIN);
  configureLdrPin();
  delayMicroseconds(120);

  long sum = 0;
  const int samples = 16;
  for (int i = 0; i < samples; i++) {
    sum += analogRead(LDR_PIN);
  }
  return (int)(sum / samples);
}

bool isEnvironmentDark(int adcVal) {
  if (!ldrConnected) return false;
  return (adcVal >= dynamicDarkThreshold);
}

bool isEnvironmentBright(int adcVal) {
  return (adcVal <= dynamicBrightThreshold);
}

void playWakeUpAnimation() {
  Wire.begin(OLED_SDA_PIN, OLED_SCL_PIN);
  display.ssd1306_command(SSD1306_DISPLAYON);
  playSfxBlocking(SFX_WAKE, 3);

  for (int i = 0; i < 2; i++) {
    display.clearDisplay();
    display.fillRect(28, 30, 24, 3, SSD1306_WHITE);
    display.fillRect(76, 30, 24, 3, SSD1306_WHITE);
    display.display();
    delay(150);
  }

  int heights[] = {6, 12, 18, 24};
  for (int i = 0; i < 4; i++) {
    int h = heights[i];
    int y = 30 - (h / 2);
    display.clearDisplay();
    display.fillRoundRect(28, y, 24, h, 4, SSD1306_WHITE);
    display.fillRoundRect(76, y, 24, h, 4, SSD1306_WHITE);
    display.display();
    delay(100);
  }

  int lookOffsets[] = {-4, 4, 0};
  for (int i = 0; i < 3; i++) {
    display.clearDisplay();
    display.fillRoundRect(28, 18, 24, 24, 6, SSD1306_WHITE);
    display.fillRoundRect(76, 18, 24, 24, 6, SSD1306_WHITE);
    display.fillCircle(40 + lookOffsets[i], 28, 4, SSD1306_BLACK);
    display.fillCircle(88 + lookOffsets[i], 28, 4, SSD1306_BLACK);
    display.fillRect(58, 50, 12, 3, SSD1306_WHITE);
    display.display();
    delay(160);
  }

  display.clearDisplay();
  display.fillCircle(40, 30, 13, SSD1306_WHITE);
  display.fillCircle(40, 35, 13, SSD1306_BLACK);
  display.fillCircle(88, 30, 13, SSD1306_WHITE);
  display.fillCircle(88, 35, 13, SSD1306_BLACK);
  display.drawCircle(64, 44, 10, SSD1306_WHITE);
  display.fillRect(52, 32, 24, 13, SSD1306_BLACK);
  display.display();
  delay(450);
}

void playShutdownOrSleepAnimation(const char* statusLabel, bool includeZzz) {
  playSfxBlocking(SFX_SLEEP, 3);

  int heights[] = {20, 14, 8, 3};
  for (int i = 0; i < 4; i++) {
    int h = heights[i];
    int y = 30 - (h / 2);
    display.clearDisplay();
    display.fillRoundRect(28, y, 24, h, 3, SSD1306_WHITE);
    display.fillRoundRect(76, y, 24, h, 3, SSD1306_WHITE);
    if (statusLabel != nullptr) {
      display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(32, 52);
      display.print(statusLabel);
    }
    display.display();
    delay(140);
  }

  if (includeZzz) {
    for (int i = 0; i < 3; i++) {
      display.clearDisplay();
      display.fillRect(28, 30, 24, 3, SSD1306_WHITE);
      display.fillRect(76, 30, 24, 3, SSD1306_WHITE);
      display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(96 + (i * 2), 18 - (i * 3));
      display.print("z");
      if (i >= 1) {
        display.setCursor(105 + (i * 2), 11 - (i * 3));
        display.print("Z");
      }
      display.display();
      delay(200);
    }
  }

  for (int w = 120; w >= 4; w -= 20) {
    display.clearDisplay();
    display.fillRect((SCREEN_WIDTH - w) / 2, 31, w, 2, SSD1306_WHITE);
    display.display();
    delay(30);
  }

  display.clearDisplay();
  display.display();
  delay(100);
}

void enterDeepSleepBySwitch() {
  Serial.println("[SWITCH] Saklar OFF -> Masuk Deep Sleep...");
  Serial.flush();

  setBuzzerOutput(0);
  display.clearDisplay();
  display.display();
  display.ssd1306_command(SSD1306_DISPLAYOFF);

#if BUZZER_ACTIVE_LOW
  gpio_hold_en(BUZZER_GPIO_NUM);
  gpio_deep_sleep_hold_en();
#endif

  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_sleep_enable_ext0_wakeup(SWITCH_GPIO_NUM, 1);
  esp_deep_sleep_start();
}

void enterPowerSavingSleep(SleepReason reason) {
  Serial.print("[POWER] Masuk Light Sleep. Alasan: ");
  Serial.println(reason == SLEEP_DARK ? "GELAP (LDR)" : "IDLE TIMEOUT");
  Serial.flush();

  playShutdownOrSleepAnimation(reason == SLEEP_DARK ? "Gelap... Zzz" : "Idle... Zzz", false);
  display.ssd1306_command(SSD1306_DISPLAYOFF);

  detachInterrupt(digitalPinToInterrupt(TOUCH_PIN));
  setupTouchDigitalPin();
  bool switchTurnedOff = false;

  while (true) {
    esp_task_wdt_reset();

    if (digitalRead(SWITCH_PIN) == LOW) {
      switchTurnedOff = true;
      break;
    }

    if (digitalRead(TOUCH_PIN) == HIGH) {
      Serial.println("[WAKE] Sentuhan TTP223 terdeteksi!");
      break;
    }

    configureLdrPin();
    setBuzzerOutput(0);
#if BUZZER_ACTIVE_LOW
    gpio_hold_en(BUZZER_GPIO_NUM);
#endif

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    gpio_wakeup_enable(TOUCH_GPIO_NUM, GPIO_INTR_HIGH_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    esp_sleep_enable_timer_wakeup(500000ULL);
    esp_light_sleep_start();
    gpio_wakeup_disable(TOUCH_GPIO_NUM);

    if (digitalRead(SWITCH_PIN) == LOW) {
      switchTurnedOff = true;
      break;
    }

    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_GPIO || digitalRead(TOUCH_PIN) == HIGH) {
      Serial.println("[WAKE] Dibangunkan oleh sentuhan TTP223!");
      break;
    }

    if (reason == SLEEP_DARK) {
      int ldrNow = readFilteredLDR();
      if (isEnvironmentBright(ldrNow)) {
        Serial.printf("[WAKE] Cahaya kembali terang! ADC LDR = %d (Batas <= %d)\n",
                      ldrNow, dynamicBrightThreshold);
        break;
      }
    }
  }

  gpio_hold_dis(BUZZER_GPIO_NUM);

  if (switchTurnedOff) {
    enterDeepSleepBySwitch();
  }

  setupTouchDigitalPin();
  touchTriggered = false;
  lastTouchIsrUs = esp_timer_get_time();
  attachInterrupt(digitalPinToInterrupt(TOUCH_PIN), onTouchISR, RISING);

  darkCounter = 0;
  lastInteractionTime = millis();
  playWakeUpAnimation();
  currentMood = MOOD_NORMAL;
  lastMoodChange = millis();
  moodInterval = random(6000, 10000);
}

void setMood(Mood newMood, unsigned long nextInterval) {
  currentMood = newMood;
  lastMoodChange = millis();
  moodInterval = nextInterval;
  animFrame = 0;

  prefs.putUChar("lastMood", (uint8_t)currentMood);

  if (newMood == MOOD_ANGRY) {
    playSfx(SFX_ANGRY, 3);
  }

  Serial.printf("[MOOD] State baru: %d\n", (int)currentMood);
}

void processTouchEvent() {
  if (!touchTriggered) return;
  touchTriggered = false;
  lastInteractionTime = millis();

  totalPetCount++;
  prefs.putUInt("petCount", totalPetCount);

  Serial.printf("[TOUCH] Di-pet! Total pet (NVS): %lu\n", (unsigned long)totalPetCount);

  if (currentMood == MOOD_SLEEP) {
    playSfx(SFX_PET, 3);
    setMood(MOOD_NORMAL, random(6000, 10000));
  } else if (currentMood == MOOD_ANGRY || currentMood == MOOD_BORED || currentMood == MOOD_NORMAL) {
    playSfx(SFX_PET, 3);
    setMood(MOOD_HAPPY, random(8000, 12000));
  } else if (currentMood == MOOD_HAPPY) {
    playSfx(SFX_SUPER_PET, 5);
    setMood(MOOD_SUPER_HAPPY, random(7000, 10000));
  } else if (currentMood == MOOD_SUPER_HAPPY) {
    playSfx(SFX_SUPER_PET, 5);
    lastMoodChange = millis();
  }
}

void updateRandomAI() {
  unsigned long now = millis();
  if (now - lastMoodChange < moodInterval) return;

  int roll = random(0, 100);

  switch (currentMood) {
    case MOOD_SUPER_HAPPY:
      setMood(MOOD_HAPPY, random(7000, 11000));
      break;
    case MOOD_HAPPY:
      setMood(MOOD_NORMAL, random(6000, 10000));
      break;
    case MOOD_NORMAL:
      if (roll < 40) setMood(MOOD_BORED, random(6000, 10000));
      else if (roll < 75) setMood(MOOD_ANGRY, random(6000, 9000));
      else setMood(MOOD_SLEEP, random(10000, 16000));
      break;
    case MOOD_BORED:
      if (roll < 45) setMood(MOOD_SLEEP, random(10000, 16000));
      else if (roll < 80) setMood(MOOD_ANGRY, random(6000, 9000));
      else setMood(MOOD_NORMAL, random(5000, 8000));
      break;
    case MOOD_ANGRY:
      if (roll < 60) setMood(MOOD_BORED, random(6000, 10000));
      else setMood(MOOD_NORMAL, random(5000, 8000));
      break;
    case MOOD_SLEEP:
      if (roll < 25) setMood(MOOD_NORMAL, random(6000, 10000));
      else lastMoodChange = now;
      break;
  }
}

void drawFace() {
  display.clearDisplay();
  int bounceY = (animFrame % 2 == 0) ? 0 : -2;

  switch (currentMood) {
    case MOOD_NORMAL: {
      if (isBlinking) {
        display.fillRect(28, 30, 24, 4, SSD1306_WHITE);
        display.fillRect(76, 30, 24, 4, SSD1306_WHITE);
      } else {
        display.fillRoundRect(28, 18, 24, 24, 6, SSD1306_WHITE);
        display.fillRoundRect(76, 18, 24, 24, 6, SSD1306_WHITE);
        display.fillCircle(35, 24, 3, SSD1306_BLACK);
        display.fillCircle(83, 24, 3, SSD1306_BLACK);
      }
      display.fillRect(58, 50, 12, 3, SSD1306_WHITE);
      break;
    }

    case MOOD_HAPPY: {
      display.fillCircle(40, 30 + bounceY, 13, SSD1306_WHITE);
      display.fillCircle(40, 35 + bounceY, 13, SSD1306_BLACK);
      display.fillCircle(88, 30 + bounceY, 13, SSD1306_WHITE);
      display.fillCircle(88, 35 + bounceY, 13, SSD1306_BLACK);
      display.drawCircle(64, 44 + bounceY, 10, SSD1306_WHITE);
      display.fillRect(52, 32 + bounceY, 24, 13, SSD1306_BLACK);
      break;
    }

    case MOOD_SUPER_HAPPY: {
      display.fillCircle(40, 30 + bounceY, 14, SSD1306_WHITE);
      display.fillCircle(40, 36 + bounceY, 14, SSD1306_BLACK);
      display.fillCircle(88, 30 + bounceY, 14, SSD1306_WHITE);
      display.fillCircle(88, 36 + bounceY, 14, SSD1306_BLACK);
      display.fillCircle(64, 44 + bounceY, 11, SSD1306_WHITE);
      display.fillRect(52, 32 + bounceY, 24, 12, SSD1306_BLACK);

      int hx = 110;
      int hy = 10 + bounceY;
      display.fillCircle(hx - 2, hy, 2, SSD1306_WHITE);
      display.fillCircle(hx + 2, hy, 2, SSD1306_WHITE);
      display.fillTriangle(hx - 4, hy + 1, hx + 4, hy + 1, hx, hy + 6, SSD1306_WHITE);
      break;
    }

    case MOOD_ANGRY: {
      display.fillRoundRect(28, 22, 24, 18, 4, SSD1306_WHITE);
      display.fillRoundRect(76, 22, 24, 18, 4, SSD1306_WHITE);
      display.fillTriangle(26, 18, 54, 18, 54, 29, SSD1306_BLACK);
      display.fillTriangle(74, 18, 102, 18, 74, 29, SSD1306_BLACK);
      display.drawLine(54, 52, 64, 47, SSD1306_WHITE);
      display.drawLine(64, 47, 74, 52, SSD1306_WHITE);
      break;
    }

    case MOOD_BORED: {
      display.fillRoundRect(28, 20, 24, 20, 4, SSD1306_WHITE);
      display.fillRoundRect(76, 20, 24, 20, 4, SSD1306_WHITE);
      display.fillRect(26, 18, 28, 10, SSD1306_BLACK);
      display.fillRect(74, 18, 28, 10, SSD1306_BLACK);
      int lookX = (animFrame % 2 == 0) ? 33 : 42;
      display.fillCircle(lookX, 33, 3, SSD1306_BLACK);
      display.fillCircle(lookX + 48, 33, 3, SSD1306_BLACK);
      display.drawLine(56, 50, 72, 50, SSD1306_WHITE);
      break;
    }

    case MOOD_SLEEP: {
      display.fillRect(28, 32, 24, 3, SSD1306_WHITE);
      display.fillRect(76, 32, 24, 3, SSD1306_WHITE);
      display.drawCircle(64, 48, 3, SSD1306_WHITE);
      display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(98, 14 + bounceY);
      display.print("z");
      display.setCursor(107, 7 + bounceY);
      display.print("Z");
      break;
    }
  }

  display.display();
}

void setup() {
  Serial.begin(115200);
  delay(200);

#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  esp_task_wdt_config_t wdt_config = {
    .timeout_ms = 5000,
    .idle_core_mask = 0,
    .trigger_panic = true
  };
  esp_task_wdt_init(&wdt_config);
#else
  esp_task_wdt_init(5, true);
#endif
  esp_task_wdt_add(NULL);

  pinMode(SWITCH_PIN, INPUT);
  setupTouchDigitalPin();
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);
  buzzerInit();

  Wire.begin(OLED_SDA_PIN, OLED_SCL_PIN);
  Wire.beginTransmission(SCREEN_ADDRESS);
  if (Wire.endTransmission() != 0 || !display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS)) {
    Serial.println(F("[ERROR] OLED I2C tidak merespons! Periksa pin D21 & D22."));
    while (true) {
      delay(100);
    }
  }

  if (digitalRead(SWITCH_PIN) == LOW) {
    enterDeepSleepBySwitch();
  }

  prefs.begin("aikeychain", false);
  totalPetCount = prefs.getUInt("petCount", 0);
  uint8_t savedMood = prefs.getUChar("lastMood", (uint8_t)MOOD_NORMAL);

  // Kalibrasi otomatis terhadap cahaya ruangan saat boot
  int baselineLdr = readFilteredLDR();
  if (baselineLdr >= 3980) {
    // Jika awal menyala sudah 4095, pin LDR kemungkinan belum tersambung
    ldrConnected = false;
    Serial.println("[WARN] Baseline LDR >= 3980 (periksa sambungan D33 S dan D33 G).");
  } else {
    ldrConnected = true;
    dynamicDarkThreshold   = constrain(baselineLdr + 160, 1200, 4050);
    dynamicBrightThreshold = dynamicDarkThreshold - 80; // = baselineLdr + 80
  }

  Serial.printf("[BOOT] Total Pet: %lu | Baseline LDR: %d | Gelap >= %d | Terang <= %d\n",
                (unsigned long)totalPetCount, baselineLdr,
                dynamicDarkThreshold, dynamicBrightThreshold);

  randomSeed(baselineLdr);
  attachInterrupt(digitalPinToInterrupt(TOUCH_PIN), onTouchISR, RISING);

  playWakeUpAnimation();
  currentMood = (savedMood <= MOOD_SLEEP) ? (Mood)savedMood : MOOD_NORMAL;
  lastMoodChange = millis();
  moodInterval = 6000;
  lastInteractionTime = millis();
}

void loop() {
  esp_task_wdt_reset();

  if (digitalRead(SWITCH_PIN) == LOW) {
    delay(40);
    if (digitalRead(SWITCH_PIN) == LOW) {
      playShutdownOrSleepAnimation("Power Off...", true);
      enterDeepSleepBySwitch();
    }
  }

  unsigned long now = millis();

  processTouchEvent();
  updateBuzzer();

  if (now - lastLdrRead >= 250) {
    lastLdrRead = now;
    currentLdrValue = readFilteredLDR();

    if (isEnvironmentDark(currentLdrValue)) {
      darkCounter++;
      if (darkCounter >= DARK_CONFIRM_COUNT) {
        enterPowerSavingSleep(SLEEP_DARK);
        return;
      }
    } else {
      darkCounter = 0;
    }
  }

  if (now - lastDebugPrint >= 1000) {
    lastDebugPrint = now;
    Serial.printf("[MONITOR] LDR=%d (Gelap>=%d, Terang<=%d) | Touch=%d | Mood=%d\n",
                  currentLdrValue, dynamicDarkThreshold, dynamicBrightThreshold,
                  digitalRead(TOUCH_PIN), (int)currentMood);
  }

  if (now - lastInteractionTime >= IDLE_TIMEOUT_MS) {
    enterPowerSavingSleep(SLEEP_IDLE);
    return;
  }

  updateRandomAI();

  if (currentMood == MOOD_NORMAL) {
    if (!isBlinking && now - lastBlink > 3500) {
      isBlinking = true;
      lastBlink = now;
    } else if (isBlinking && now - lastBlink > 140) {
      isBlinking = false;
      lastBlink = now;
    }
  } else {
    isBlinking = false;
  }

  if (now - lastAnimTime > 450) {
    animFrame++;
    lastAnimTime = now;
  }

  drawFace();
  delay(25);
}