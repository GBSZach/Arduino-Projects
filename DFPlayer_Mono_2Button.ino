// EVERYTHING IN THIS CODE WAS MADE WITHOUT THE USE OF AI!!

/*
  ============================================================
  DFPlayer Mini — Mono Audio, 2 Button Version
  Button on Pin 3 = Play / Pause
  Button on Pin 5 = Next Track
  ============================================================
  WIRING:
  - DFPlayer TX   → Arduino D10 (SoftwareSerial RX)
  - DFPlayer RX   → Arduino D11 via 1kΩ resistor
  - DFPlayer VCC  → 5V,  GND → GND
  - DFPlayer SPK1 → Speaker +,  SPK2 → Speaker − (mono, direct)
  - 10k Pot: outer pins → 5V & GND, wiper → A0
  - Button PLAY  → D3, other leg → GND
  - Button NEXT  → D5, other leg → GND
  - LCD SDA → A4,  SCL → A5,  VCC → 5V,  GND → GND
  ============================================================
  SD CARD STRUCTURE (must be exact):
    SD:/01/001.mp3
    SD:/01/002.mp3
    ...
    SD:/01/100.mp3
  ============================================================
  LIBRARIES (install via Library Manager):
  - DFRobotDFPlayerMini  (by DFRobot)
  - LiquidCrystal_I2C    (by Frank de Brabander)
  ============================================================
  CHANGELOG (this version):
  - Next-track arrow (->) now only flashes briefly after pressing
    NEXT, instead of staying on the whole time it's playing.
  - Track number no longer zero-padded (shows "1/100" not "001/100").
    Line is redrawn as a fixed 16-char string each refresh so no
    leftover digits linger when the number gets shorter.
  - Volume pot reading now rejects sudden large jumps (likely a
    flaky/noisy pot) and keeps the previous volume instead.
  - LCD refresh interval changed from 500ms to 1000ms to reduce
    I2C traffic / power draw.
  - Added custom LCD icons: music note (track line), speaker
    (volume line), and a 5-segment volume bar.
  ============================================================
*/

#include <SoftwareSerial.h>
#include <DFRobotDFPlayerMini.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

// ── Pins ─────────────────────────────────────────────────
#define PIN_RX        10
#define PIN_TX        11
#define PIN_BTN_PLAY   3
#define PIN_BTN_NEXT   5
#define PIN_POT       A0

// ── Config ───────────────────────────────────────────────
#define TOTAL_TRACKS  100
#define DEBOUNCE_MS    50
#define VOL_SMOOTH      8
#define LCD_ADDR     0x27   // change to 0x3F if LCD stays blank
#define LCD_COLS       16
#define LCD_ROWS        2

// Max allowed volume change (0-30 scale) per single reading.
// Mah pot is noisy, so a jump bigger than this in one shot is
// treated as a glitch and ignored (old volume is kept).
// Raise this if you find yourself unable to change volume fast
// enough on purpose; lower it if glitches still get through.
#define MAX_VOL_STEP     3

// How long the ">" next-track arrow stays on screen after
// pressing NEXT, in milliseconds.
#define NEXT_FLASH_MS  700

// ── Custom LCD icons ─────────────────────────────────────
// CGRAM slots 1-7 (avoid slot 0 — code 0x00 is a null byte and
// breaks C-string handling in String/print). Bar segment count
// out of 5 total, mapped from the 0-30 volume range.
#define ICON_NOTE     1
#define ICON_SPEAKER  2
#define ICON_BAR      3
#define BAR_SEGMENTS  5

byte iconNote[8] = {
  B00100,
  B00110,
  B00101,
  B00101,
  B00100,
  B11100,
  B11100,
  B00000
};

byte iconSpeaker[8] = {
  B00001,
  B00011,
  B01111,
  B01111,
  B01111,
  B00011,
  B00001,
  B00000
};

byte iconBar[8] = {
  B11111,
  B11111,
  B11111,
  B11111,
  B11111,
  B11111,
  B11111,
  B11111
};

// ── Objects ──────────────────────────────────────────────
SoftwareSerial dfSerial(PIN_RX, PIN_TX);
DFRobotDFPlayerMini mp3;
LiquidCrystal_I2C lcd(LCD_ADDR, LCD_COLS, LCD_ROWS);

// ── State ────────────────────────────────────────────────
bool          isPlaying     = false;
int           currentTrack  = 1;
int           currentVol    = 5;
unsigned long trackStart    = 0;
unsigned long elapsedSec    = 0;

// Next-track arrow flash
bool          showNextArrow = false;
unsigned long nextFlashStart = 0;

// Debounce
unsigned long lastDebounce[2] = {0, 0};
bool          lastState[2]    = {HIGH, HIGH};

// LCD throttle
unsigned long lastLCDUpdate = 0;
#define LCD_REFRESH_MS 1000

// ─────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  dfSerial.begin(9600);

  pinMode(PIN_BTN_NEXT, INPUT_PULLUP);
  pinMode(PIN_BTN_PLAY, INPUT_PULLUP);

  // LCD
  lcd.init();
  lcd.backlight();
  lcd.createChar(ICON_NOTE, iconNote);
  lcd.createChar(ICON_SPEAKER, iconSpeaker);
  lcd.createChar(ICON_BAR, iconBar);
  lcdMessage("  Initializing  ", "  Please wait.. ");

  // DFPlayer
  if (!mp3.begin(dfSerial, true, true)) {
    lcdMessage(" DFPlayer Error ", "Check wiring/SD ");
    Serial.println("DFPlayer init failed. Check wiring and SD card.");
    while (true);
  }

  delay(500);
  mp3.volume(currentVol);
  mp3.EQ(DFPLAYER_EQ_NORMAL);
  mp3.outputDevice(DFPLAYER_DEVICE_SD);

  // Play first track
  mp3.play(currentTrack);
  isPlaying  = true;
  trackStart = millis();

  updateLCD();
}

// ─────────────────────────────────────────────────────────
void loop() {
  handleButtons();
  handleVolume();
  handleDFEvents();

  if (isPlaying) {
    elapsedSec = (millis() - trackStart) / 1000;
  }

  // Auto-clear the next-track arrow once its flash time is up
  if (showNextArrow && (millis() - nextFlashStart >= NEXT_FLASH_MS)) {
    showNextArrow = false;
  }

  if (millis() - lastLCDUpdate >= LCD_REFRESH_MS) {
    updateLCD();
    lastLCDUpdate = millis();
  }
}

// ── Buttons ───────────────────────────────────────────────
void handleButtons() {
  checkBtn(PIN_BTN_PLAY, 0, onPlayPause);
  checkBtn(PIN_BTN_NEXT, 1, onNext);
}

void checkBtn(int pin, int idx, void (*action)()) {
  bool state = digitalRead(pin);
  if (state == LOW && lastState[idx] == HIGH) {
    if (millis() - lastDebounce[idx] > DEBOUNCE_MS) {
      lastDebounce[idx] = millis();
      action();
    }
  }
  lastState[idx] = state;
}

void onNext() {
  currentTrack++;
  if (currentTrack > TOTAL_TRACKS) currentTrack = 1;
  mp3.play(currentTrack);
  isPlaying  = true;
  trackStart = millis();
  elapsedSec = 0;

  // Flash the "->" arrow briefly to show a track change happened
  showNextArrow  = true;
  nextFlashStart = millis();

  updateLCD();  // reflect the change immediately, don't wait for refresh tick
}

void onPlayPause() {
  if (isPlaying) {
    mp3.pause();
    isPlaying = false;
  } else {
    mp3.start();
    isPlaying  = true;
    trackStart = millis() - (elapsedSec * 1000UL);
  }
  updateLCD();
}

// ── Volume ────────────────────────────────────────────────
void handleVolume() {
  long sum = 0;
  for (int i = 0; i < VOL_SMOOTH; i++) sum += analogRead(PIN_POT);
  int newVol = map(sum / VOL_SMOOTH, 0, 1023, 0, 30);

  int delta = newVol - currentVol;
  if (delta < 0) delta = -delta;

  if (delta > MAX_VOL_STEP) {
    // Sudden big jump (0 -> 30 style glitch) — ignore it,
    // keep the previous volume instead.
    return;
  }

  if (delta >= 1) {
    currentVol = newVol;
    mp3.volume(currentVol);
  }
}

// ── DFPlayer Events ───────────────────────────────────────
void handleDFEvents() {
  if (mp3.available()) {
    uint8_t type  = mp3.readType();
    int     value = mp3.read();

    if (type == DFPlayerPlayFinished) {
      onNext();  // auto-advance
    }

    if (type == DFPlayerError) {
      Serial.print("DFPlayer Error: ");
      Serial.println(value);
      // Error codes:
      // 1 = Busy  2 = Sleeping  3 = Serial error
      // 4 = Checksum error  5 = File out of range
      // 6 = File not found / SD not found  7 = Insertion error
      // 8 = SD reading failed  10 = Entered sleep
      lcdMessage(" Player Error:  ", ("Err:" + String(value) + " See serial").c_str());
      delay(1500);
    }
  }
}

// ── LCD Helpers ───────────────────────────────────────────
void lcdMessage(const char* line1, const char* line2) {
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(line1);
  lcd.setCursor(0, 1); lcd.print(line2);
}

// Prints a string to a row, right-padded with spaces to fill
// the full LCD width. This avoids leftover characters from a
// previous, longer string (e.g. "100/100" -> "1/100") without
// needing a full lcd.clear() (which causes visible flicker).
void printLineFixed(int row, String text) {
  if (text.length() > LCD_COLS) {
    text = text.substring(0, LCD_COLS);
  } else {
    while (text.length() < LCD_COLS) text += ' ';
  }
  lcd.setCursor(0, row);
  lcd.print(text);
}

void updateLCD() {
  // Line 1: next-track arrow (flashes briefly) + note icon + track number
  String line1 = "";
  if (showNextArrow) {
    line1 += "\x7E ";  // ► arrow, only shown right after NEXT press
  } else {
    line1 += isPlaying ? "  " : "||";
  }
  line1 += char(ICON_NOTE);
  line1 += " Track ";
  line1 += String(currentTrack);
  line1 += "/";
  line1 += String(TOTAL_TRACKS);
  printLineFixed(0, line1);

  // Line 2: speaker icon + volume + mini bar + elapsed time
  unsigned long m = elapsedSec / 60;
  unsigned long s = elapsedSec % 60;

  String line2 = "";
  line2 += char(ICON_SPEAKER);
  if (currentVol < 10) line2 += " ";
  line2 += String(currentVol);
  line2 += " ";
  line2 += volumeBar();
  line2 += " ";
  if (m < 10) line2 += "0";
  line2 += String(m);
  line2 += ":";
  if (s < 10) line2 += "0";
  line2 += String(s);
  printLineFixed(1, line2);
}

// Builds a 5-character bar string: filled segments (custom
// block char) for the portion of volume reached, spaces for
// the rest. currentVol is 0-30, so each segment covers 6 units.
String volumeBar() {
  int filled = map(currentVol, 0, 30, 0, BAR_SEGMENTS);
  if (filled > BAR_SEGMENTS) filled = BAR_SEGMENTS;
  String bar = "";
  for (int i = 0; i < BAR_SEGMENTS; i++) {
    bar += (i < filled) ? char(ICON_BAR) : ' ';
  }
  return bar;
}
