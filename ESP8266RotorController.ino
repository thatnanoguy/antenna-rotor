#define BLYNK_TEMPLATE_ID   "TMPL6JwBzJ0ZU"
#define BLYNK_TEMPLATE_NAME "Antenna rotor"
#define BLYNK_AUTH_TOKEN    "wKl32_-qicf9OgNBclc0tbQxyVLFM6RM"

#include <ESP8266WiFi.h>
#include <BlynkSimpleEsp8266.h>
#include <Wire.h>
#include <MPU6050_light.h>
#include <EEPROM.h>

const char ssid[] = "Pixel_9660";
const char pass[] = "pppoopoo";

const float LIMIT_LOW  = 0.0;
const float LIMIT_HIGH = 359.9;
const int   CW_SIGN    = 1;   // 1 if clockwise INCREASES the angle; set to -1 if it decreases

const int RUN = 12, LEFT = 13, RIGHT = 14;   // relays, active low
const unsigned long COAST_MS = 500;          // keep measuring this long after stop

float angle = 0;          // saved heading, 0-360
float scale = 1.0;        // tune: real_turn / reported_turn
bool  measuring = false;
int   dir = 0;            // -1 CCW, 0 stopped, 1 CW
unsigned long lastUs, stopTime, runStart, lastSend;
float biasSum = 0; int biasN = 0;

MPU6050 mpu(Wire);

float savedAngle = -1000;   // what's currently stored in flash

void saveAngle() {
  float a = constrain(angle, LIMIT_LOW, LIMIT_HIGH);
  if (fabs(a - savedAngle) < 0.05) return;   // skip if unchanged, saves flash wear
  EEPROM.put(0, a);
  EEPROM.commit();
  savedAngle = a;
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

void move(int d) {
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
  if (d == 0) stopTime = millis();
}

BLYNK_WRITE(V1) { move(param.asInt() ? -1 : 0); }
BLYNK_WRITE(V2) { move(param.asInt() ?  1 : 0); }
BLYNK_WRITE(V3) { if (param.asInt()) move(0); }
BLYNK_WRITE(V5) {
  if (measuring) return;
  angle = constrain(param.asFloat(), LIMIT_LOW, LIMIT_HIGH);
  saveAngle();                     // <-- add
}
BLYNK_WRITE(V7) {
  if (param.asInt()) move(-CW_SIGN);   // drive in the direction that DECREASES the angle
}

void setup() {
  Serial.begin(115200);
  EEPROM.begin(16);
  EEPROM.get(0, angle);
  if (isnan(angle) || angle < LIMIT_LOW || angle > LIMIT_HIGH) angle = 0;   // blank or garbage flash
  savedAngle = angle;
  Serial.print("Restored angle: "); Serial.println(angle);
  for (int p : {RUN, LEFT, RIGHT}) { digitalWrite(p, HIGH); pinMode(p, OUTPUT); }
  Blynk.begin(BLYNK_AUTH_TOKEN, ssid, pass);
  Wire.begin(4, 5);
  Serial.print("MPU status: "); Serial.println(mpu.begin());   // 0 = OK
  delay(2000);
  mpu.calcOffsets(true, false);                  // gyro only, keep it still
  lastUs = micros();
  stopTime = millis();
  Blynk.virtualWrite(V6, angle);
}

void loop() {
  Blynk.run();
  track();
  if (dir != 0 && measuring) {
    int angleDir = dir * CW_SIGN;
    if ((angleDir > 0 && angle >= LIMIT_HIGH) ||
        (angleDir < 0 && angle <= LIMIT_LOW)) {
      move(0);
      Blynk.virtualWrite(V6, constrain(angle, LIMIT_LOW, LIMIT_HIGH));
    }
  }
  // Finished: stopped and coast window over -> freeze and send final value
if (measuring && dir == 0 && millis() - stopTime > COAST_MS) {
  measuring = false;
  Blynk.virtualWrite(V6, angle);
  saveAngle();                     // <-- add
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
  if (measuring && millis() - lastSend >= 100) {
    lastSend = millis();
    Blynk.virtualWrite(V6, angle);
  }

  // Safety
  if (dir != 0 && (!Blynk.connected() || millis() - runStart > 90000)) move(0);
}
