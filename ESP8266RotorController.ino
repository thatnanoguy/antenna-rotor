// Antenna rotor controller: talks to your own server over a WebSocket.
// Needs the "WebSockets" library by Markus Sattler (Links2004) from the Library Manager,
// plus MPU6050_light. The Blynk library is no longer used.

#include <ESP8266WiFi.h>
#include <WebSocketsClient.h>
#include <Wire.h>
#include <MPU6050_light.h>
#include <EEPROM.h>

// ---- Fill these in ----
const char WIFI_SSID[]   = "Umniah-evo-Home-9767";
const char WIFI_PASS[]   = "QH5BTH3MB25";
const char SERVER_HOST[] = "apoapsis.duckdns.org";   // or the Droplet's IP address
const uint16_t SERVER_PORT = 80;
const char ESP_KEY[]     = "pickakey";          // must match ESP_KEY on the server
// -----------------------

const float LIMIT_LOW  = 0.0;
const float LIMIT_HIGH = 359.9;
const int   CW_SIGN    = 1;   // 1 if clockwise INCREASES the angle; -1 if it decreases

const int RUN = 12, LEFT = 13, RIGHT = 14;   // relays, active low
const unsigned long COAST_MS        = 500;     // keep measuring this long after stop
const unsigned long HOLD_TIMEOUT_MS = 500;     // stop if no "hold" message arrives for this long
const unsigned long MAX_RUN_MS      = 90000;   // absolute limit for any single move
const unsigned long SEND_MS         = 50;      // angle updates while moving (20 per second)

enum { MODE_NONE = 0, MODE_HOLD = 1, MODE_AUTO = 2 };

float angle = 0;          // saved heading, 0-360
float scale = 1.0;        // tune: real_turn / reported_turn
bool  measuring = false;
int   dir = 0;            // -1 CCW, 0 stopped, 1 CW
int   runMode = MODE_NONE;
unsigned long lastUs, stopTime, runStart, lastSend, holdUntil;
float biasSum = 0; int biasN = 0;

MPU6050 mpu(Wire);
WebSocketsClient ws;
String wsPath;

float savedAngle = -1000;   // what's currently stored in flash

void saveAngle() {
  float a = constrain(angle, LIMIT_LOW, LIMIT_HIGH);
  if (fabs(a - savedAngle) < 0.05) return;   // skip if unchanged, saves flash wear
  EEPROM.put(0, a);
  EEPROM.commit();
  savedAngle = a;
}

void sendAngle() {
  if (!ws.isConnected()) return;
  String s = "a:";
  s += String(constrain(angle, LIMIT_LOW, LIMIT_HIGH), 1);
  ws.sendTXT(s);
}

// Reads the gyro and integrates ONLY while measuring
void track() {
  mpu.update();
  unsigned long now = micros();
  float dt = (now - lastUs) * 1e-6f;
  lastUs = now;
  if (!measuring) return;
  angle -= mpu.getGyroZ() * dt * scale;
}

void move(int d, int mode = MODE_NONE) {
  if (d != 0) {
    int angleDir = d * CW_SIGN;   // +1 means this move increases the angle
    if (angleDir > 0 && angle >= LIMIT_HIGH) return;
    if (angleDir < 0 && angle <= LIMIT_LOW)  return;
  }

  if (d != 0 && !measuring) {        // start measuring BEFORE the relays switch
    measuring = true;
    lastUs = micros();
    biasSum = 0; biasN = 0;
  }
  digitalWrite(RUN, HIGH);
  if (d != 0 && dir != 0 && d != dir) {          // pause before reversing,
    unsigned long t = millis();                  // but keep tracking the coast
    while (millis() - t < 300) { track(); yield(); }
  }
  digitalWrite(LEFT,  d != -1);
  digitalWrite(RIGHT, d != 1);
  if (d != 0) { digitalWrite(RUN, LOW); runStart = millis(); }
  dir = d;
  runMode = (d != 0) ? mode : MODE_NONE;
  if (d == 0) stopTime = millis();
}

// "hold" messages arrive every ~150 ms while a button is held down.
void holdCmd(int d) {
  holdUntil = millis() + HOLD_TIMEOUT_MS;
  if (dir != d) move(d, MODE_HOLD);
  else if (dir != 0) runMode = MODE_HOLD;
}

void handleCommand(const String& c) {
  if      (c == "hold:cw")  holdCmd(1);
  else if (c == "hold:ccw") holdCmd(-1);
  else if (c == "stop")     { if (dir != 0) move(0); }
  else if (c == "home")     move(-CW_SIGN, MODE_AUTO);   // drive toward 0 until the limit stops it
  else if (c.startsWith("set:") && !measuring) {
    angle = constrain(c.substring(4).toFloat(), LIMIT_LOW, LIMIT_HIGH);
    saveAngle();
    sendAngle();
  }
}

void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      Serial.println("Server connected");
      sendAngle();
      break;
    case WStype_DISCONNECTED:
      Serial.println("Server disconnected");
      break;
    case WStype_TEXT: {
      String c;
      c.reserve(length);
      for (size_t i = 0; i < length; i++) c += (char)payload[i];
      c.trim();
      handleCommand(c);
      break;
    }
    default:
      break;
  }
}

void setup() {
  Serial.begin(115200);
  EEPROM.begin(16);
  EEPROM.get(0, angle);
  if (isnan(angle) || angle < LIMIT_LOW || angle > LIMIT_HIGH) angle = 0;   // blank or garbage flash
  savedAngle = angle;
  Serial.print("Restored angle: "); Serial.println(angle);

  for (int p : {RUN, LEFT, RIGHT}) { digitalWrite(p, HIGH); pinMode(p, OUTPUT); }

  Wire.begin(4, 5);
  Wire.setClock(400000);
  Serial.print("MPU status: "); Serial.println(mpu.begin());   // 0 = OK
  delay(2000);
  mpu.calcOffsets(true, false);                  // gyro only, keep it still
  lastUs = micros();
  stopTime = millis();

  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);            // lower latency
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Wi-Fi");
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 30000) { delay(250); Serial.print("."); }
  Serial.println(WiFi.status() == WL_CONNECTED ? " OK" : " not connected yet, will keep trying");

  wsPath = String("/?key=") + ESP_KEY;
  ws.begin(SERVER_HOST, SERVER_PORT, wsPath.c_str());
  ws.onEvent(onWsEvent);
  ws.setReconnectInterval(2000);
  ws.enableHeartbeat(15000, 3000, 2);            // ping the server; reconnect if it goes silent
}

void loop() {
  ws.loop();
  track();

  // Limit stop: only while actively driving toward the limit
  if (dir != 0 && measuring) {
    int angleDir = dir * CW_SIGN;
    if ((angleDir > 0 && angle >= LIMIT_HIGH) ||
        (angleDir < 0 && angle <= LIMIT_LOW)) {
      move(0);
      sendAngle();
    }
  }

  // Finished: stopped and coast window over -> freeze and send final value
  if (measuring && dir == 0 && millis() - stopTime > COAST_MS) {
    measuring = false;
    sendAngle();
    saveAngle();
  }

  // Idle: angle is frozen. Just refine gyro bias in the background.
  if (!measuring && millis() - stopTime > 2000) {
    float rate = mpu.getGyroZ();
    if (fabs(rate) > 1.0) { biasSum = 0; biasN = 0; }
    else { biasSum += rate; biasN++; }
    if (biasN >= 300) {
      mpu.setGyroOffsets(mpu.getGyroXoffset(),
                         mpu.getGyroYoffset(),
                         mpu.getGyroZoffset() + biasSum / biasN);
      biasSum = 0; biasN = 0;
    }
  }

  // Live updates only while measuring
  if (measuring && millis() - lastSend >= SEND_MS) {
    lastSend = millis();
    sendAngle();
  }

  // Safety: stop if the server link drops, a held button stops reporting, or a move runs too long
  if (dir != 0) {
    bool lostLink  = !ws.isConnected();
    bool holdLapse = (runMode == MODE_HOLD) && ((long)(millis() - holdUntil) > 0);
    bool tooLong   = millis() - runStart > MAX_RUN_MS;
    if (lostLink || holdLapse || tooLong) move(0);
  }
}
