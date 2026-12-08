#include <FastLED.h>
#include <SPI.h>
#include <WiFi.h>
#include <time.h>

// ================== WI-FI ==================
const char* ssid     = "iSasha";
const char* password = "66rmiy7mghzvy";

// Часовой пояс: 3*3600 = UTC+3 (Москва). Для Еревана поставьте 4 * 3600
const long gmtOffset_sec      = 3 * 3600;
const int  daylightOffset_sec = 0;

// ================== ЛЕНТА ==================
#define LED_PIN     17
#define NUM_LEDS    144
#define BRIGHTNESS  100
#define LED_TYPE    WS2812B
#define COLOR_ORDER GRB      // у вашей ленты порядок GRB (на RGB был зелёный вместо оранжевого)

CRGB leds[NUM_LEDS];

// ================== ЭКРАН (NOKIA 5110 / PCD8544) ==================
#define LCD_RST_PIN 4
#define LCD_CE_PIN  5
#define LCD_DC_PIN  16
#define LCD_DIN_PIN 23
#define LCD_CLK_PIN 18
#define LCD_BL_PIN  27

// На большинстве модулей Nokia 5110 подсветка включается LOW; если у вас иначе — поменяйте на HIGH
#define LCD_BL_ON   LOW
#define LCD_BL_OFF  HIGH

// Подбирается в проверочном скетче (обычно 0x28..0x4F)
const uint8_t LCD_CONTRAST = 0x3C;

constexpr int LCD_W = 84;
constexpr int LCD_H = 48;
constexpr int LCD_BANKS = LCD_H / 8;

uint8_t lcdBuf[LCD_BANKS * LCD_W];

struct Glyph5x7 {
  char ch;
  uint8_t cols[5];
};

constexpr Glyph5x7 LCD_FONT[] = {
  {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
  {':', {0x00, 0x00, 0x24, 0x00, 0x00}},
  {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}},
  {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
  {'2', {0x42, 0x61, 0x51, 0x49, 0x46}},
  {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
  {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}},
  {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
  {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
  {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
  {'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
  {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
  {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}},
  {'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
  {'E', {0x7F, 0x49, 0x49, 0x49, 0x41}},
  {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
  {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
  {'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
  {'W', {0x3F, 0x40, 0x38, 0x40, 0x3F}},
};

// ================== КНОПКА ==================
#define BUTTON_PIN  14
const unsigned long DEBOUNCE_MS = 40;

// ================== ТАЙМЕР ==================
const unsigned long WORK_MS   = 25UL * 60UL * 1000UL;  // работа
const unsigned long BREAK_MS  =  5UL * 60UL * 1000UL;  // перерыв
const unsigned long ALERT_MS  = 2000;                  // мигание ленты при смене фазы

enum Mode  { MODE_CLOCK, MODE_TIMER };
enum Phase { PH_WORK, PH_BREAK };

Mode          currentMode  = MODE_CLOCK;
Phase         phase        = PH_WORK;
unsigned long phaseEndMs   = 0;
unsigned long alertUntil   = 0;
long          lastShownSec = -1;

// Объявления функций (чтобы Arduino IDE не путалась в порядке)
void startPhase(Phase p);
void screenOff();
void screenOn();
bool buttonPressed();
void setDigit(int group, int digit, CRGB color);
void enterClockMode();
void runClockMode();
unsigned long phaseDuration();
CRGB phaseColorLed();
unsigned long remainingMs();
void enterTimerMode();
void drawTimerStatic();
void drawTimerDynamic();
void renderTimerLeds();
void runTimerMode();

// ================== ЭКРАН: НИЗКОУРОВНЕВАЯ ОТРИСОВКА ==================
const uint8_t* lcdFindGlyph(char c) {
  if (c >= 'a' && c <= 'z') {
    c = c - 'a' + 'A';
  }
  for (size_t i = 0; i < sizeof(LCD_FONT) / sizeof(LCD_FONT[0]); i++) {
    if (LCD_FONT[i].ch == c) {
      return LCD_FONT[i].cols;
    }
  }
  return LCD_FONT[0].cols;
}

void lcdCmd(uint8_t cmd) {
  digitalWrite(LCD_DC_PIN, LOW);
  digitalWrite(LCD_CE_PIN, LOW);
  SPI.transfer(cmd);
  digitalWrite(LCD_CE_PIN, HIGH);
}

void lcdClearBuf() {
  memset(lcdBuf, 0, sizeof(lcdBuf));
}

void lcdSetPixel(int x, int y, bool on = true) {
  if (x < 0 || x >= LCD_W || y < 0 || y >= LCD_H) return;
  int bank = y / 8;
  uint8_t bit = 1 << (y % 8);
  if (on) lcdBuf[bank * LCD_W + x] |= bit;
  else    lcdBuf[bank * LCD_W + x] &= ~bit;
}

void lcdFillRect(int x, int y, int w, int h, bool on = true) {
  for (int i = x; i < x + w; i++) {
    for (int j = y; j < y + h; j++) {
      lcdSetPixel(i, j, on);
    }
  }
}

void lcdDrawRect(int x, int y, int w, int h, bool on = true) {
  for (int i = x; i < x + w; i++) {
    lcdSetPixel(i, y, on);
    lcdSetPixel(i, y + h - 1, on);
  }
  for (int j = y; j < y + h; j++) {
    lcdSetPixel(x, j, on);
    lcdSetPixel(x + w - 1, j, on);
  }
}

int lcdTextWidth(const char* txt, int scale = 1) {
  size_t len = strlen(txt);
  if (len == 0) return 0;
  return (int)(len * 6 * scale) - scale;
}

void lcdDrawText(int x, int y, const char* txt, int scale = 1, bool on = true) {
  int cx = x;
  for (size_t i = 0; txt[i] != '\0'; i++) {
    const uint8_t* cols = lcdFindGlyph(txt[i]);
    for (int col = 0; col < 5; col++) {
      for (int row = 0; row < 7; row++) {
        if (cols[col] & (1 << row)) {
          for (int sx = 0; sx < scale; sx++) {
            for (int sy = 0; sy < scale; sy++) {
              lcdSetPixel(cx + col * scale + sx, y + row * scale + sy, on);
            }
          }
        }
      }
    }
    cx += 6 * scale;
  }
}

void lcdFlush() {
  SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
  lcdCmd(0x20); // H=0, горизонтальная адресация
  lcdCmd(0x80); // X = 0
  lcdCmd(0x40); // Bank = 0

  digitalWrite(LCD_DC_PIN, HIGH);
  digitalWrite(LCD_CE_PIN, LOW);
  SPI.transferBytes(lcdBuf, nullptr, sizeof(lcdBuf));
  digitalWrite(LCD_CE_PIN, HIGH);
  SPI.endTransaction();
}

void lcdInitHardware() {
  pinMode(LCD_RST_PIN, OUTPUT);
  pinMode(LCD_CE_PIN, OUTPUT);
  pinMode(LCD_DC_PIN, OUTPUT);
  digitalWrite(LCD_CE_PIN, HIGH);

#if LCD_BL_PIN >= 0
  pinMode(LCD_BL_PIN, OUTPUT);
  digitalWrite(LCD_BL_PIN, LCD_BL_OFF);
#endif

  digitalWrite(LCD_RST_PIN, LOW);
  delay(60);
  digitalWrite(LCD_RST_PIN, HIGH);
  delay(60);

  SPI.begin(LCD_CLK_PIN, -1, LCD_DIN_PIN, LCD_CE_PIN);
  SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));

  lcdCmd(0x21);                  // Расширенный набор команд (H=1)
  lcdCmd(0x80 | LCD_CONTRAST);   // Контрастность
  lcdCmd(0x04);                  // Температурный коэффициент
  lcdCmd(0x14);                  // Bias 1:48
  lcdCmd(0x20);                  // Обычный набор команд (H=0)
  lcdCmd(0x0C);                  // Нормальный режим отображения

  SPI.endTransaction();
}

// ================== ЭКРАН: ВКЛ / ВЫКЛ ==================
void screenOff() {
  lcdClearBuf();
  lcdFlush();
#if LCD_BL_PIN >= 0
  digitalWrite(LCD_BL_PIN, LCD_BL_OFF);
#endif
}

void screenOn() {
#if LCD_BL_PIN >= 0
  digitalWrite(LCD_BL_PIN, LCD_BL_ON);
#endif
}

// ================== SETUP ==================
void setup() {
  Serial.begin(115200);

  pinMode(BUTTON_PIN, INPUT_PULLUP);

  FastLED.addLeds<LED_TYPE, LED_PIN, COLOR_ORDER>(leds, NUM_LEDS);
  FastLED.setBrightness(BRIGHTNESS);
  FastLED.clear();
  FastLED.show();

  lcdInitHardware();
  screenOff();

  Serial.print("Подключение к Wi-Fi");
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);

  unsigned long startAttempt = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 10000) {
    delay(500);
    Serial.print(".");
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWi-Fi подключен!");
  } else {
    Serial.println("\nНе удалось подключиться к Wi-Fi (будет пробовать позже).");
  }

  // NTP настраиваем всегда: когда Wi-Fi появится, время подтянется само
  configTime(gmtOffset_sec, daylightOffset_sec, "pool.ntp.org", "time.nist.gov");

  enterClockMode();
}

// ================== LOOP ==================
void loop() {
  if (buttonPressed()) {
    if (currentMode == MODE_CLOCK) {
      enterTimerMode();               // часы -> таймер работы 25:00
    } else if (phase == PH_WORK) {
      startPhase(PH_BREAK);           // работа -> пауза 5:00
    } else {
      enterClockMode();               // пауза -> часы
    }
  }

  if (currentMode == MODE_CLOCK) runClockMode();
  else                           runTimerMode();
}

// ================== КНОПКА ==================
// true один раз в момент нажатия
bool buttonPressed() {
  static bool lastReading = HIGH;
  static bool stableState = HIGH;
  static unsigned long lastChange = 0;

  bool reading = digitalRead(BUTTON_PIN);

  if (reading != lastReading) {
    lastChange = millis();
    lastReading = reading;
  }

  if ((millis() - lastChange) > DEBOUNCE_MS && reading != stableState) {
    stableState = reading;
    if (stableState == LOW) return true;
  }
  return false;
}

// ================== ЛЕНТА: ЦИФРЫ ==================
// 6 групп по 10 светодиодов (цифры 0-9), первый светодиод группы пропускается
void setDigit(int group, int digit, CRGB color) {
  leds[group * 10 + 1 + digit] = color;
}

// ================== РЕЖИМ 1: ЧАСЫ ==================
void enterClockMode() {
  currentMode = MODE_CLOCK;
  screenOff();
  FastLED.clear();
  FastLED.show();
  Serial.println("Режим: часы");
}

void runClockMode() {
  static unsigned long lastUpdate = 0;
  if (millis() - lastUpdate < 200) return;
  lastUpdate = millis();

  FastLED.clear();

  struct tm t;
  if (getLocalTime(&t, 0)) {
    CRGB orange = CRGB(40, 15, 0);
    setDigit(0, t.tm_hour / 10, orange);
    setDigit(1, t.tm_hour % 10, orange);
    setDigit(2, t.tm_min  / 10, orange);
    setDigit(3, t.tm_min  % 10, orange);
    setDigit(4, t.tm_sec  / 10, orange);
    setDigit(5, t.tm_sec  % 10, orange);
  } else {
    // время ещё не получено: мигает первый светодиод
    if ((millis() / 500) % 2 == 0) leds[0] = CRGB(20, 0, 0);
  }

  FastLED.show();
}

// ================== РЕЖИМ 2: ТАЙМЕР ==================
unsigned long phaseDuration() {
  return (phase == PH_WORK) ? WORK_MS : BREAK_MS;
}

CRGB phaseColorLed() {
  return (phase == PH_WORK) ? CRGB(60, 0, 0) : CRGB(0, 50, 0);
}

unsigned long remainingMs() {
  long left = (long)(phaseEndMs - millis());
  return left > 0 ? (unsigned long)left : 0;
}

void enterTimerMode() {
  currentMode = MODE_TIMER;
  FastLED.clear();
  FastLED.show();
  screenOn();
  startPhase(PH_WORK);
}

// Запускает выбранную фазу (работа 25:00 или пауза 5:00) с начала
void startPhase(Phase p) {
  phase = p;
  phaseEndMs = millis() + phaseDuration();
  alertUntil = 0;
  drawTimerStatic();
  Serial.println(p == PH_WORK ? "Таймер: работа" : "Таймер: пауза");
}

void drawTimerStatic() {
  lcdClearBuf();
  lcdDrawRect(0, 0, LCD_W, LCD_H, true);

  const char* label = (phase == PH_WORK) ? "WORK" : "BREAK";
  int lx = (LCD_W - lcdTextWidth(label, 1)) / 2;
  lcdDrawText(lx, 5, label, 1, true);

  // Рамка прогресс-бара внизу экрана
  lcdDrawRect(6, 37, LCD_W - 12, 6, true);

  Serial.println("Экран вкл");

  lastShownSec = -1;
  drawTimerDynamic();
}

void drawTimerDynamic() {
  unsigned long rem = remainingMs();
  long sec = (long)((rem + 999) / 1000);          // округляем вверх
  if (sec == lastShownSec) return;
  lastShownSec = sec;

  char buf[8];
  snprintf(buf, sizeof(buf), "%02ld:%02ld", sec / 60, sec % 60);

  // Очищаем центральную область под крупное время (scale = 2 -> высота 14 px)
  lcdFillRect(4, 16, LCD_W - 8, 17, false);
  int tx = (LCD_W - lcdTextWidth(buf, 2)) / 2;
  lcdDrawText(tx, 17, buf, 2, true);

  // Прогресс-бар (сколько времени уже прошло)
  unsigned long dur = phaseDuration();
  int innerX = 8;
  int innerY = 39;
  int innerW = LCD_W - 16; // 68 px
  int innerH = 2;
  int filled = (int)(((unsigned long long)(dur - rem) * innerW) / dur);
  if (filled > innerW) filled = innerW;

  lcdFillRect(innerX, innerY, innerW, innerH, false);
  if (filled > 0) lcdFillRect(innerX, innerY, filled, innerH, true);

  lcdFlush();
}

void renderTimerLeds() {
  unsigned long rem = remainingMs();
  long sec = (long)((rem + 999) / 1000);
  int mm = sec / 60;
  int ss = sec % 60;

  FastLED.clear();

  // Во время сигнала смены фазы вся лента мигает, в паузах видны цифры
  if (alertUntil != 0 && (millis() / 250) % 2 == 0) {
    fill_solid(leds, NUM_LEDS, phaseColorLed());
  } else {
    CRGB c = phaseColorLed();
    // только минуты и секунды: группы 2-5 (те же места, что и в часах)
    setDigit(2, mm / 10, c);
    setDigit(3, mm % 10, c);
    setDigit(4, ss / 10, c);
    setDigit(5, ss % 10, c);
  }
  FastLED.show();
}

void runTimerMode() {
  unsigned long now = millis();

  // фаза закончилась: переходим к следующей, таймер идёт дальше сам
  if ((long)(phaseEndMs - now) <= 0) {
    phase = (phase == PH_WORK) ? PH_BREAK : PH_WORK;
    phaseEndMs = now + phaseDuration();
    alertUntil = now + ALERT_MS;
    drawTimerStatic();
    Serial.println(phase == PH_WORK ? "Таймер: работа" : "Таймер: перерыв");
  }

  if (alertUntil != 0 && (long)(now - alertUntil) >= 0) {
    alertUntil = 0;
  }

  drawTimerDynamic();

  static unsigned long lastLed = 0;
  if (now - lastLed >= 100) {
    lastLed = now;
    renderTimerLeds();
  }
}
