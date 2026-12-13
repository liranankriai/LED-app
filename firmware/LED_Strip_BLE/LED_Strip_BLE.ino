/*
  ==========================================================
   Single-color LED strip controlled by Bluetooth
   Board: Seeed XIAO nRF52840
  ==========================================================
   What this program does (in plain words):
   - Shows up on Bluetooth with the name "LED-Strip".
   - Listens for commands from the phone (on/off, brightness, effect).
   - Switches the strip through a MOSFET (AO3400) on pin D1.
   - Push button on D2: short press = on/off, long press = next effect.
   - Measures the battery and sends the percentage to the app
     (3.3V = 0%, 4.2V and above = 100%, straight line in between).
   - Over-discharge protection: if the battery drops below 3.3V the
     light turns off and cannot be turned on again until the battery
     is charged (back above 3.5V). Pressing the button then only
     blinks the small red light on the board 3 times.
   - Standby: after SLEEP_AFTER_SEC seconds with the light off (no phone
     connected, no USB cable) the board goes into deep sleep with ALL
     its small lights off. Press the button to wake it - the light
     turns on. With a low battery it sleeps again after 15 seconds.

   Works with the web app (index.html) and with the free
   "Bluefruit Connect" app (Controller -> Control Pad):
      1 = on/off   2 = breathing   3 = blinking   4 = candle
      up/down = brighter/dimmer   left = steady light   right = next effect

   Board package: "Seeed nRF52 Boards" (NOT the "mbed-enabled" one)
   Board:         "Seeed XIAO nRF52840"
   No extra libraries are needed.
*/

#include <bluefruit.h>

// ================= Settings you may change =================
#define LED_PIN         D1          // MOSFET gate (AO3400 G)
#define BUTTON_PIN      D2          // Push button between D2 and GND
#define MAX_DUTY        255         // Brightness ceiling 0-255
#define DEVICE_NAME     "LED-Strip" // Name shown on the phone
#define SLEEP_AFTER_SEC 30          // Seconds with the light off before deep sleep

#define BATT_EMPTY_V    3.30        // 0%  - and the over-discharge cut-off
#define BATT_FULL_V     4.20        // 100%
#define BATT_RESUME_V   3.50        // after a cut-off, usable again from this voltage
#define VBAT_CAL        1.000       // fine-tune: multimeter reading / app reading
// ===========================================================

// The board's small lights are wired "active low": LOW = on, HIGH = off.
// (We don't use the board package's LED_STATE_ON - on this board it is reversed.)
#define BOARD_LED_ON    LOW
#define BOARD_LED_OFF   HIGH
#define LOCK_MAGIC      0xB7        // remembers "battery empty" through deep sleep

BLEUart bleuart;   // "Nordic UART" - a simple text channel over Bluetooth

bool    isOn  = false;
uint8_t mode  = 1;                // 1=steady  2=breathing  3=blinking  4=candle
uint8_t level = 70;               // brightness in percent (5-100)

bool    lowLock = false;          // true = battery too low, light locked off
float   vbat = 4.0;               // battery voltage (smoothed)
uint8_t lowCount = 0;
unsigned long lastBattRead = 0, lastStatus = 0;

char     buf[40];
uint8_t  len = 0;
uint16_t step = 0;
unsigned long lastFrame = 0;
bool     needsUpdate = true;
float    candle = 1.0, candleTarget = 1.0;

bool     btnLast = HIGH;          // HIGH = not pressed
unsigned long btnPressedAt = 0;
bool     btnLongDone = false;
unsigned long lastActive = 0;

// ---------------------------------------------------------------
void setup() {
  pinMode(LED_PIN, OUTPUT);
  analogWrite(LED_PIN, 0);                 // strip starts off
  pinMode(BUTTON_PIN, INPUT_PULLUP);       // button needs no extra resistor

  // Did we go to sleep with an empty battery? (kept in a special register)
  lowLock = (NRF_POWER->GPREGRET2 == LOCK_MAGIC);
  NRF_POWER->GPREGRET2 = 0;
  bool wokeByButton = readResetReason() & POWER_RESETREAS_OFF_Msk;

  // Battery measuring circuit: VBAT_ENABLE must stay LOW (Seeed's advice)
  pinMode(VBAT_ENABLE, OUTPUT);
  digitalWrite(VBAT_ENABLE, LOW);
  delay(10);
  vbat = readBatteryRaw();
  if (vbat < BATT_EMPTY_V) lowLock = true;
  if (lowLock && vbat >= BATT_RESUME_V) lowLock = false;

  btnLast = digitalRead(BUTTON_PIN);
  if (btnLast == LOW) btnLongDone = true;  // ignore release of the wake-up press

  Bluefruit.autoConnLed(false);            // we drive the board's lights ourselves
  boardLightsOff();
  Bluefruit.begin();
  Bluefruit.setTxPower(4);
  Bluefruit.setName(DEVICE_NAME);
  Bluefruit.Periph.setConnectCallback(onConnect);
  bleuart.begin();
  startAdvertising();

  if (wokeByButton) tryTurnOn();           // woken by the button: light on (if battery OK)
  lastActive = millis();
}

void startAdvertising() {
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(bleuart);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.restartOnDisconnect(true);
  Bluefruit.Advertising.setInterval(32, 244);
  Bluefruit.Advertising.setFastTimeout(30);
  Bluefruit.Advertising.start(0);
}

void onConnect(uint16_t conn_handle) {
  (void)conn_handle;
  delay(300);
  sendStatus();
}

// ---------------------------------------------------------------
void loop() {
  while (bleuart.available()) handleByte(bleuart.read());
  checkButton();
  checkBattery();
  checkSleep();
  blueBlink();

  unsigned long now = millis();
  bool animated = isOn && mode != 1;
  if (needsUpdate || (animated && now - lastFrame >= 30)) {
    lastFrame = now;
    step++;
    render();
    needsUpdate = false;
  }
  delay(5);
}

// ---------------------------------------------------------------
// Turning on goes through here, so an empty battery can block it.
bool tryTurnOn() {
  if (lowLock) {
    blinkRed(3);
    isOn = false;
    needsUpdate = true;
    sendStatus();
    return false;
  }
  isOn = true;
  needsUpdate = true;
  return true;
}

void blinkRed(int times) {
  pinMode(LED_RED, OUTPUT);
  for (int i = 0; i < times; i++) {
    digitalWrite(LED_RED, BOARD_LED_ON);  delay(150);
    digitalWrite(LED_RED, BOARD_LED_OFF); delay(150);
  }
}

void boardLightsOff() {
  pinMode(LED_RED, OUTPUT);   digitalWrite(LED_RED,   BOARD_LED_OFF);
  pinMode(LED_GREEN, OUTPUT); digitalWrite(LED_GREEN, BOARD_LED_OFF);
  pinMode(LED_BLUE, OUTPUT);  digitalWrite(LED_BLUE,  BOARD_LED_OFF);
}

// Small blue flash every 2 seconds while awake and waiting for a phone.
// Off when a phone is connected, and off in deep sleep.
void blueBlink() {
  bool on = !Bluefruit.connected() && (millis() % 2000) < 40;
  digitalWrite(LED_BLUE, on ? BOARD_LED_ON : BOARD_LED_OFF);
}

// ---------------------------------------------------------------
// Battery
float readBatteryRaw() {
  analogReference(AR_INTERNAL_2_4);        // 2.4V measuring range
  analogReadResolution(12);                // 0..4095
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += analogRead(PIN_VBAT);
  float pinV = (sum / 16.0) * 2.4 / 4096.0;
  return pinV * (1510.0 / 510.0) * VBAT_CAL; // board divider: 1M + 510k
}

uint8_t batteryPercent() {
  float p = (vbat - BATT_EMPTY_V) / (BATT_FULL_V - BATT_EMPTY_V) * 100.0;
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  return (uint8_t)(p + 0.5);
}

void checkBattery() {
  unsigned long now = millis();
  if (now - lastBattRead >= 5000) {        // every 5 seconds
    lastBattRead = now;
    vbat = vbat * 0.7 + readBatteryRaw() * 0.3;

    // 3 low readings in a row (15 s) - so a short dip under load doesn't count
    if (vbat < BATT_EMPTY_V) lowCount++; else lowCount = 0;
    if (!lowLock && lowCount >= 3) {
      lowLock = true;
      isOn = false;
      needsUpdate = true;
      sendStatus();
    }
    if (lowLock && vbat >= BATT_RESUME_V) { // charged enough again
      lowLock = false;
      sendStatus();
    }
  }
  if (now - lastStatus >= 10000) sendStatus(); // keep the app's battery % fresh
}

bool usbPowered() {
  uint32_t st = 0;
  sd_power_usbregstatus_get(&st);
  return st & POWER_USBREGSTATUS_VBUSDETECT_Msk;
}

// ---------------------------------------------------------------
// Standby: deep sleep with every light off
void checkSleep() {
  bool usb = usbPowered();
  bool busy = !lowLock && (isOn || Bluefruit.connected());
  if (usb || btnLast == LOW || busy) {     // USB plugged in = always awake (uploads, charging)
    lastActive = millis();
    return;
  }
  unsigned long limit = lowLock ? 15000UL : SLEEP_AFTER_SEC * 1000UL;
  if (millis() - lastActive > limit) goToSleep();
}

void goToSleep() {
  analogWrite(LED_PIN, 0);
  digitalWrite(LED_PIN, LOW);
  boardLightsOff();
  sd_power_gpregret_clr(1, 0xFF);          // remember an empty battery through sleep
  if (lowLock) sd_power_gpregret_set(1, LOCK_MAGIC);
  delay(50);
  systemOff(BUTTON_PIN, LOW);              // wakes (restarts) when the button is pressed
}

// ---------------------------------------------------------------
// Physical push button: short press = on/off, hold ~0.7s = next effect
void checkButton() {
  bool s = digitalRead(BUTTON_PIN);
  unsigned long now = millis();

  if (s != btnLast) {
    delay(15);                             // ignore contact bounce
    s = digitalRead(BUTTON_PIN);
    if (s == btnLast) return;
    btnLast = s;
    if (s == LOW) {
      btnPressedAt = now;
      btnLongDone = false;
    } else if (!btnLongDone) {             // short press
      if (isOn) { isOn = false; needsUpdate = true; sendStatus(); }
      else if (tryTurnOn()) sendStatus();
    }
  } else if (s == LOW && !btnLongDone && now - btnPressedAt > 700) {
    btnLongDone = true;                    // long press
    if (tryTurnOn()) { mode = mode % 4 + 1; sendStatus(); }
  }
}

// ---------------------------------------------------------------
// fraction: 0..1 of the chosen brightness, squared so dimming looks even
uint8_t duty(float fraction) {
  float p = (level / 100.0) * fraction;
  return (uint8_t)(p * p * MAX_DUTY + 0.5);
}

void render() {
  if (!isOn) { analogWrite(LED_PIN, 0); return; }
  switch (mode) {
    case 2: {  // breathing
      float k = (sin(step * 0.05) + 1.0) / 2.0;
      analogWrite(LED_PIN, duty(0.08 + 0.92 * k));
      break;
    }
    case 3:    // blinking
      analogWrite(LED_PIN, ((step / 17) % 2) ? duty(1.0) : 0);
      break;
    case 4: {  // candle
      if (step % 3 == 0) candleTarget = random(55, 101) / 100.0;
      candle += (candleTarget - candle) * 0.35;
      analogWrite(LED_PIN, duty(candle));
      break;
    }
    default:   // steady
      analogWrite(LED_PIN, duty(1.0));
  }
}

// ---------------------------------------------------------------
// Commands from the phone
void handleByte(int c) {
  if (c < 0) return;
  if (len == 0 && (c == '\n' || c == '\r' || c == ' ')) return;
  if (len < sizeof(buf) - 1) { buf[len++] = (char)c; buf[len] = 0; }
  else { len = 0; return; }

  if (buf[0] == '!') {                     // Bluefruit Connect packet
    if (len < 2) return;
    uint8_t need;
    if (buf[1] == 'B')      need = 5;
    else if (buf[1] == 'C') need = 6;
    else { len = 0; return; }
    if (len == need) { if (checksumOk(need)) handlePacket(); len = 0; }
  } else if (c == '\n' || c == ';') {      // text command from the web app
    buf[len - 1] = 0;
    handleText(buf);
    len = 0;
  }
}

bool checksumOk(uint8_t n) {
  uint8_t sum = 0;
  for (uint8_t i = 0; i < n - 1; i++) sum += (uint8_t)buf[i];
  return (uint8_t)(~sum) == (uint8_t)buf[n - 1];
}

void handlePacket() {
  if (buf[1] == 'C') { tryTurnOn(); }
  else {
    uint8_t button = buf[2] - '0';
    if (buf[3] != '1') return;             // only react to "pressed"
    switch (button) {
      case 1: if (isOn) isOn = false; else tryTurnOn(); break;
      case 2: case 3: case 4: if (tryTurnOn()) mode = button; break;
      case 5: level = (level >= 90) ? 100 : level + 10; break;
      case 6: level = (level <= 15) ? 5   : level - 10; break;
      case 7: if (tryTurnOn()) mode = 1; break;
      case 8: if (tryTurnOn()) mode = mode % 4 + 1; break;
    }
  }
  needsUpdate = true;
  sendStatus();
}

// Text commands:  ON | OFF | L 5-100 | M 1-4 | ?
void handleText(char *cmd) {
  int a;
  if (strcmp(cmd, "ON") == 0)       tryTurnOn();
  else if (strcmp(cmd, "OFF") == 0) isOn = false;
  else if (sscanf(cmd, "L %d", &a) == 1) level = constrain(a, 5, 100);
  else if (sscanf(cmd, "M %d", &a) == 1) { if (tryTurnOn()) mode = constrain(a, 1, 4); }
  else if (strcmp(cmd, "?") != 0) return;
  needsUpdate = true;
  sendStatus();
}

// Status to the phone:  S on mode level battery% millivolts lowLock usb
void sendStatus() {
  lastStatus = millis();
  if (!Bluefruit.connected()) return;
  char out[40];
  int n = snprintf(out, sizeof(out), "S %d %d %d %d %d %d %d\n",
                   isOn ? 1 : 0, mode, level, batteryPercent(),
                   (int)(vbat * 1000), lowLock ? 1 : 0, usbPowered() ? 1 : 0);
  bleuart.write((uint8_t *)out, n);
}
