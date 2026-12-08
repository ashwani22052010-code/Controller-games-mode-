/*
  Tilt Arcade — Gesture Glove  (version 7: GAME mode = v4 jaisa makkhan + mouse, controller, Studio)
  Board  : ESP32-C3 SuperMini  (Arduino IDE: "ESP32C3 Dev Module", USB CDC On Boot = Enabled)
  Library: "ESP32-BLE-Gamepad" (lemmingDev) + "NimBLE-Arduino" (h2zero) — Library Manager se

  Kya karta hai:
   - MPU6050 se haath ka POORA 3D angle (quaternion, Madgwick filter) 100 baar per second
   - Tez swing pakadta hai (Button 1)
   - Angootha + ungli touch = Button 2/3/4
   - Pair wala sensor (TiltFoot v2) se lagataar pair ki position leta hai (ESP-NOW)
   - Sab kuch "Tilt Glove 2" naam ke Bluetooth gamepad ki tarah tablet/phone ko bhejta hai

  Gamepad output (game isko khud samajhta hai):
   X, Y, Z axis = haath ka 3D angle (quaternion x, y, z; w hamesha positive)
   RZ axis      = pair ka 2D jhukav (TiltFoot 3): do number baari-baari se — minus wala hissa = pehla, plus wala = doosra; 0 = pair sensor band
   Button1 = swing   Button2/3/4 = angootha + pehli / beech wali / teesri ungli

  BOOT button: 1 second dabao = gyro dobara calibrate (haath shaant rakho) · 4 second dabaye rakho = mode badlo

  ===== 2 MODE =====
  Angootha se PEHLI + BEECH wali dono ungli ek saath 2 sec chhuo = mode turant badlo (restart nahi, Bluetooth juda rehta hai)
   GAME mode  : gamepad (upar wala sab)       LED: lagatar jalti
   MOUSE mode : poore phone / tablet pe cursor   LED: jalti + har 2 sec chhota blink
   CONTROLLER : bahar ke games (Asphalt, GTA, Minecraft...) — hatheli seedhi = steering seedha, kalai jhukao = joystick,
                pehli = A, beech = B, swing = C, teesri 1 tap = X, teesri 1.5 sec = "yahi mera seedha" (save),
                teesri 2 tap (doosra pakde raho) = CLUTCH: steering wahin ruka, haath aaram se lao, chhodo = wahin se aage
                LED: jalti + har 2 sec do chhote blink (clutch ke time tez blink)
   Gesture se mode ka chakkar: GAME -> MOUSE -> CONTROLLER -> GAME
   Dono ek hi device "Tilt Glove 2" hai — sirf EK BAAR pair karo, phir band-chalu karne pe khud judta hai.
       haath ghumao        = cursor chalao
       angootha + pehli    = click  (pakde raho + haath ghumao = drag / kheencho)
       angootha + beech    = chhota touch: BACK  ·  pakde raho + haath upar/neeche = scroll (left/right = side scroll)
       angootha + teesri   = 1 tap: HOME  ·  2 tap: play/pause  ·  3 tap: cursor speed (dheema / normal / tez)
                             3 sec pakde raho = mouse dobara set karo (LED batata hai)
       HAWA MEIN SHAPE: teesri ungli ek tap, phir turant dobara pakdo aur haath se shape banao, chhodo:
         left = Back · right = agla · upar = volume+ · neeche = volume- · gol (clockwise) = Home · gol (ulta) = Search
       DO BAAR GLOVE THAPTHAPAO (table pe) = play/pause
       VOLUME KNOB: beech wali pakdo aur kalai ghumao
       (sab kaam game ke "Glove Studio" page se badal sakte ho)
  Version 5+ pehli baar: tablet ki Bluetooth settings mein purane "Tilt Glove 2" aur "Tilt Mouse" dono ko FORGET karo,
  phir "Tilt Glove 2" ko ek baar pair karo.
*/
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_system.h>
#include <Preferences.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#if __has_include(<NimBLELocalValueAttribute.h>)
  #define NIMBLE_V2 1          // NimBLE-Arduino 2.x (naya) — warna 1.x
#endif

// ---------- pins (ESP32-C3 SuperMini) ----------
#define PIN_SDA     5
#define PIN_SCL     6
#define PIN_INDEX   3    // pehli ungli ka contact
#define PIN_MIDDLE  4    // beech wali ungli
#define PIN_RING    7    // teesri ungli
#define PIN_BOOT    9    // board ka BOOT button
#define PIN_LED     8    // board ki LED (LOW = on)

// ---------- settings ----------
const float SWING_START = 380.0;   // deg/s: isse tez ghuma to swing
const uint8_t FOOT_MAGIC_V1 = 0xF7, FOOT_MAGIC_V2 = 0xF8, FOOT_MAGIC_V3 = 0xF9;
const uint8_t WIFI_CH = 1;         // TiltFoot mein bhi yahi channel


uint8_t MPU_ADDR = 0x68;
int sdaPin = PIN_SDA, sclPin = PIN_SCL;
float q0 = 1, q1 = 0, q2 = 0, q3 = 0;          // haath ka orientation (sensor -> zameen)
float gBias[3] = {0, 0, 0};
unsigned long lastUs = 0, lastSend = 0, swingUntil = 0, swingCool = 0, bootAt = 0, stillSince = 0;
bool mpuOk = false;
volatile float footA = 0, footB = 0; volatile unsigned long footAt = 0;
float lastRate = 0;

Preferences prefs;
uint8_t MODE = 0;                // 0 = game, 1 = mouse
float gLast[3] = {0, 0, 0};      // gyro (deg/s), mouse ke liye

// ungliyon ka debounce (contact thoda hilta hai) — ye upar hi rehna chahiye (Arduino IDE functions se pehle type maangta hai)
struct Finger { uint8_t pin; bool st; bool raw; unsigned long chg; unsigned long down; };
Finger fI = {PIN_INDEX, false, false, 0, 0}, fM = {PIN_MIDDLE, false, false, 0, 0}, fR = {PIN_RING, false, false, 0, 0};

// ---------- MPU6050 ----------
bool probe(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
bool findMpu() {             // taar ulte (SDA/SCL) ya address alag ho, tab bhi dhoondh lega
  const int pins[2][2] = {{PIN_SDA, PIN_SCL}, {PIN_SCL, PIN_SDA}};
  const uint8_t addrs[2] = {0x68, 0x69};
  for (int i = 0; i < 2; i++) {
    Wire.end(); Wire.begin(pins[i][0], pins[i][1]); Wire.setClock(400000);
    for (int k = 0; k < 2; k++) if (probe(addrs[k])) { MPU_ADDR = addrs[k]; sdaPin = pins[i][0]; sclPin = pins[i][1]; return true; }
  }
  return false;
}
void mpuWrite(uint8_t reg, uint8_t val) { Wire.beginTransmission(MPU_ADDR); Wire.write(reg); Wire.write(val); Wire.endTransmission(); }
int16_t rd16() { uint8_t h = Wire.read(), l = Wire.read(); return (int16_t)((h << 8) | l); }
bool mpuRead(float &ax, float &ay, float &az, float &gx, float &gy, float &gz) {
  Wire.beginTransmission(MPU_ADDR); Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(MPU_ADDR, (uint8_t)14) != 14) return false;
  int16_t rax = rd16(), ray = rd16(), raz = rd16(); rd16();
  int16_t rgx = rd16(), rgy = rd16(), rgz = rd16();
  ax = rax / 4096.0; ay = ray / 4096.0; az = raz / 4096.0;                                  // ±8 g
  gx = rgx / 16.4 - gBias[0]; gy = rgy / 16.4 - gBias[1]; gz = rgz / 16.4 - gBias[2];     // ±2000 deg/s
  return true;
}
void mpuInit() {
  mpuWrite(0x6B, 0x01); mpuWrite(0x1A, 0x02);   // wake; low-pass ~94 Hz (tez swing bhi pakde)
  mpuWrite(0x1B, 0x18); mpuWrite(0x1C, 0x10);   // gyro ±2000 dps, accel ±8 g
  delay(100);
}
void calibrateGyro() {       // haath bilkul shaant rakho (1.5 sec)
  float s[3] = {0, 0, 0}, ax, ay, az, gx, gy, gz; int n = 0;
  gBias[0] = gBias[1] = gBias[2] = 0;
  for (int i = 0; i < 300; i++) {
    if (mpuRead(ax, ay, az, gx, gy, gz)) { s[0] += gx; s[1] += gy; s[2] += gz; n++; }
    digitalWrite(PIN_LED, (i / 15) % 2); delay(5);
  }
  if (n) for (int k = 0; k < 3; k++) gBias[k] = s[k] / n;
  // shuruaati orientation seedha gravity se
  if (mpuRead(ax, ay, az, gx, gy, gz)) {
    float roll = atan2(ay, az), pitch = atan2(-ax, sqrt(ay * ay + az * az));
    float cr = cos(roll / 2), sr = sin(roll / 2), cp = cos(pitch / 2), sp = sin(pitch / 2);
    q0 = cr * cp; q1 = sr * cp; q2 = cr * sp; q3 = -sr * sp;
  }
}

// ---------- Madgwick filter (gyro + accelerometer) ----------
void madgwick(float gx, float gy, float gz, float ax, float ay, float az, float dt, float beta) {
  gx *= 0.0174533f; gy *= 0.0174533f; gz *= 0.0174533f;
  float qD0 = 0.5f * (-q1 * gx - q2 * gy - q3 * gz), qD1 = 0.5f * (q0 * gx + q2 * gz - q3 * gy);
  float qD2 = 0.5f * (q0 * gy - q1 * gz + q3 * gx), qD3 = 0.5f * (q0 * gz + q1 * gy - q2 * gx);
  float an = sqrt(ax * ax + ay * ay + az * az);
  if (an > 0.6f && an < 1.4f) {           // tez jhatke ke waqt accelerometer pe bharosa nahi
    ax /= an; ay /= an; az /= an;
    float _2q0 = 2 * q0, _2q1 = 2 * q1, _2q2 = 2 * q2, _2q3 = 2 * q3, _4q0 = 4 * q0, _4q1 = 4 * q1, _4q2 = 4 * q2;
    float _8q1 = 8 * q1, _8q2 = 8 * q2, q0q0 = q0 * q0, q1q1 = q1 * q1, q2q2 = q2 * q2, q3q3 = q3 * q3;
    float s0 = _4q0 * q2q2 + _2q2 * ax + _4q0 * q1q1 - _2q1 * ay;
    float s1 = _4q1 * q3q3 - _2q3 * ax + 4 * q0q0 * q1 - _2q0 * ay - _4q1 + _8q1 * q1q1 + _8q1 * q2q2 + _4q1 * az;
    float s2 = 4 * q0q0 * q2 + _2q0 * ax + _4q2 * q3q3 - _2q3 * ay - _4q2 + _8q2 * q1q1 + _8q2 * q2q2 + _4q2 * az;
    float s3 = 4 * q1q1 * q3 - _2q1 * ax + 4 * q2q2 * q3 - _2q2 * ay;
    float sn = sqrt(s0 * s0 + s1 * s1 + s2 * s2 + s3 * s3);
    if (sn > 0) { qD0 -= beta * s0 / sn; qD1 -= beta * s1 / sn; qD2 -= beta * s2 / sn; qD3 -= beta * s3 / sn; }
  }
  q0 += qD0 * dt; q1 += qD1 * dt; q2 += qD2 * dt; q3 += qD3 * dt;
  float n = sqrt(q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3); q0 /= n; q1 /= n; q2 /= n; q3 /= n;
}

// ---------- ESP-NOW: pair wala sensor ----------
void handleFoot(const uint8_t *data, int len) {
  if (len >= 3 && data[0] == FOOT_MAGIC_V3) { footA = ((int8_t)data[1]) / 127.0f; footB = ((int8_t)data[2]) / 127.0f; footAt = millis(); }
  else if (len >= 2 && data[0] == FOOT_MAGIC_V2) { footA = ((int8_t)data[1]) / 200.0f; footB = 0; footAt = millis(); }      // purana foot code (sirf aage-peeche)
  else if (len >= 2 && data[0] == FOOT_MAGIC_V1) { footA = (int8_t)data[1] > 0 ? 0.5f : -0.5f; footB = 0; footAt = millis(); }
}
#if ESP_ARDUINO_VERSION_MAJOR >= 3
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) { handleFoot(data, len); }
#else
void onRecv(const uint8_t *mac, const uint8_t *data, int len) { handleFoot(data, len); }
#endif

int16_t toAxis(float v) { if (v < -1) v = -1; if (v > 1) v = 1; return (int16_t)((v + 1.0f) * 0.5f * 32767); }

// pichhli baar board kyun band / restart hua — Serial Monitor mein dikhta hai (Bluetooth tootne ki wajah pakadne ke liye)
const char *resetWhy() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "switch / USB se chalu hua (normal)";
    case ESP_RST_BROWNOUT: return "BATTERY KAMZOR - voltage gir gaya (battery charge karo / taar check karo)";
    case ESP_RST_PANIC: return "code crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "code atak gaya (watchdog)";
    case ESP_RST_EXT: return "RST button";
    case ESP_RST_SW: return "software restart";
    default: return "pata nahi";
  }
}

// =====================================================================
//  AIR MOUSE  (MOUSE mode) — tablet/phone ko asli Bluetooth mouse dikhta hai
// =====================================================================
static const uint8_t HID_DESC[] = {
  // ---- Report 1: GAMEPAD (4 button + X, Y, Z, Rz) — game isse padhta hai ----
  0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,
  0x85, 0x01,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x04, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x04, 0x81, 0x02,
  0x75, 0x01, 0x95, 0x04, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x01, 0xA1, 0x00,
  0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x04, 0x81, 0x02,
  0xC0, 0xC0,
  // ---- Report 2: MOUSE ----
  0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
  0x85, 0x02,
  0x09, 0x01, 0xA1, 0x00,
  0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02,
  0x95, 0x01, 0x75, 0x03, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
  0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,
  0xC0, 0xC0,
  // ---- Report 3: Back / Home / Play-Pause ----
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
  0x85, 0x03,
  0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
  0xC0
};
const uint16_t KEY_BACK = 0x0224, KEY_HOME = 0x0223, KEY_PLAY = 0x00CD;
// ---- Glove Studio settings (game ke "Glove Studio" page se Bluetooth pe badalti hain, board mein save) ----
struct Cfg { uint8_t ver, speed, smooth, dead, accel, flags, freeze, scroll, prec, actI, actM, actR, gL, gR, gU, gD, gCW, gCCW, gKnock, cSens, cSmooth; };
// flags: bit0 X ulta, bit1 Y ulta, bit2 hatheli upar = cursor ruke (clutch), bit3 scroll phisle (inertia), bit4 volume knob ulta, bit5 volume knob on,
//        bit6 controller: haath aage-peeche bhi (joystick Y), bit7 controller: steering ulta
// gestures (g*): 0 kuch nahi, 1 Home, 2 Back, 3 Play/Pause, 4 Agla, 5 Pichhla, 6 Volume+, 7 Volume-, 8 Mute, 9 Search/Assistant, 10 mode badlo
// actions: 0 kuch nahi, 1 click/drag, 2 BACK + pakad ke scroll, 3 taps (Home/Play/speed) + pakad ke precision, 4 right click, 5 middle click
const Cfg CFG_DEF = {3, 50, 50, 20, 50, 0x28, 12, 50, 30, 1, 2, 3, 2, 4, 6, 7, 1, 9, 3, 50, 50};
const uint16_t GUSE[] = {0, 0x0223, 0x0224, 0x00CD, 0x00B5, 0x00B6, 0x00E9, 0x00EA, 0x00E2, 0x0221, 0};
uint8_t lastGest = 0, gestCount = 0;
float lastAmag = 1, lastAcc[3] = {0, 0, 1}, calUp[3] = {0, 0, 1};
float qM[4] = {1, 0, 0, 0}; bool mntOk = false;
float ctlQ0[4] = {1, 0, 0, 0}; bool ctlZero = true;
float ctlOff[2] = {0, 0};                               // CONTROLLER: aapka 'seedha' pose (teesri 1.5 sec se set, save rehta hai)      // CONTROLLER mode: haath ka 'seedha' pose      // sensor -> haath ki fitting (ek baar 'Glove set', glove mein hi save)
Cfg cfg = CFG_DEF;
NimBLECharacteristic *cfgChr = nullptr, *liveChr = nullptr, *cmdChr = nullptr;
#define STUDIO_SVC "7a1c0000-5a3e-4b8e-9c2d-4f1a7d9e2b00"
#define STUDIO_CFG "7a1c0001-5a3e-4b8e-9c2d-4f1a7d9e2b00"
#define STUDIO_LIVE "7a1c0002-5a3e-4b8e-9c2d-4f1a7d9e2b00"
#define STUDIO_CMD "7a1c0003-5a3e-4b8e-9c2d-4f1a7d9e2b00"

NimBLEServer *mSrv = nullptr;
NimBLECharacteristic *gIn = nullptr, *mIn = nullptr, *cIn = nullptr;
bool modeLock = false;            // mode badalne ke baad dono ungli chhodo, tab hi agla gesture
float mR[3] = {1, 0, 0};          // haath ki "upar-neeche" ghumne wali axis (sensor ke hisaab se) — calibration se
bool mCalOk = false;

void qRot(const float v[3], float o[3]) {          // v ko sensor se zameen ke frame mein (q se) ghumao
  float tx = 2 * (q2 * v[2] - q3 * v[1]), ty = 2 * (q3 * v[0] - q1 * v[2]), tz = 2 * (q1 * v[1] - q2 * v[0]);
  o[0] = v[0] + q0 * tx + (q2 * tz - q3 * ty); o[1] = v[1] + q0 * ty + (q3 * tx - q1 * tz); o[2] = v[2] + q0 * tz + (q1 * ty - q2 * tx);
}
void ledOn(bool on) { digitalWrite(PIN_LED, on ? LOW : HIGH); }
void ledBlinks(int n, int ms) { for (int i = 0; i < n; i++) { ledOn(true); delay(ms); ledOn(false); delay(ms); } }

void sendMouse(uint8_t btn, int8_t dx, int8_t dy, int8_t wh, int8_t pan);
void padNeutral();
bool wifiIsOn = false;
void wifiOn() {
  if (wifiIsOn) return;
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);          // SuperMini: kam power = kam current ke jhatke = Bluetooth stable
  esp_wifi_set_channel(WIFI_CH, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() == ESP_OK) esp_now_register_recv_cb(onRecv);
  else Serial.println("ESP-NOW start nahi hua (pair ka sensor nahi chalega)");
  wifiIsOn = true;
}
void wifiOff() { if (!wifiIsOn) return; esp_now_deinit(); WiFi.mode(WIFI_OFF); wifiIsOn = false; }
void setMode(uint8_t m) {           // 0 game, 1 mouse, 2 touch (Glove Touch app), 3 controller (bahar ke games: joystick + A/B/X)
  MODE = m; ctlZero = true;
  if (m == 0) wifiOn(); else wifiOff();          // WiFi band = Bluetooth ki der kam (mouse / controller / touch)
  if (m != 2) prefs.putUChar("mode", MODE);
  modeLock = true;
  if (MODE == 1) padNeutral(); else sendMouse(0, 0, 0, 0, 0);
  Serial.println(MODE == 3 ? ">>> CONTROLLER mode (Asphalt, GTA... jaise games)" : MODE == 2 ? ">>> TOUCH mode (Glove Touch app)" : MODE ? ">>> MOUSE mode" : ">>> GAME mode");
  ledBlinks(MODE == 3 ? 4 : MODE == 2 ? 3 : MODE ? 2 : 1, MODE ? 120 : 400);
}
void switchMode() { setMode(MODE == 0 ? 1 : MODE == 1 ? 3 : 0); }   // gesture: game -> mouse -> controller -> game (touch se -> game)

void hidBegin() {
  if (prefs.getBytes("cfg", &cfg, sizeof(cfg)) != sizeof(cfg) || cfg.ver != 3) cfg = CFG_DEF;
  NimBLEDevice::init("Tilt Glove 2");
  NimBLEDevice::setSecurityAuth(true, false, false);          // bonding: ek baar pair, phir hamesha khud jude
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  mSrv = NimBLEDevice::createServer();
  mSrv->advertiseOnDisconnect(true);
  NimBLEHIDDevice *hid = new NimBLEHIDDevice(mSrv);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
#ifdef NIMBLE_V2
  gIn = hid->getInputReport(1); mIn = hid->getInputReport(2); cIn = hid->getInputReport(3);
  hid->setManufacturer("TiltArcade");
  hid->setPnp(0x02, 0x303A, 0x8213, 0x0105);
  hid->setHidInfo(0x00, 0x02);
  hid->setReportMap((uint8_t *)HID_DESC, sizeof(HID_DESC));
  hid->startServices();
  hid->setBatteryLevel(100);
  adv->setAppearance(0x03C4);                                   // gamepad
  adv->addServiceUUID(hid->getHidService()->getUUID());
  adv->setName("Tilt Glove 2");
  adv->enableScanResponse(true);
  adv->setPreferredParams(6, 12);
#else
  gIn = hid->inputReport(1); mIn = hid->inputReport(2); cIn = hid->inputReport(3);
  hid->manufacturer()->setValue("TiltArcade");
  hid->pnp(0x02, 0x303A, 0x8213, 0x0105);
  hid->hidInfo(0x00, 0x02);
  hid->reportMap((uint8_t *)HID_DESC, sizeof(HID_DESC));
  hid->startServices();
  hid->setBatteryLevel(100);
  adv->setAppearance(0x03C4);
  adv->addServiceUUID(hid->hidService()->getUUID());
  adv->setScanResponse(true);
  adv->setMinPreferred(0x06); adv->setMaxPreferred(0x12);
#endif
  // Glove Studio service (settings + live haath + ping)
  NimBLEService *svc = mSrv->createService(STUDIO_SVC);
  cfgChr = svc->createCharacteristic(STUDIO_CFG, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
  liveChr = svc->createCharacteristic(STUDIO_LIVE, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  cmdChr = svc->createCharacteristic(STUDIO_CMD, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::NOTIFY);
  svc->start();
  adv->setMinInterval(32); adv->setMaxInterval(48);             // tez advertise = band-chalu ke baad turant jude
  adv->start();
  cfgChr->setValue((uint8_t *)&cfg, sizeof(cfg));
  mCalOk = prefs.getBytes("mR", mR, sizeof(mR)) == sizeof(mR);
  mntOk = prefs.getBytes("mnt", qM, sizeof(qM)) == sizeof(qM);
  if (prefs.getBytes("coff", ctlOff, sizeof(ctlOff)) != sizeof(ctlOff)) { ctlOff[0] = ctlOff[1] = 0; }
  if (!mCalOk) { mR[0] = 1; mR[1] = 0; mR[2] = 0; }
  Serial.println("Tilt Glove 2 ready (game + mouse ek hi device). Pehli baar: Bluetooth mein 'Tilt Glove 2' pair karo.");
}
bool mouseConnected() { return mSrv && mSrv->getConnectedCount() > 0; }
bool hidConnected() { return mouseConnected(); }
uint8_t padRep[9];
void padSend(uint8_t btns, int16_t x, int16_t y, int16_t z, int16_t rz) {
  if (!hidConnected()) return;
  static int16_t px = 0, py = 0, pz = 0, prz = 0; static uint8_t pb = 255; static unsigned long pt = 0;
  unsigned long nt = millis();
  // sirf badlaav pe bhejo (ya har 100 ms) — Bluetooth ki line jam na ho, warna der badhti jaati hai
  if (MODE != 0 && btns == pb && abs(x - px) < 40 && abs(y - py) < 40 && abs(z - pz) < 40 && abs(rz - prz) < 40 && nt - pt < 100) return;
  pb = btns; px = x; py = y; pz = z; prz = rz; pt = nt;
  padRep[0] = btns & 0x0F;
  padRep[1] = x & 0xFF; padRep[2] = x >> 8; padRep[3] = y & 0xFF; padRep[4] = y >> 8;
  padRep[5] = z & 0xFF; padRep[6] = z >> 8; padRep[7] = rz & 0xFF; padRep[8] = rz >> 8;
  gIn->setValue(padRep, 9); gIn->notify();
}
void padNeutral() { padSend(0, 16383, 16383, 16383, 16383); }
void sendMouse(uint8_t btn, int8_t dx, int8_t dy, int8_t wh, int8_t pan) {
  if (!mouseConnected()) return;
  uint8_t r[5] = {btn, (uint8_t)dx, (uint8_t)dy, (uint8_t)wh, (uint8_t)pan};
  mIn->setValue(r, 5); mIn->notify();
}
void sendKey(uint16_t usage) {
  if (!mouseConnected()) return;
  uint8_t r[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
  cIn->setValue(r, 2); cIn->notify(); delay(25);
  r[0] = r[1] = 0; cIn->setValue(r, 2); cIn->notify();
}

/* Mouse calibration (sirf ek baar, ya teesri ungli 3 sec):
   LED tez blink  = haath screen ki taraf seedha rakho, ruko
   LED dheema     = ab haath UPAR uthao (seedha aasman), ruko
   LED 1 sec on   = ho gaya                                              */
int calStep = 0; unsigned long calT = 0, calStill = 0; float calQ[4];
void mouseCalStart() { calStep = 1; calT = millis(); calStill = 0; Serial.println("Glove set: haath aage seedha, hatheli NEECHE, ruko"); }
void mouseCalTick(unsigned long now, float rate) {
  bool still = rate < 12.0f;       // haath hawa mein thoda kaanpta hai — itna chalega
  if (calStep == 1) {
    if (now - calT > 20000) { calStep = 0; Serial.println("Glove set: time khatam (haath shaant nahi hua) — purani setting chalegi"); return; }
    { unsigned long ph = now % 900; ledOn(ph < 90 || (ph > 180 && ph < 270)); }   // do-do blink = 'haath aage seedha, ruko'
    if (!still) calStill = now; else if (!calStill) calStill = now;
    else if (now - calStill > 1000) { calQ[0] = q0; calQ[1] = q1; calQ[2] = q2; calQ[3] = q3; { float n = sqrtf(lastAcc[0] * lastAcc[0] + lastAcc[1] * lastAcc[1] + lastAcc[2] * lastAcc[2]); if (n > 0.5f) for (int k = 0; k < 3; k++) calUp[k] = lastAcc[k] / n; } calStep = 2; calStill = 0; Serial.println("Ab haath UPAR uthao aur ruko"); }
  } else if (calStep == 2) {
    ledOn((now / 400) % 2);
    // r = calQ* x q  (sensor ke frame mein A se B tak ka ghumaav)
    float w = calQ[0] * q0 + calQ[1] * q1 + calQ[2] * q2 + calQ[3] * q3;
    float x = calQ[0] * q1 - calQ[1] * q0 - calQ[2] * q3 + calQ[3] * q2;
    float y = calQ[0] * q2 + calQ[1] * q3 - calQ[2] * q0 - calQ[3] * q1;
    float z = calQ[0] * q3 - calQ[1] * q2 + calQ[2] * q1 - calQ[3] * q0;
    if (w < 0) { w = -w; x = -x; y = -y; z = -z; }
    float ang = 2 * acosf(w > 1 ? 1 : w), sn = sqrtf(x * x + y * y + z * z);
    if (ang > 0.8f && still && sn > 1e-4f) {
      if (!calStill) calStill = now;
      else if (now - calStill > 600) {
        float ax[3] = {x / sn, y / sn, z / sn}, aw[3];
        float sq0 = q0, sq1 = q1, sq2 = q2, sq3 = q3; q0 = calQ[0]; q1 = calQ[1]; q2 = calQ[2]; q3 = calQ[3];
        qRot(ax, aw); q0 = sq0; q1 = sq1; q2 = sq2; q3 = sq3;
        if (fabsf(aw[2]) > 0.6f) { Serial.println("Haath side mein ghuma — seedha UPAR uthana hai. Phir se: haath aage rakho"); calStep = 1; calStill = 0; return; }
        mR[0] = ax[0]; mR[1] = ax[1]; mR[2] = ax[2]; mCalOk = true;
        prefs.putBytes("mR", mR, sizeof(mR));
        // haath ka frame: X = side (upar uthane ki axis), Z = haath ki peeth (step 1 mein upar), Y = ungliyon ki taraf
        float X[3] = {ax[0], ax[1], ax[2]}, d = calUp[0] * X[0] + calUp[1] * X[1] + calUp[2] * X[2];
        float Z[3] = {calUp[0] - d * X[0], calUp[1] - d * X[1], calUp[2] - d * X[2]}, zn = sqrtf(Z[0] * Z[0] + Z[1] * Z[1] + Z[2] * Z[2]);
        if (zn > 0.3f) {
          for (int k = 0; k < 3; k++) Z[k] /= zn;
          float Y[3] = {Z[1] * X[2] - Z[2] * X[1], Z[2] * X[0] - Z[0] * X[2], Z[0] * X[1] - Z[1] * X[0]};
          // rotation matrix (columns X, Y, Z) -> quaternion
          float m00 = X[0], m11 = Y[1], m22 = Z[2], tr = m00 + m11 + m22, w, x, y, z;
          if (tr > 0) { float S = sqrtf(tr + 1) * 2; w = 0.25f * S; x = (Y[2] - Z[1]) / S; y = (Z[0] - X[2]) / S; z = (X[1] - Y[0]) / S; }
          else if (m00 > m11 && m00 > m22) { float S = sqrtf(1 + m00 - m11 - m22) * 2; w = (Y[2] - Z[1]) / S; x = 0.25f * S; y = (Y[0] + X[1]) / S; z = (Z[0] + X[2]) / S; }
          else if (m11 > m22) { float S = sqrtf(1 + m11 - m00 - m22) * 2; w = (Z[0] - X[2]) / S; x = (Y[0] + X[1]) / S; y = 0.25f * S; z = (Z[1] + Y[2]) / S; }
          else { float S = sqrtf(1 + m22 - m00 - m11) * 2; w = (X[1] - Y[0]) / S; x = (Z[0] + X[2]) / S; y = (Z[1] + Y[2]) / S; z = 0.25f * S; }
          float n = sqrtf(w * w + x * x + y * y + z * z); qM[0] = w / n; qM[1] = x / n; qM[2] = y / n; qM[3] = z / n; mntOk = true;
          prefs.putBytes("mnt", qM, sizeof(qM));
          Serial.println("Glove set: haath ki fitting glove mein save — ab kisi bhi device pe pehno aur khelo");
        }
        calStep = 0; Serial.println("Mouse set ho gaya!"); ledOn(true); delay(1000); ledOn(false);
      }
    } else calStill = 0;
    if (now - calT > 20000) { calStep = 0; Serial.println("Mouse set: time khatam, purani setting chalegi"); }
  }
}

bool fingerTick(Finger &f, unsigned long now) {          // true = state badla
  bool r = digitalRead(f.pin) == LOW;
  if (r != f.raw) { f.raw = r; f.chg = now; }
  if (f.st != f.raw && now - f.chg > 25) { f.st = f.raw; if (f.st) f.down = now; return true; }
  return false;
}

float mAccX = 0, mAccY = 0, mFx = 0, mFy = 0, mWh = 0, mPan = 0, mWv = 0, mPv = 0;
unsigned long mFreeze = 0, mLastSend = 0, ringTapT = 0;
int ringTaps = 0; bool mScroll = false, mScrolled = false, mBoth = false, ringHeldDone = false, mPrec = false;
uint8_t mBtns = 0;
// ---- gestures: hawa mein shape (teesri ungli: tap + pakad ke banao) ----
void runGesture(uint8_t g, uint8_t act) {
  lastGest = g; gestCount++;
  const char *nm[] = {"", "LEFT", "RIGHT", "UP", "DOWN", "GOL (clockwise)", "GOL (anti-clockwise)", "DOUBLE KNOCK", "KNOB+", "KNOB-"};
  Serial.print("Gesture: "); Serial.println(nm[g < 10 ? g : 0]);
  if (act == 10) { switchMode(); return; }
  if (act == 0 || act > 10) return;
  int rep = (act == 6 || act == 7) && g <= 7 ? 3 : 1;          // volume gesture = 3 step
  for (int k = 0; k < rep; k++) sendKey(GUSE[act]);
  ledOn(false); delay(40); ledOn(true);
}
float gPx[120], gPy[120]; int gN = 0; bool drawing = false; float drX = 0, drY = 0; unsigned long drT = 0;
void recognize() {
  if (gN < 4) return;
  float L = 0, minx = 1e9, maxx = -1e9, miny = 1e9, maxy = -1e9, turn = 0, pvx = 0, pvy = 0; bool hasPrev = false;
  for (int i = 0; i < gN; i++) { minx = min(minx, gPx[i]); maxx = max(maxx, gPx[i]); miny = min(miny, gPy[i]); maxy = max(maxy, gPy[i]); }
  for (int i = 1; i < gN; i++) {
    float vx = gPx[i] - gPx[i - 1], vy = gPy[i] - gPy[i - 1], l = sqrtf(vx * vx + vy * vy); L += l;
    if (l < 0.8f) continue;
    if (hasPrev) turn += atan2f(pvx * vy - pvy * vx, pvx * vx + pvy * vy);
    pvx = vx; pvy = vy; hasPrev = true;
  }
  float dx = gPx[gN - 1] - gPx[0], dy = gPy[gN - 1] - gPy[0], D = sqrtf(dx * dx + dy * dy), big = max(maxx - minx, maxy - miny);
  if (L < 14) return;                                                   // bahut chhota = kuch nahi
  if (fabsf(turn) > 4.7f && D < 0.65f * big) { if (turn < 0) runGesture(5, cfg.gCW); else runGesture(6, cfg.gCCW); return; }
  if (fabsf(dx) > fabsf(dy)) runGesture(dx > 0 ? 2 : 1, dx > 0 ? cfg.gR : cfg.gL);
  else runGesture(dy > 0 ? 3 : 4, dy > 0 ? cfg.gU : cfg.gD);
}
Finger *fingerOf(uint8_t act) { if (cfg.actI == act) return &fI; if (cfg.actM == act) return &fM; if (cfg.actR == act) return &fR; return nullptr; }

void mouseLoop(unsigned long now, float dt) {
  bool ci = fingerTick(fI, now), cm = fingerTick(fM, now), cr = fingerTick(fR, now);
  bool chg[3] = {ci, cm, cr}; Finger *F[3] = {&fI, &fM, &fR}; uint8_t A[3] = {cfg.actI, cfg.actM, cfg.actR};

  // pehli + beech dono saath: mode badalne ka gesture — beech mein click / scroll mat bhejo
  if (modeLock) { if (!fI.st && !fM.st) modeLock = false; else return; }
  if (fI.st && fM.st) {
    if (!mBoth) { mBoth = true; if (mBtns) { mBtns = 0; sendMouse(0, 0, 0, 0, 0); } mScroll = false; }
    if (now - max(fI.down, fM.down) > 2000) switchMode();
    return;
  }
  if (mBoth) { if (!fI.st && !fM.st) { mBoth = false; mScrolled = true; } return; }

  // ---- haath ki speed (deg/s) -> cursor ----
  float wb[3] = {gLast[0], gLast[1], gLast[2]}, ww[3]; qRot(wb, ww);
  float yawRate = ww[2];                                             // zameen ke upar wali axis ke ird-gird = left/right
  float pitchRate = wb[0] * mR[0] + wb[1] * mR[1] + wb[2] * mR[2];   // haath upar/neeche
  // judte hi cursor screen pe dikhe: 1.5 sec baad cursor ko thoda hila do
  {
    static bool wasConn = false; static unsigned long connAt = 0; static int nudge = 0;
    bool cn = mouseConnected();
    if (cn && !wasConn) { connAt = now; nudge = 0; Serial.println("Tablet se MOUSE juda — cursor aa raha hai"); }
    wasConn = cn;
    if (cn && nudge < 2 && now - connAt > 1500 + nudge * 300) { int8_t d = nudge == 0 ? 25 : -25; sendMouse(0, d, d, 0, 0); nudge++; }
  }

  // ---- har ungli ka kaam (Glove Studio se badal sakte ho) ----
  for (int k = 0; k < 3; k++) {
    Finger &f = *F[k]; uint8_t a = A[k];
    if (a == 1 || a == 4 || a == 5) {                                   // click / right / middle click
      if (chg[k]) { uint8_t bit = a == 1 ? 1 : a == 4 ? 2 : 4; if (f.st) mBtns |= bit; else mBtns &= ~bit; mFreeze = now + cfg.freeze * 10; sendMouse(mBtns, 0, 0, 0, 0); }
    } else if (a == 2) {                                                // BACK (chhota touch) / scroll (pakad ke)
      if (chg[k]) {
        if (f.st) { mScroll = true; mScrolled = false; mWh = mPan = 0; mWv = mPv = 0; }
        else { if (mScroll && !mScrolled && now - f.down < 350) sendKey(KEY_BACK); mScroll = false; mFreeze = now + cfg.freeze * 10; }
      }
    } else if (a == 3) {                                                // taps / precision / 3 sec = mouse set
      if (chg[k]) {
        if (f.st) { ringHeldDone = false; mPrec = false;
          if (ringTaps >= 1 && now - ringTapT < 350) { ringTaps = 0; drawing = true; gN = 0; drX = drY = 0; drT = 0; ringHeldDone = true; } }
        else if (drawing) { drawing = false; recognize(); mFreeze = now + 150; continue; }
        else { if (!ringHeldDone && !mPrec && now - f.down < 600) { ringTaps++; ringTapT = now; } mPrec = false; }
      }
      if (f.st && !ringHeldDone && now - f.down > 250 && lastRate > 12) mPrec = true;    // pakad ke haath hilaya = precision
      if (f.st && !ringHeldDone && !mPrec && now - f.down > 3000) { ringHeldDone = true; ringTaps = 0; mouseCalStart(); return; }
    }
  }
  if (drawing) {                                                        // shape bana rahe ho: cursor ruka, raasta yaad karo
    drX += -yawRate * dt; drY += pitchRate * dt;
    if (now - drT >= 20 && gN < 120) { drT = now; gPx[gN] = drX; gPy[gN] = drY; gN++; }
    ledOn((now / 60) % 2);
    return;
  }
  // do baar glove thapthapao (table / haath pe) = gesture
  {
    static unsigned long kT = 0, kPrev = 0;
    if (lastAmag > 2.3f && lastRate < 220 && now - kT > 120) {
      kT = now;
      if (now - kPrev < 450) { runGesture(7, cfg.gKnock); kPrev = 0; } else kPrev = now;
    }
  }
  if (ringTaps && now - ringTapT > 380) {
    if (ringTaps == 1) sendKey(KEY_HOME);
    else if (ringTaps == 2) sendKey(KEY_PLAY);
    else { cfg.speed = cfg.speed < 40 ? 50 : cfg.speed < 65 ? 75 : 30; prefs.putBytes("cfg", &cfg, sizeof(cfg)); if (cfgChr) cfgChr->setValue((uint8_t *)&cfg, sizeof(cfg)); ledBlinks(cfg.speed < 40 ? 1 : cfg.speed < 65 ? 2 : 3, 120); }
    ringTaps = 0;
  }

  // ---- dead zone + acceleration + filter (settings se) ----
  const float dz = cfg.dead * 0.1f, K = max(25.0f, 220.0f - cfg.accel * 2.2f);
  auto shape = [&](float w) { float a = fabsf(w); if (a < dz) return 0.0f; a -= dz; return (w < 0 ? -1.0f : 1.0f) * a * (0.55f + a / K); };
  float vx = -shape(yawRate), vy = -shape(pitchRate);
  if (cfg.flags & 1) vx = -vx;
  if (cfg.flags & 2) vy = -vy;
  const float al = constrain(0.85f - cfg.smooth * 0.0075f, 0.08f, 0.9f);
  mFx += (vx - mFx) * al; mFy += (vy - mFy) * al;

  Finger *sf = fingerOf(2);
  const float sk = 0.08f + cfg.scroll * 0.0028f;
  if (mScroll && sf && sf->st && now - sf->down > 180 && (cfg.flags & 32)) {   // kalai ghumao = volume knob
    static float knob = 0;
    float rw[3]; qRot(mR, rw); float fx = -rw[1], fy = rw[0], fl = sqrtf(fx * fx + fy * fy);
    if (fl > 0.3f) {
      float roll = (ww[0] * fx + ww[1] * fy) / fl * ((cfg.flags & 16) ? -1.0f : 1.0f);
      if (fabsf(roll) > 25) knob += roll * dt;
      if (knob > 20) { knob = 0; runGesture(8, 6); mScrolled = true; }
      if (knob < -20) { knob = 0; runGesture(9, 7); mScrolled = true; }
    }
  }
  if (mScroll && sf && sf->st && now - sf->down > 180) {
    mWv = -mFy * sk; mPv = mFx * sk;                                   // scroll ki speed (inertia ke liye yaad)
    mWh += mWv * dt; mPan += mPv * dt;
    int8_t wh = (int8_t)constrain((int)mWh, -10, 10), pn = (int8_t)constrain((int)mPan, -10, 10);
    if (wh || pn) { mWh -= wh; mPan -= pn; mScrolled = true; if (now - mLastSend >= 10) { sendMouse(mBtns, 0, 0, wh, pn); mLastSend = now; } }
    return;
  }
  // scroll chhodne ke baad page thoda phisle (inertia)
  if ((cfg.flags & 8) && !mScroll && (fabsf(mWv) > 1.5f || fabsf(mPv) > 1.5f)) {
    float k = expf(-dt * 3.0f); mWv *= k; mPv *= k; mWh += mWv * dt; mPan += mPv * dt;
    int8_t wh = (int8_t)constrain((int)mWh, -10, 10), pn = (int8_t)constrain((int)mPan, -10, 10);
    if ((wh || pn) && now - mLastSend >= 10) { mWh -= wh; mPan -= pn; sendMouse(mBtns, 0, 0, wh, pn); mLastSend = now; }
  } else if (!mScroll) { mWv = mPv = 0; }

  if ((sf && sf->st) || now < mFreeze) { mAccX = mAccY = 0; return; }   // scroll wali ungli dabi = cursor ruka
  // clutch: hatheli upar / side mein = cursor ruka (haath wapas beech mein lao)
  if (cfg.flags & 4) { float up[3] = {0, 0, 1}, uw[3]; qRot(up, uw); if (uw[2] < 0.25f) { mAccX = mAccY = 0; return; } }
  float gain = 3.0f + cfg.speed * 0.16f; if (mPrec) gain *= cfg.prec / 100.0f;
  mAccX += mFx * gain * dt; mAccY += mFy * gain * dt;
  int dx = constrain((int)mAccX, -127, 127), dy = constrain((int)mAccY, -127, 127);
  if ((dx || dy) && now - mLastSend >= 10) { mAccX -= dx; mAccY -= dy; sendMouse(mBtns, dx, dy, 0, 0); mLastSend = now; }
}

// ---- Glove Studio: settings likho / live haath bhejo / ping ----
unsigned long liveUntil = 0;
void studioTick(unsigned long now) {
  if (!cfgChr) return;
  static uint8_t lastCmd[2] = {0, 0}; static unsigned long liveT = 0, advT = 0;
  NimBLEAttValue v = cfgChr->getValue();
  if (v.length() == sizeof(Cfg) && memcmp(v.data(), &cfg, sizeof(Cfg)) != 0 && v.data()[0] == 3) {
    memcpy(&cfg, v.data(), sizeof(Cfg)); prefs.putBytes("cfg", &cfg, sizeof(cfg)); Serial.println("Glove Studio: nayi settings save");
  }
  NimBLEAttValue c = cmdChr->getValue();
  if (c.length() >= 2 && (c.data()[0] != lastCmd[0] || c.data()[1] != lastCmd[1])) {
    lastCmd[0] = c.data()[0]; lastCmd[1] = c.data()[1];
    switch (lastCmd[0]) {
      case 1: calibrateGyro(); break;
      case 2: mouseCalStart(); break;
      case 8: mntOk = false; prefs.remove("mnt"); prefs.remove("mR"); mCalOk = false; mR[0] = 1; mR[1] = 0; mR[2] = 0; break;
      case 3: switchMode(); break;
      case 4: cfg = CFG_DEF; prefs.putBytes("cfg", &cfg, sizeof(cfg)); cfgChr->setValue((uint8_t *)&cfg, sizeof(cfg)); break;
      case 5: { uint8_t r[2] = {5, lastCmd[1]}; cmdChr->setValue(r, 2); cmdChr->notify(); lastCmd[0] = 5; break; }
      case 6: if (MODE != 0) setMode(0); break;
      case 7: if (MODE != 1) setMode(1); break;
      case 9: if (MODE != 2) setMode(2); break;
      case 10: if (MODE != 3) setMode(3); break;
      case 11: ctlOff[0] = ctlOff[1] = 0; prefs.putBytes("coff", ctlOff, sizeof(ctlOff)); break;
      case 12: liveUntil = now + 25000; break;          // Studio / Glove Touch: 'live data bhejo' (har 10 sec dobara)
    }
  }
  if (now - liveT >= (MODE == 2 ? 20 : 40) && hidConnected() && (now < liveUntil || MODE == 2)) {   // sirf jab Studio / Glove Touch maange
    liveT = now;
    uint8_t b[14]; b[0] = MODE; b[12] = lastGest; b[13] = gestCount;
    b[1] = (digitalRead(PIN_INDEX) == LOW ? 1 : 0) | (digitalRead(PIN_MIDDLE) == LOW ? 2 : 0) | (digitalRead(PIN_RING) == LOW ? 4 : 0) | (now - footAt < 500 ? 8 : 0);
    b[2] = (mCalOk ? 1 : 0) | (mntOk ? 2 : 0); b[3] = (uint8_t)min(255.0f, lastRate / 4);
    float hw = q0, hx = q1, hy = q2, hz = q3;
    if (mntOk) { hw = q0 * qM[0] - q1 * qM[1] - q2 * qM[2] - q3 * qM[3]; hx = q0 * qM[1] + q1 * qM[0] + q2 * qM[3] - q3 * qM[2]; hy = q0 * qM[2] - q1 * qM[3] + q2 * qM[0] + q3 * qM[1]; hz = q0 * qM[3] + q1 * qM[2] - q2 * qM[1] + q3 * qM[0]; }
    int16_t qq[4] = {(int16_t)(hw * 16384), (int16_t)(hx * 16384), (int16_t)(hy * 16384), (int16_t)(hz * 16384)};
    memcpy(b + 4, qq, 8); liveChr->setValue(b, 14); liveChr->notify();
  }
  // Bluetooth ki der kam: judne ke baad advertising band (sirf pehle 30 sec dheema, taaki Glove Studio dhoondh sake)
  static unsigned long connStart = 0; static int lastN = 0; static bool paramsDone = false;
  if (now - advT > 500) {
    advT = now;
    NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
    int n = mSrv->getConnectedCount();
    if (n > 0 && lastN == 0) { connStart = now; paramsDone = false; }
    (void)paramsDone;
    if (n > 0) {
      bool want = MODE != 0 && n == 1 && now - connStart < 30000;
      if (want && !adv->isAdvertising()) { adv->setMinInterval(640); adv->setMaxInterval(800); adv->start(); }
      else if (!want && adv->isAdvertising()) adv->stop();
    } else if (lastN > 0) { adv->stop(); adv->setMinInterval(32); adv->setMaxInterval(48); adv->start(); }   // toota: tez advertise = turant jude
    lastN = n;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LED, OUTPUT); digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_INDEX, INPUT_PULLUP); pinMode(PIN_MIDDLE, INPUT_PULLUP); pinMode(PIN_RING, INPUT_PULLUP);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  delay(1200);                                  // Serial Monitor ko judne ka time
  prefs.begin("glove", false);
  MODE = prefs.getUChar("mode", 0); if (MODE != 1 && MODE != 3) MODE = 0;
  Serial.println(MODE == 3 ? "MODE: CONTROLLER" : MODE ? "MODE: MOUSE" : "MODE: GAME");
  mpuOk = findMpu();
  Serial.print("Board chalu hua. Wajah: "); Serial.println(resetWhy());
  Serial.println(mpuOk ? "Sensor mil gaya" : "Sensor NAHI mila - wiring check karo");
  mpuInit(); calibrateGyro();
  ledBlinks(MODE ? 2 : 1, MODE ? 150 : 500);      // 1 lamba blink = GAME, 2 chhote = MOUSE

  if (MODE == 0) wifiOn();                      // pair sensor (WiFi) sirf GAME mode mein — baaki modes mein Bluetooth ko poora radio

  hidBegin();
  lastUs = micros(); bootAt = millis();
}

unsigned long lastPrint = 0;
void printStatus() {
  if (millis() - lastPrint < 1000) return;
  lastPrint = millis();
  Serial.print(mpuOk ? "Sensor: OK" : "Sensor: NAHI MILA");
  Serial.print("  |  Bluetooth: "); Serial.print(hidConnected() ? "JUDA HAI" : "intezaar...");
  if (MODE) { Serial.print("  |  MOUSE speed "); Serial.print(cfg.speed); Serial.print(mCalOk ? "" : " (default axis)"); }
  Serial.print("  |  q: "); Serial.print(q0, 2); Serial.print(" "); Serial.print(q1, 2); Serial.print(" "); Serial.print(q2, 2); Serial.print(" "); Serial.print(q3, 2);
  if (millis() - footAt < 500) { Serial.print("  |  Pair: "); Serial.print(footA, 2); Serial.print(", "); Serial.print(footB, 2); } else Serial.print("  |  Pair: nahi mila");
  Serial.print("  |  Ghumne ki speed: "); Serial.println((int)lastRate);
}

void loop() {
  float ax, ay, az, gx, gy, gz;
  mpuOk = mpuRead(ax, ay, az, gx, gy, gz);
  printStatus();
  if (!mpuOk) {
    static unsigned long lastFind = 0;
    if (millis() - lastFind > 3000) { lastFind = millis(); if (findMpu()) { mpuInit(); calibrateGyro(); } }
    digitalWrite(PIN_LED, (millis() / 100) % 2); delay(5); return;
  }
  unsigned long nowUs = micros(); float dt = (nowUs - lastUs) / 1e6f; lastUs = nowUs;
  if (dt <= 0 || dt > 0.05f) dt = 0.004f;
  unsigned long now = millis();

  // pehle 2 sec filter jaldi settle ho, phir smooth
  // tez swing/punch ke time accelerometer gravity nahi dikhata -> us waqt sirf gyro (angle bigde nahi)
  float amag = sqrt(ax * ax + ay * ay + az * az); lastAmag = amag; lastAcc[0] = ax; lastAcc[1] = ay; lastAcc[2] = az;
  float beta = (now - bootAt < 2000) ? 0.6f : (fabsf(amag - 1.0f) > 0.35f ? 0.0f : 0.04f);
  madgwick(gx, gy, gz, ax, ay, az, dt, beta);

  // haath shaant ho to gyro ka drift dheere-dheere khud theek karo (yaw kam khiskega)
  float rate = sqrt(gx * gx + gy * gy + gz * gz); lastRate = rate;
  if (rate < 4.0f) {
    if (!stillSince) stillSince = now;
    if (now - stillSince > 800) { gBias[0] += gx * 0.002f; gBias[1] += gy * 0.002f; gBias[2] += gz * 0.002f; }
  } else stillSince = 0;
  gLast[0] = gx; gLast[1] = gy; gLast[2] = gz;
  if (calStep) { mouseCalTick(now, rate); studioTick(now); delay(2); return; }     // 'Glove set' chal raha hai (dono mode mein)

  if (MODE == 1) {                              // ---------- MOUSE mode ----------
    static unsigned long lastBoot = 0;
    static bool bootCal = false;              // BOOT: 1 sec = gyro calibrate, 4 sec = mode badlo
    if (digitalRead(PIN_BOOT) == LOW) { if (!lastBoot) lastBoot = millis(); if (!bootCal && millis() - lastBoot > 1000) { calibrateGyro(); bootCal = true; } if (millis() - lastBoot > 4000) switchMode(); } else { lastBoot = 0; bootCal = false; }
    mouseLoop(now, dt);
    studioTick(now);
    if (!calStep) { if (mouseConnected()) ledOn((now % 2000) > 120); else ledOn((now / 500) % 2); }   // mouse: jalti rahe, har 2 sec chhota blink
    delay(2);
    return;
  }

  // GAME mode: pehli + beech wali ungli dono 2 sec = MOUSE mode
  {
    static unsigned long bothSince = 0;
    bool bi = digitalRead(PIN_INDEX) == LOW, bm = digitalRead(PIN_MIDDLE) == LOW;
    if (modeLock) { if (!bi && !bm) modeLock = false; bi = false; }
    if (bi && bm) { if (!bothSince) bothSince = now; else if (now - bothSince > 2000) switchMode(); } else bothSince = 0;
  }

  // swing
  // swing (tez ghumaav) ya punch (seedha jhatka, 2.6g se zyada)
  if ((rate > SWING_START || amag > 2.6f) && now > swingCool) { swingUntil = now + 120; swingCool = now + 450; }

  // BOOT 1 sec dabao = dobara calibrate
  static unsigned long bootDown = 0;
  static bool bootCal = false;                 // BOOT: 1 sec = gyro calibrate, 4 sec = mode badlo
  if (digitalRead(PIN_BOOT) == LOW) { if (!bootDown) bootDown = millis(); if (!bootCal && millis() - bootDown > 1000) { calibrateGyro(); bootCal = true; } if (millis() - bootDown > 4000) switchMode(); }
  else { bootDown = 0; bootCal = false; }

  studioTick(now);

  // Bluetooth juda / toota — waqt ke saath Serial Monitor mein likho
  static bool wasConn = false; static unsigned long connAt = 0;
  bool conn = hidConnected();
  if (conn != wasConn) {
    wasConn = conn;
    if (conn) { connAt = now; Serial.printf(">>> Bluetooth JUDA  (board chalu hue %lu sec)\n", now / 1000); }
    else Serial.printf(">>> Bluetooth TOOTA (%lu sec tak juda raha) - board restart nahi hua, matlab signal/door ki dikkat\n", (now - connAt) / 1000);
  }
  if (now - lastSend >= 15) {                 // ~66 baar per second (v7 jaisa — isse tez bhejne pe Bluetooth toot raha tha)
    lastSend = now;
    if (MODE == 2) { if (hidConnected()) ledOn((now % 1500) < 1300 || (now % 1500) > 1400); else ledOn((now / 500) % 2); }
    else if (hidConnected()) {
      float w = q0, x = q1, y = q2, z = q3;
      if (mntOk && MODE == 3) {                      // haath ka frame sirf CONTROLLER ke liye; GAME mode = v4 jaisa asli sensor data
        const float a0 = qM[0], a1 = qM[1], a2 = qM[2], a3 = qM[3];
        w = q0 * a0 - q1 * a1 - q2 * a2 - q3 * a3; x = q0 * a1 + q1 * a0 + q2 * a3 - q3 * a2;
        y = q0 * a2 - q1 * a3 + q2 * a0 + q3 * a1; z = q0 * a3 + q1 * a2 - q2 * a1 + q3 * a0;
      }
      if (MODE == 3) {                               // ---- CONTROLLER: seedha jhukav (gravity se) + clutch ----
        static unsigned long ctlT = 0, ringDown = 0, tapPend = 0, xPulse = 0; static bool ringWas = false, clutch = false, holdDone = false;
        static float eS[2] = {0, 0}, eD[2] = {0, 0}, frzS = 0, frzY = 0, rawR = 0, rawP = 0;
        float cdt = ctlT ? constrain((now - ctlT) / 1000.0f, 0.001f, 0.1f) : 0.01f; ctlT = now;
        // haath ka asli jhukav zameen ke hisaab se: hatheli seedhi = steering seedha. Kabhi khiskega nahi, start pe ulta nahi bhagega.
        float sz = 2 * (x * z - w * y), fz = 2 * (y * z + w * x);
        float roll = -asinf(constrain(sz, -1.0f, 1.0f)), pitch = asinf(constrain(fz, -1.0f, 1.0f));
        float effR = roll + ctlOff[0], effP = pitch + ctlOff[1];
        // teesri ungli: 1 tap = X · 2 tap (doosra pakde raho) = CLUTCH (steering ruka, haath aaram se lao, chhodo = wahin se aage) · 1.5 sec = yahi center
        bool rg = digitalRead(PIN_RING) == LOW;
        if (rg && !ringWas) {
          ringDown = now; holdDone = false;
          if (tapPend && now - tapPend < 330) { clutch = true; tapPend = 0; frzS = eS[0]; frzY = eS[1]; rawR = effR; rawP = effP; ledOn(false); }
        }
        if (!rg && ringWas) {
          if (clutch) { clutch = false; ctlOff[0] = rawR - roll; ctlOff[1] = rawP - pitch; effR = rawR; effP = rawP; }
          else if (!holdDone && now - ringDown < 450) tapPend = now;
        }
        ringWas = rg;
        if (rg && !clutch && !holdDone && now - ringDown > 1500) { holdDone = true; ctlOff[0] = -roll; ctlOff[1] = -pitch; prefs.putBytes("coff", ctlOff, sizeof(ctlOff)); ledBlinks(1, 60); }
        if (tapPend && now - tapPend >= 330) { tapPend = 0; xPulse = now + 120; }
        if (ctlZero) { ctlZero = false; }
        // game jaisa curve + tez filter (haath tez chale = turant, dheere = smooth)
        const float sens = 0.6f + cfg.cSens * 0.02f, fmin = 8.0f - cfg.cSmooth * 0.07f;
        auto shape = [](float a) { const float dz = 0.045f, full = 0.6f; float m = fabsf(a); if (m < dz) return 0.0f; float t = constrain((m - dz) / (full - dz), 0.0f, 1.0f); t = 0.55f * t + 0.45f * t * t * t; return a < 0 ? -t : t; };
        float tgt[2] = {shape(effR * sens) * ((cfg.flags & 128) ? -1.0f : 1.0f), (cfg.flags & 64) ? shape(effP * sens) : 0.0f};
        for (int k = 0; k < 2; k++) {                  // 1-euro filter
          float d = (tgt[k] - eS[k]) / cdt; eD[k] += (d - eD[k]) * (1 - expf(-cdt * 50.0f));
          float fc = fmin + 6.0f * fabsf(eD[k]); eS[k] += (tgt[k] - eS[k]) * (1 - expf(-cdt * 6.2832f * fc));
        }
        float outS = clutch ? frzS : eS[0], outY = clutch ? frzY : eS[1];
        if (clutch) { eS[0] = frzS; eS[1] = frzY; eD[0] = eD[1] = 0; }
        uint8_t b = 0;
        if (digitalRead(PIN_INDEX) == LOW) b |= 1;     // A  = nitro (Asphalt)
        if (digitalRead(PIN_MIDDLE) == LOW) b |= 2;    // B  = brake / drift
        if (now < swingUntil) b |= 4;                  // C  (swing)
        if (now < xPulse) b |= 8;                      // X  (teesri ka 1 tap)
        padSend(b, (int16_t)(16383 + outS * 16383), (int16_t)(16383 + outY * 16383), 16383, 16383);
        if (clutch) ledOn((now / 80) % 2); else ledOn((now % 2000) > 120 && ((now % 2000) < 240 || (now % 2000) > 360));
        return;
      }
      if (w < 0) { w = -w; x = -x; y = -y; z = -z; }   // w hamesha +, taaki 3 axis kaafi hon
      // pair ke 2 number ek hi axis pe baari-baari: pehla -1..-0.02 mein, doosra +0.02..+1 mein (0 = pair sensor nahi)
      static bool chB = false; chB = !chB; float rz = 0;
      if (now - footAt < 500) rz = chB ? 0.51f + 0.49f * footB : -0.51f + 0.49f * footA;
      uint8_t b = 0;
      if (now < swingUntil) b |= 1;
      if (digitalRead(PIN_INDEX) == LOW) b |= 2;
      if (digitalRead(PIN_MIDDLE) == LOW) b |= 4;
      if (digitalRead(PIN_RING) == LOW) b |= 8;
      padSend(b, toAxis(x), toAxis(y), toAxis(z), toAxis(rz));
      digitalWrite(PIN_LED, LOW);
    } else digitalWrite(PIN_LED, (now / 500) % 2);
  }
}
