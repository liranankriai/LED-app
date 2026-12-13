/*
  ==========================================================
   Single-color LED strip controlled by Bluetooth
   Board: Seeed XIAO nRF52840
  ==========================================================
   What this program does (in plain words):
   - Makes the board show up on Bluetooth with the name "LED-Strip".
   - Listens for commands from the phone (on/off, brightness, effect).
   - Switches the strip through a MOSFET connected to pin D1.
     The pin blinks very fast (PWM) - the faster/longer it is on,
     the brighter the strip looks.
   - Push button on D2: short press = on/off, long press = next effect.
   - Standby: when the light has been off for SLEEP_AFTER_MIN minutes
     (and no phone is connected and no USB cable is plugged in), the
     board goes into deep sleep and uses almost no battery.
     Bluetooth is OFF while sleeping - press the button to wake it up.
     Waking up also turns the light on.

   Works with two phone apps:
   1. The web app "LED_App.html" that comes with this file.
   2. The free "Bluefruit Connect" app by Adafruit (iPhone / Android):
      Controller -> Control Pad:
         1 = on/off   2 = breathing   3 = blinking   4 = candle
         up/down arrows = brighter/dimmer   left = steady light

   Board package: "Seeed nRF52 Boards" (NOT the "mbed-enabled" one)
   Board:         "Seeed XIAO nRF52840"
   No extra libraries are needed.
*/

#include <bluefruit.h>

// ================= Settings you may change =================
#define LED_PIN         D1          // Pin connected to the MOSFET gate (AO3400 G)
#define BUTTON_PIN      D2          // Push button between D2 and GND
#define MAX_DUTY        255         // Brightness ceiling 0-255 (lower = longer battery life)
#define DEVICE_NAME     "LED-Strip" // Name shown on the phone
#define SLEEP_AFTER_MIN 2           // Minutes with the light off before deep sleep
// ===========================================================

BLEUart bleuart;   // "Nordic UART" - a simple text channel over Bluetooth

bool    isOn  = false;
uint8_t mode  = 1;                // 1=steady  2=breathing  3=blinking  4=candle
uint8_t level = 70;               // brightness in percent (5-100)

char     buf[40];
uint8_t  len = 0;
uint16_t step = 0;
unsigned long lastFrame = 0;
bool     needsUpdate = true;
float    candle = 1.0, candleTarget = 1.0;

// button state
bool     btnLast = HIGH;          // HIGH = not pressed
unsigned long btnPressedAt = 0;
bool     btnLongDone = false;

unsigned long lastActive = 0;     // last time something kept us awake

// ---------------------------------------------------------------
void setup() {
  pinMode(LED_PIN, OUTPUT);
  analogWrite(LED_PIN, 0);         // strip starts off
  pinMode(BUTTON_PIN, INPUT_PULLUP); // button needs no extra resistor

  // Woken from deep sleep by the button? Then turn the light on right away.
  if (readResetReason() & POWER_RESETREAS_OFF_Msk) {
    isOn = true;
  }
  // If the button is still held from the wake-up press, ignore its release.
  btnLast = digitalRead(BUTTON_PIN);
  if (btnLast == LOW) btnLongDone = true;

  Bluefruit.autoConnLed(true);     // small blue LED on the board blinks while waiting
  Bluefruit.begin();
  Bluefruit.setTxPower(4);
  Bluefruit.setName(DEVICE_NAME);
  Bluefruit.Periph.setConnectCallback(onConnect);

  bleuart.begin();
  startAdvertising();
}

void startAdvertising() {
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(bleuart);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.restartOnDisconnect(true);
  Bluefruit.Advertising.setInterval(32, 244);
  Bluefruit.Advertising.setFastTimeout(30);
  Bluefruit.Advertising.start(0);  // advertise forever
}

void onConnect(uint16_t conn_handle) {
  (void)conn_handle;
  delay(300);
  sendStatus();                    // tell the app the current state
}

// ---------------------------------------------------------------
void loop() {
  while (bleuart.available()) {
    handleByte(bleuart.read());
  }
  checkButton();
  checkSleep();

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
// Physical push button: short press = on/off, hold ~0.7s = next effect
void checkButton() {
  bool s = digitalRead(BUTTON_PIN);
  unsigned long now = millis();

  if (s != btnLast) {
    delay(15);                           // ignore contact bounce
    s = digitalRead(BUTTON_PIN);
    if (s == btnLast) return;
    btnLast = s;
    if (s == LOW) {                      // just pressed
      btnPressedAt = now;
      btnLongDone = false;
    } else if (!btnLongDone) {           // released after a short press
      isOn = !isOn;
      needsUpdate = true;
      sendStatus();
    }
  } else if (s == LOW && !btnLongDone && now - btnPressedAt > 700) {
    btnLongDone = true;                  // held long enough
    mode = mode % 4 + 1;
    isOn = true;
    needsUpdate = true;
    sendStatus();
  }
}

// ---------------------------------------------------------------
// Standby: deep sleep after the light has been off for a while.
bool usbPowered() {
  uint32_t st = 0;
  sd_power_usbregstatus_get(&st);
  return st & POWER_USBREGSTATUS_VBUSDETECT_Msk;
}

void checkSleep() {
  // Stay awake while the light is on, a phone is connected,
  // the button is pressed, or a USB cable is plugged in
  // (so you can always upload new code).
  if (isOn || Bluefruit.connected() || btnLast == LOW || usbPowered()) {
    lastActive = millis();
    return;
  }
  if (millis() - lastActive > SLEEP_AFTER_MIN * 60000UL) {
    analogWrite(LED_PIN, 0);
    digitalWrite(LED_PIN, LOW);
    delay(50);
    // Sleep until the button pulls D2 to GND. The board restarts on wake-up.
    systemOff(BUTTON_PIN, LOW);
  }
}

// ---------------------------------------------------------------
// fraction: 0..1 of the chosen brightness. Squared so the dimming
// looks even to the eye.
uint8_t duty(float fraction) {
  float p = (level / 100.0) * fraction;
  return (uint8_t)(p * p * MAX_DUTY + 0.5);
}

void render() {
  if (!isOn) { analogWrite(LED_PIN, 0); return; }

  switch (mode) {
    case 2: {  // breathing - slow fade in and out
      float k = (sin(step * 0.05) + 1.0) / 2.0;           // 0..1
      analogWrite(LED_PIN, duty(0.08 + 0.92 * k));
      break;
    }
    case 3: {  // blinking - half a second on, half off
      analogWrite(LED_PIN, ((step / 17) % 2) ? duty(1.0) : 0);
      break;
    }
    case 4: {  // candle - random gentle flicker
      if (step % 3 == 0) candleTarget = random(55, 101) / 100.0;
      candle += (candleTarget - candle) * 0.35;
      analogWrite(LED_PIN, duty(candle));
      break;
    }
    default:   // steady light
      analogWrite(LED_PIN, duty(1.0));
  }
}

// ---------------------------------------------------------------
// Collect incoming bytes into a command
void handleByte(int c) {
  if (c < 0) return;
  if (len == 0 && (c == '\n' || c == '\r' || c == ' ')) return;

  if (len < sizeof(buf) - 1) {
    buf[len++] = (char)c;
    buf[len] = 0;
  } else {
    len = 0;                       // too long - throw away
    return;
  }

  if (buf[0] == '!') {             // packet from the Bluefruit Connect app
    if (len < 2) return;
    uint8_t need;
    if (buf[1] == 'B')      need = 5;   // ! B num state checksum
    else if (buf[1] == 'C') need = 6;   // color picker - any color = turn on
    else { len = 0; return; }           // other packet types are ignored
    if (len == need) {
      if (checksumOk(need)) handlePacket();
      len = 0;
    }
  } else if (c == '\n' || c == ';') {  // text command from the web app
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
  if (buf[1] == 'C') {
    isOn = true;
  } else {
    uint8_t button = buf[2] - '0';
    bool pressed = buf[3] == '1';
    if (!pressed) return;
    switch (button) {
      case 1: isOn = !isOn; break;
      case 2: mode = 2; isOn = true; break;
      case 3: mode = 3; isOn = true; break;
      case 4: mode = 4; isOn = true; break;
      case 5: level = (level >= 90) ? 100 : level + 10; break; // up arrow
      case 6: level = (level <= 15) ? 5   : level - 10; break; // down arrow
      case 7: mode = 1; isOn = true; break;                    // left arrow
      case 8: mode = mode % 4 + 1; isOn = true; break;         // right arrow
    }
  }
  needsUpdate = true;
  sendStatus();
}

// Text commands:  ON | OFF | L 5-100 | M 1-4 | ?
void handleText(char *cmd) {
  int a;
  if (strcmp(cmd, "ON") == 0)       isOn = true;
  else if (strcmp(cmd, "OFF") == 0) isOn = false;
  else if (sscanf(cmd, "L %d", &a) == 1) level = constrain(a, 5, 100);
  else if (sscanf(cmd, "M %d", &a) == 1) { mode = constrain(a, 1, 4); isOn = true; }
  else if (strcmp(cmd, "?") != 0) return;  // unknown command - ignore
  needsUpdate = true;
  sendStatus();
}

// Send the current state back to the phone:  S on mode level
void sendStatus() {
  if (!Bluefruit.connected()) return;    // no phone connected - nothing to tell
  char out[24];
  int n = snprintf(out, sizeof(out), "S %d %d %d\n", isOn ? 1 : 0, mode, level);
  bleuart.write((uint8_t *)out, n);
}
