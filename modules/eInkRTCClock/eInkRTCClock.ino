/*
 * Blue Pill analog eInk clock: DS3231 RTC + quadrature rotary encoder.
 *
 * Wiring (STM32F103 Blue Pill):
 *   DS3231 SDA -> PB7, SCL -> PB6, VCC -> 3.3 V, GND -> GND
 *   Encoder A -> PA8 (TIM1_CH1), B -> PA9 (TIM1_CH2)
 *   Encoder push switch -> PB15 and GND
 *   eInk (MH-ET Live 1.54", SPI1): CLK -> PA5, DIN -> PA7, CS -> PA4,
 *                                  DC -> PA3, RST -> PA2, BUSY -> PA1,
 *                                  VCC -> 3.3 V (never 5 V), GND -> GND
 *
 * The time comes from the DS3231. The analog face (from ../eInkClock) is
 * redrawn once a minute with a partial update, and with a full refresh at
 * 00:00 and 12:00 to clear accumulated ghosting.
 *
 * Setting the time: press the encoder once to adjust minutes (one square in
 * the top-left corner), again for hours (two squares), and a third time to
 * write the time to the DS3231 (seconds = 0) and return to normal. Turning
 * the encoder clockwise increases the value. Mode changes are logged to USB
 * serial at 115200 baud.
 *
 * Note: e-paper refreshes block loop() for a second or two, so the button is
 * not sampled during a refresh (the encoder is hardware-decoded and keeps
 * counting).
 *
 * Requires the STM32duino core, Adafruit RTClib and GxEPD2
 *   arduino-cli lib install "GxEPD2"
 */
#include <Wire.h>
#include <SPI.h>
#include "RTClib.h"
#include <GxEPD2_BW.h>
#include <Fonts/FreeSansBold9pt7b.h>

RTC_DS3231 rtc;

// TIM1 provides hardware quadrature decoding on PA8 (CH1) and PA9 (CH2).
HardwareTimer *encoderTimer = new HardwareTimer(TIM1);

// Push switch connects PB15 to ground when pressed.
const int SW_PIN = PB15;

// Clock-setting state. Each button press advances NORMAL -> MINUTES -> HOURS
// -> NORMAL; turning the encoder edits the field in the current mode.
enum Mode : uint8_t { MODE_NORMAL, MODE_MINUTES, MODE_HOURS };
static Mode mode = MODE_NORMAL;
static uint8_t setHour = 0, setMinute = 0;  // the time being edited
static bool displayDirty = false;           // screen no longer matches state
static uint16_t lastEncRaw = 0;             // TIM1->CNT at the last read
static int16_t encAccum = 0;                // quarter-steps not yet a detent

const unsigned long DEBOUNCE_MS = 80;
bool lastButtonState = HIGH;     // debounced state
bool lastRawButtonState = HIGH;  // last raw reading
unsigned long lastButtonChange = 0;
unsigned long lastRtcPoll = 0;

// ---------------------------------------------------------------------------
// Panel selection
// ---------------------------------------------------------------------------
// Current MH-ET Live 1.54" modules use an SSD1681 controller (GxEPD2_154_D67).
// Older ones shipped with an IL3829/SSD1608 (GxEPD2_154). See ../eInk/eInk.ino.
#define PANEL_IL3829 0

#if PANEL_IL3829
  #define PANEL_CLASS GxEPD2_154
#else
  #define PANEL_CLASS GxEPD2_154_D67
#endif

#define EPD_CS   PA4
#define EPD_DC   PA3
#define EPD_RST  PA2
#define EPD_BUSY PA1

#define PAGE_HEIGHT (PANEL_CLASS::HEIGHT / 4)

GxEPD2_BW<PANEL_CLASS, PAGE_HEIGHT> display(
    PANEL_CLASS(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));

// ---------------------------------------------------------------------------
// Clock face geometry
// ---------------------------------------------------------------------------
#define CENTER_X       100
#define CENTER_Y       100

#define BEZEL_OUTER_R   99
#define BEZEL_INNER_R   96

#define TICK_OUTER_R    92
#define MINUTE_TICK_R   87
#define HOUR_TICK_R     80
#define HOUR_TICK_HALFW  2

#define NUMERAL_R       66

#define HOUR_HAND_LEN   54
#define HOUR_HAND_HALFW  5
#define HOUR_HAND_TAIL  14

#define MIN_HAND_LEN    84
#define MIN_HAND_HALFW   4
#define MIN_HAND_TAIL   16

#define HUB_R            5

// Backstop for when the 00:00/12:00 full refresh is missed (e.g. the RTC was
// adjusted across the boundary).
#define FULL_REFRESH_PARTIALS (12 * 60)

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

// Captured once per update: GxEPD2's paged drawing runs the draw code once per
// page, so reading the RTC inside it could leave bands showing different times.
static uint8_t drawHour = 0;
static uint8_t drawMinute = 0;
static Mode drawMode = MODE_NORMAL;

// 0 degrees is 12 o'clock, angles increase clockwise.
static void polar(float deg, float r, int16_t *x, int16_t *y) {
  float a = deg * float(PI) / 180.0f;
  *x = int16_t(CENTER_X + lroundf(r * sinf(a)));
  *y = int16_t(CENTER_Y - lroundf(r * cosf(a)));
}

// A radial bar of a given width, as two triangles.
static void fillRadialBar(float deg, float rInner, float rOuter,
                          float halfWidth, uint16_t color) {
  float a = deg * float(PI) / 180.0f;
  float ux = sinf(a), uy = -cosf(a);   // outward along the radius
  float px = -uy, py = ux;             // perpendicular to it

  int16_t x0 = int16_t(CENTER_X + lroundf(ux * rInner + px * halfWidth));
  int16_t y0 = int16_t(CENTER_Y + lroundf(uy * rInner + py * halfWidth));
  int16_t x1 = int16_t(CENTER_X + lroundf(ux * rOuter + px * halfWidth));
  int16_t y1 = int16_t(CENTER_Y + lroundf(uy * rOuter + py * halfWidth));
  int16_t x2 = int16_t(CENTER_X + lroundf(ux * rOuter - px * halfWidth));
  int16_t y2 = int16_t(CENTER_Y + lroundf(uy * rOuter - py * halfWidth));
  int16_t x3 = int16_t(CENTER_X + lroundf(ux * rInner - px * halfWidth));
  int16_t y3 = int16_t(CENTER_Y + lroundf(uy * rInner - py * halfWidth));

  display.fillTriangle(x0, y0, x1, y1, x2, y2, color);
  display.fillTriangle(x0, y0, x2, y2, x3, y3, color);
}

// Centres the text's bounding box on (cx, cy) rather than on the cursor.
static void drawTextCenteredAt(const char *text, int16_t cx, int16_t cy) {
  int16_t x1, y1;
  uint16_t w, h;
  display.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  display.setCursor(cx - (x1 + int16_t(w) / 2), cy - (y1 + int16_t(h) / 2));
  display.print(text);
}

// A tapered hand: a long point one way, a short counterweight the other.
static void drawHand(float deg, int16_t length, int16_t halfWidth,
                     int16_t tail) {
  int16_t tipX, tipY, leftX, leftY, rightX, rightY, tailX, tailY;
  polar(deg, length, &tipX, &tipY);
  polar(deg - 90.0f, halfWidth, &leftX, &leftY);
  polar(deg + 90.0f, halfWidth, &rightX, &rightY);
  polar(deg + 180.0f, tail, &tailX, &tailY);

  display.fillTriangle(tipX, tipY, leftX, leftY, rightX, rightY, GxEPD_BLACK);
  display.fillTriangle(leftX, leftY, rightX, rightY, tailX, tailY, GxEPD_BLACK);
}

static void drawClockFace() {
  display.fillScreen(GxEPD_WHITE);
  display.setTextColor(GxEPD_BLACK);

  for (int16_t r = BEZEL_INNER_R; r <= BEZEL_OUTER_R; r++) {
    display.drawCircle(CENTER_X, CENTER_Y, r, GxEPD_BLACK);
  }

  // Minute track: 60 ticks, every fifth one long and wide.
  for (uint8_t i = 0; i < 60; i++) {
    float a = i * 6.0f;
    if (i % 5 == 0) {
      fillRadialBar(a, HOUR_TICK_R, TICK_OUTER_R, HOUR_TICK_HALFW, GxEPD_BLACK);
    } else {
      int16_t x0, y0, x1, y1;
      polar(a, MINUTE_TICK_R, &x0, &y0);
      polar(a, TICK_OUTER_R, &x1, &y1);
      display.drawLine(x0, y0, x1, y1, GxEPD_BLACK);
    }
  }

  // Numerals 1..12, each centred on its own hour angle.
  display.setFont(&FreeSansBold9pt7b);
  for (uint8_t n = 1; n <= 12; n++) {
    int16_t x, y;
    polar(n * 30.0f, NUMERAL_R, &x, &y);
    char label[3];
    snprintf(label, sizeof(label), "%u", n);
    drawTextCenteredAt(label, x, y);
  }

  // The hour hand advances smoothly through the hour (0.5 deg/min).
  float minuteAngle = drawMinute * 6.0f;
  float hourAngle = (drawHour % 12) * 30.0f + drawMinute * 0.5f;

  drawHand(hourAngle, HOUR_HAND_LEN, HOUR_HAND_HALFW, HOUR_HAND_TAIL);
  drawHand(minuteAngle, MIN_HAND_LEN, MIN_HAND_HALFW, MIN_HAND_TAIL);

  // Pivot, drawn last so it sits on top of both hands.
  display.fillCircle(CENTER_X, CENTER_Y, HUB_R, GxEPD_BLACK);
  display.fillCircle(CENTER_X, CENTER_Y, HUB_R - 3, GxEPD_WHITE);

  // Mode marker in the top-left corner, outside the dial: one square while
  // editing minutes, two while editing hours.
  if (drawMode != MODE_NORMAL) {
    display.fillRect(2, 2, 8, 8, GxEPD_BLACK);
    if (drawMode == MODE_HOURS) display.fillRect(14, 2, 8, 8, GxEPD_BLACK);
  }
}

static void showClock(uint8_t hh, uint8_t mm, Mode m, bool fullRefresh) {
  drawHour = hh;
  drawMinute = mm;
  drawMode = m;

  if (fullRefresh) {
    display.setFullWindow();
  } else {
    display.setPartialWindow(0, 0, display.width(), display.height());
  }

  display.firstPage();
  do {
    drawClockFace();
  } while (display.nextPage());

  // The image is bistable; hibernate() drops the controller into deep sleep.
  // GxEPD2 re-initialises it on the next draw (RST must be wired).
  display.hibernate();
}

// Draws the given time; full refresh on first draw, at 00:00/12:00, and as a
// backstop after FULL_REFRESH_PARTIALS partial updates.
static void drawTime(uint8_t hh, uint8_t mm, Mode m) {
  static bool drawnOnce = false;
  static uint16_t partialsSinceFull = 0;

  bool full = !drawnOnce || (m == MODE_NORMAL && hh % 12 == 0 && mm == 0) ||
              (partialsSinceFull >= FULL_REFRESH_PARTIALS);
  showClock(hh, mm, m, full);
  drawnOnce = true;
  partialsSinceFull = full ? 0 : uint16_t(partialsSinceFull + 1);
  displayDirty = false;
}

// Whole detents turned since the last call (positive = clockwise). The
// counter is hardware-decoded, so turns made during a slow refresh are kept.
static int16_t encoderDetents() {
  uint16_t raw = uint16_t(TIM1->CNT);
  encAccum += int16_t(raw - lastEncRaw);  // modular difference handles wrap
  lastEncRaw = raw;
  int16_t d = encAccum / 4;
  encAccum -= d * 4;
  return d;
}

static void onButtonPress() {
  if (mode == MODE_NORMAL) {
    DateTime now = rtc.now();
    setHour = now.hour();
    setMinute = now.minute();
    mode = MODE_MINUTES;
  } else if (mode == MODE_MINUTES) {
    mode = MODE_HOURS;
  } else {
    DateTime n = rtc.now();  // keep the date, set the time with seconds = 0
    rtc.adjust(DateTime(n.year(), n.month(), n.day(), setHour, setMinute, 0));
    mode = MODE_NORMAL;
  }
  displayDirty = true;
  Serial.println(mode == MODE_NORMAL ? "Clock set" :
                 mode == MODE_MINUTES ? "Set minutes" : "Set hours");
}

// ---------------------------------------------------------------------------

void setup() {
  // Initialize USB Serial
  Serial.begin(115200);
  while (!Serial && millis() < 3000); // Wait up to 3s for Serial Monitor

  // Workaround for STM32 core 3.0.0 never initialising SPI at default
  // settings (SPI1 clock never gated on, first transfer hangs). See
  // ../eInk/README.md and ../eInkClock/eInkClock.ino.
  SPI.begin();
  SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE1));
  SPI.endTransaction();

  // 1. Setup Switch Pin
  pinMode(SW_PIN, INPUT_PULLUP);

  // 2. Setup I2C & DS3231 on PB6 (SCL) and PB7 (SDA)
  Wire.setSDA(PB7);
  Wire.setSCL(PB6);
  Wire.begin();

  if (!rtc.begin()) {
    Serial.println("Couldn't find DS3231 RTC! Check wiring on PB6/PB7.");
    while (1);
  }

  // To set the RTC, uncomment this line, upload once, then comment it again
  // and upload again. Leaving it enabled resets the clock on every reboot.
  // rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));

  // A stopped/lost-power RTC needs setting before its time can be trusted.
  if (rtc.lostPower()) {
    Serial.println("RTC lost power; set the time with rtc.adjust() before use.");
  }

  // 3. Setup TIM1 in Hardware Encoder Mode on PA8 and PA9
  pinMode(PA8, INPUT_PULLUP);
  pinMode(PA9, INPUT_PULLUP);

  encoderTimer->pause();
  encoderTimer->setOverflow(65535); // Max 16-bit counter value

  // Configure TIM1 for quadrature encoder mode 3 (x4 edge counting).
  TIM1->SMCR |= TIM_SMCR_SMS_0 | TIM_SMCR_SMS_1; // Encoder mode 3
  TIM1->CCMR1 |= TIM_CCMR1_CC1S_0 | TIM_CCMR1_CC2S_0; // Map TI1 to CH1, TI2 to CH2
  TIM1->CCMR1 |= (0x0F << 4) | (0x0F << 12); // Add input debounce filter
  TIM1->CNT = 32768; // Start in the middle to easily track +/- movement

  encoderTimer->resume();

  // 4. Setup the eInk display and draw the first frame
  display.init(0);  // 0 = no GxEPD2 diagnostics on Serial
  display.setRotation(0);
  DateTime now = rtc.now();
  drawTime(now.hour(), now.minute(), MODE_NORMAL);
  lastEncRaw = uint16_t(TIM1->CNT);

  Serial.println("System Ready: DS3231 + Hardware Encoder + eInk clock");
}

void loop() {
  // --- 1. Encoder: edits the current field while in a setting mode ---
  int16_t d = encoderDetents();  // always consumed, so idle turns are dropped
  if (d != 0 && mode == MODE_MINUTES) {
    setMinute = uint8_t(((int16_t(setMinute) + d) % 60 + 60) % 60);
    displayDirty = true;
  } else if (d != 0 && mode == MODE_HOURS) {
    setHour = uint8_t(((int16_t(setHour) + d) % 24 + 24) % 24);
    displayDirty = true;
  }

  // --- 2. Push button (stable-for-N-ms debounce; acts on press) ---
  bool rawButtonState = digitalRead(SW_PIN);
  if (rawButtonState != lastRawButtonState) {
    lastRawButtonState = rawButtonState;
    lastButtonChange = millis();
  }
  if (millis() - lastButtonChange >= DEBOUNCE_MS && rawButtonState != lastButtonState) {
    lastButtonState = rawButtonState;
    if (lastButtonState == LOW) onButtonPress();
  }

  // --- 3. Redraw ---
  // In a setting mode the face shows the edited time; in normal mode it
  // follows the DS3231, polled once a second.
  if (mode != MODE_NORMAL) {
    if (displayDirty) drawTime(setHour, setMinute, mode);
  } else if (displayDirty || millis() - lastRtcPoll >= 1000) {
    lastRtcPoll = millis();
    DateTime now = rtc.now();
    static uint8_t shownMinute = 0xFF;
    if (displayDirty || now.minute() != shownMinute) {
      drawTime(now.hour(), now.minute(), MODE_NORMAL);
      shownMinute = now.minute();
    }
  }
}
