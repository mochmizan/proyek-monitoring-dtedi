// ============================================================================
// WEMOS_ATS_TEST.ino — ATS Node dengan TLS TOGGLE
// Versi uji: aktifkan/nonaktifkan TLS cukup dengan comment/uncomment satu baris.
//
// TLS ON  (default produksi): aktifkan #define USE_TLS di bawah
// TLS OFF (uji plain MQTT)  : comment-out #define USE_TLS
// ============================================================================

// ===========================================================================
//  >>> TOGGLE TLS DI SINI <<<
//  Comment-out baris ini untuk menonaktifkan TLS (port 1883, plain MQTT)
//  Biarkan aktif untuk TLS penuh (port 8883, public key pinning)
// ===========================================================================
#define USE_TLS

// ############### INCLUDES #################
#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// Secrets (gitignored) — salin secrets.h ke folder ini
#if __has_include("secrets.h")
#include "secrets.h"
#elif __has_include("../common/secrets.h")
#include "../common/secrets.h"
#elif __has_include("common/secrets.h")
#include "common/secrets.h"
#else
#error "secrets.h missing."
#endif
#ifndef WIFI_PASS
#error "WIFI_PASS not defined. Check secrets.h."
#endif

// TLS: include mqtt_tls.h hanya jika USE_TLS aktif
#ifdef USE_TLS
  #if __has_include("mqtt_tls.h")
    #include "mqtt_tls.h"
  #elif __has_include("../common/mqtt_tls.h")
    #include "../common/mqtt_tls.h"
  #elif __has_include("common/mqtt_tls.h")
    #include "common/mqtt_tls.h"
  #else
    #error "mqtt_tls.h missing (diperlukan saat USE_TLS aktif)."
  #endif
#endif

// ============================================================================
//  WiFi & MQTT Config
// ============================================================================
const char* ssid     = WIFI_SSID;
const char* password = WIFI_PASS;

const char* mqtt_server = MQTT_HOST;

#ifdef USE_TLS
  #ifdef MQTT_PORT
    #undef MQTT_PORT
  #endif
  const uint16_t mqtt_port = 8883;   // TLS
  BearSSL::WiFiClientSecure espClient;
#else
  #ifdef MQTT_PORT
    #undef MQTT_PORT
  #endif
  const uint16_t mqtt_port = 1883;   // Plain (uji saja)
  WiFiClient espClient;
#endif

PubSubClient client(espClient);

const char* mqtt_topic_data    = "hs109rs/ats/data";
const char* mqtt_topic_command = "hs109rs/ats/command";
char device_name[16];

static const char* _HUB_NAME_VAL = HUB_NAME;
#undef HUB_NAME
const char* HUB_NAME  = _HUB_NAME_VAL;
const char* DEV_TYPE  = "ATS";
const char* mqtt_user = MQTT_USER;
const char* mqtt_pass = MQTT_PASS;

// ============================================================================
//  OLED
// ============================================================================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// ============================================================================
//  Timing & Cadence
// ============================================================================
const unsigned long STEADY_PUBLISH_INTERVAL_MS = 60000;
const unsigned long BURST_PUBLISH_INTERVAL_MS  = 2000;
const unsigned long BURST_DURATION_MS          = 60000;
const unsigned long MIN_PUBLISH_INTERVAL_MS    = 2000;
const unsigned long intervalConnected          = 500;
const unsigned long intervalDisconnected       = 2000;

// ============================================================================
//  Deadband
// ============================================================================
const double DEADBAND_PLN_V = 1.0;
const double DEADBAND_GEN_V = 1.0;
const double DEADBAND_AKI_V = 0.1;

// ============================================================================
//  State
// ============================================================================
unsigned long lastSerialPoll = 0;
unsigned long lastPublish    = 0;
unsigned long burstUntil     = 0;
unsigned long lastMqttAttempt  = 0;
unsigned long mqttRetryDelay   = 3000;
const unsigned long MQTT_RETRY_DELAY_MAX = 30000;
unsigned long lastWifiAttempt  = 0;
unsigned long wifiRetryDelay   = 3000;
const unsigned long WIFI_RETRY_MAX = 30000;
unsigned long lastMsg            = 0;

char   nowState[32]  = "";
bool   autoMode      = false;
bool   emergency     = false;
bool   isOledPresent = false;

double teganganPln    = 0;
double teganganGenset = 0;
double teganganAki    = 0;

bool isPlnOn    = false;
bool isGensetOn = false;
bool isAkiOn    = false;
bool isWarmup   = false;
bool isAlarm    = false;

char   lastPublishedState[32] = "";
bool   lastPublishedAutoMode  = false;
bool   lastPublishedEmergency = false;
bool   lastPublishedWarmup    = false;
bool   lastPublishedPlnRelay  = false;
bool   lastPublishedGenRelay  = false;
bool   lastPublishedAlarm     = false;
double lastPublishedPln       = -999.0;
double lastPublishedGenset    = -999.0;
double lastPublishedAki       = -999.0;
bool   hasPublishedOnce       = false;

unsigned long serialOverflowCount = 0;

// ============================================================================
//  Forward declarations
// ============================================================================
void setup_wifi();
void connectMQTT();
void processData(const char* msg);
bool publishData();
void checkAndPublishTelemetry(unsigned long now);

// ============================================================================
//  WiFi
// ============================================================================
void setup_wifi() {
  Serial.println();
  Serial.print("Connecting to ");
  Serial.println(ssid);
  WiFi.begin(ssid, password);
  lastWifiAttempt = millis();
}

// ============================================================================
//  MQTT Command Callback
// ============================================================================
void callback(char* topic, byte* payload, unsigned int length) {
  Serial.print("Pesan masuk [");
  Serial.print(topic);
  Serial.print("]");

  if (length >= 200) { Serial.println("Payload too large"); return; }

  char msg[200];
  memcpy(msg, payload, length);
  msg[length] = '\0';

  StaticJsonDocument<200> doc;
  if (deserializeJson(doc, msg)) return;

  if (strcmp(topic, mqtt_topic_command) == 0) {
    if (doc.containsKey("mode")) {
      const char* mode = doc["mode"];
      if (mode) {
        if (strcmp(mode, "auto")   == 0) Serial.println("<M,auto>");
        if (strcmp(mode, "manual") == 0) Serial.println("<M,manual>");
      }
    }
    if (doc.containsKey("start_genset")) {
      if (autoMode) { Serial.println("<SGM blocked autoMode=1>"); }
      else {
        const char* sg = doc["start_genset"];
        if (sg) {
          if (strcmp(sg, "on")  == 0) Serial.println("<SGM,on>");
          if (strcmp(sg, "off") == 0) Serial.println("<SGM,off>");
        }
      }
    }
    if (doc.containsKey("reset")) {
      const char* rst = doc["reset"];
      if (rst && strcmp(rst, "rst") == 0) Serial.println("<RST,rst>");
    }
    if (doc.containsKey("warmup")) {
      const char* wu = doc["warmup"];
      if (wu && strcmp(wu, "warmup") == 0) {
        if (!autoMode)   Serial.println("<WARMUP blocked autoMode=0>");
        else if (emergency) Serial.println("<WARMUP blocked emergency>");
        else                Serial.println("<W,warmup>");
      }
    }
  }
}

// ============================================================================
//  MQTT Connect (backoff)
// ============================================================================
void connectMQTT() {
  if (client.connected()) return;
  if (WiFi.status() != WL_CONNECTED) return;
  if (millis() - lastMqttAttempt < mqttRetryDelay) return;
  lastMqttAttempt = millis();

  Serial.print("Connecting to MQTT");
#ifdef USE_TLS
  Serial.print(" [TLS port 8883]");
#else
  Serial.print(" [PLAIN port 1883]");
#endif
  Serial.print("...");

  char clientId[32];
  String mac = WiFi.macAddress();
  snprintf(clientId, sizeof(clientId), "ESP-%s", mac.c_str());

  if (client.connect(clientId, mqtt_user, mqtt_pass)) {
    Serial.println("connected");
    client.subscribe(mqtt_topic_command);
    mqttRetryDelay = 3000;
  } else {
    Serial.print("failed, rc=");
    Serial.println(client.state());
    unsigned long next = mqttRetryDelay * 2;
    mqttRetryDelay = (next > MQTT_RETRY_DELAY_MAX) ? MQTT_RETRY_DELAY_MAX : next;
  }
}

// ============================================================================
//  Setup
// ============================================================================
void setup() {
  Serial.begin(9600);
  pinMode(13, OUTPUT);
  digitalWrite(13, LOW);

  Serial.println();
  Serial.println("============================");
#ifdef USE_TLS
  Serial.println("  WEMOS_ATS_TEST  [TLS ON]");
#else
  Serial.println("  WEMOS_ATS_TEST  [TLS OFF]");
#endif
  Serial.println("============================");

  String bootMac = WiFi.macAddress();
  snprintf(device_name, sizeof(device_name), "%s-%c%c%c%c", DEV_TYPE,
           bootMac[12], bootMac[13], bootMac[15], bootMac[16]);

  setup_wifi();

#ifdef USE_TLS
  mqttTlsConfigure(espClient);   // BearSSL public key pinning
#endif

  client.setServer(mqtt_server, mqtt_port);
  client.setSocketTimeout(5);
  client.setCallback(callback);
  client.setBufferSize(512);

  Wire.begin(D2, D1);
  Wire.beginTransmission(0x3C);
  if (Wire.endTransmission() == 0) isOledPresent = true;

  if (isOledPresent) {
    if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
      isOledPresent = false;
    } else {
      display.clearDisplay();
      display.setTextSize(1);
      display.setTextColor(SSD1306_WHITE);
      display.setCursor(0, 0);
#ifdef USE_TLS
      display.println("ATS TEST [TLS ON]");
#else
      display.println("ATS TEST [TLS OFF]");
#endif
      display.display();
    }
  }
}

// ============================================================================
//  Loop
// ============================================================================
void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWifiAttempt >= wifiRetryDelay) {
      lastWifiAttempt = millis();
      WiFi.begin(ssid, password);
      unsigned long next = wifiRetryDelay * 2;
      wifiRetryDelay = (next > WIFI_RETRY_MAX) ? WIFI_RETRY_MAX : next;
    }
  } else {
    wifiRetryDelay = 3000;
  }

  connectMQTT();
  if (client.connected()) client.loop();
  yield();

  unsigned long now = millis();

  unsigned long curInterval = client.connected() ? intervalConnected : intervalDisconnected;
  if (now - lastSerialPoll >= curInterval) {
    lastSerialPoll = now;
    Serial.println("<C,GET>");
  }

  static char buf[65];
  static uint8_t len = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '<') {
      len = 0;
      if (len < 64) buf[len++] = c;
      buf[len] = '\0';
    } else if (c == '>') {
      if (len < 64) buf[len++] = c;
      buf[len] = '\0';
      processData(buf);
      len = 0; buf[0] = '\0';
    } else {
      if (len < 64) { buf[len++] = c; buf[len] = '\0'; }
      else {
        serialOverflowCount++;
        len = 0; buf[0] = '\0';
      }
    }
  }

  checkAndPublishTelemetry(now);
}

// ============================================================================
//  Serial frame parser (identical to production)
// ============================================================================
void processData(const char* msg) {
  const char* comma = strchr(msg, ',');
  const char* end   = strchr(msg, '>');
  if (!comma || !end) return;

  int typeLen = comma - msg - 1;
  int dataLen = end - comma - 1;
  const char* type = msg + 1;
  const char* data = comma + 1;

  char tmp[32];
  int copyLen = dataLen < (int)sizeof(tmp)-1 ? dataLen : (int)sizeof(tmp)-1;
  memcpy(tmp, data, copyLen);
  tmp[copyLen] = '\0';

  if (typeLen==5 && strncmp(type,"STATE",5)==0)       { memcpy(nowState, tmp, copyLen+1); }
  else if (typeLen==3 && strncmp(type,"PLN",3)==0)    { teganganPln    = atof(tmp); }
  else if (typeLen==6 && strncmp(type,"GENSET",6)==0) { teganganGenset = atof(tmp); }
  else if (typeLen==3 && strncmp(type,"AKI",3)==0)    { teganganAki    = atof(tmp); }
  else if (typeLen==9 && (strncmp(type,"IS_PLN_ON",9)==0 || strncmp(type,"PLN_RELAY",9)==0))    { isPlnOn    = (tmp[0]=='1'); }
  else if (typeLen==12 && strncmp(type,"IS_GENSET_ON",12)==0)                                   { isGensetOn = (tmp[0]=='1'); }
  else if (typeLen==9  && strncmp(type,"GEN_RELAY",9)==0)                                        { isGensetOn = (tmp[0]=='1'); }
  else if (typeLen==9  && strncmp(type,"IS_AKI_ON",9)==0)  { isAkiOn  = (tmp[0]=='1'); }
  else if (typeLen==6  && strncmp(type,"WARMUP",6)==0)      { isWarmup = (tmp[0]=='1'); }
  else if (typeLen==5  && strncmp(type,"ALARM",5)==0)       { isAlarm  = (tmp[0]=='1'); }
  else if (typeLen==9  && strncmp(type,"AUTO_MODE",9)==0)   { autoMode  = (tmp[0]=='1'); }
  else if (typeLen==9  && strncmp(type,"EMERGENCY",9)==0)   { emergency = (tmp[0]=='1'); }
}

// ============================================================================
//  Publish (identical payload to production)
// ============================================================================
bool publishData() {
  if (!client.connected()) return false;

  StaticJsonDocument<512> doc;
  doc["HUB_NAME"] = HUB_NAME;
  doc["DEV_ID"]   = WiFi.macAddress();
  doc["DEV_NAME"] = device_name;
  doc["DEV_TYPE"] = DEV_TYPE;
  doc["STATE"]    = nowState;
  doc["PLN"]      = teganganPln;
  doc["GENSET"]   = teganganGenset;
  doc["AKI"]      = teganganAki;
  doc["PLN_RELAY"]  = (bool)isPlnOn;
  doc["GEN_RELAY"]  = (bool)isGensetOn;
  doc["ALARM"]      = (bool)isAlarm;
  doc["AUTO_MODE"]  = (bool)autoMode;
  doc["EMERGENCY"]  = (bool)emergency;
  doc["WARMUP"]     = (bool)isWarmup;
#ifdef USE_TLS
  doc["_tls"] = true;
#else
  doc["_tls"] = false;
#endif

  char buf[512];
  serializeJson(doc, buf);

  if (client.publish(mqtt_topic_data, buf)) {
    Serial.println(F("Publish Success"));
    lastPublish = millis();
    hasPublishedOnce = true;
    strncpy(lastPublishedState, nowState, sizeof(lastPublishedState)-1);
    lastPublishedAutoMode  = autoMode;
    lastPublishedEmergency = emergency;
    lastPublishedPlnRelay  = isPlnOn;
    lastPublishedGenRelay  = isGensetOn;
    lastPublishedAlarm     = isAlarm;
    lastPublishedWarmup    = isWarmup;
    lastPublishedPln       = teganganPln;
    lastPublishedGenset    = teganganGenset;
    lastPublishedAki       = teganganAki;
    return true;
  }
  Serial.println(F("Publish Failed"));
  return false;
}

// ============================================================================
//  Cadenced telemetry (identical logic to production)
// ============================================================================
void checkAndPublishTelemetry(unsigned long now) {
  if (!client.connected()) return;
  if (nowState[0] == '\0' && !hasPublishedOnce) return;

  bool stateChanged = false;
  if (hasPublishedOnce) {
    if (strncmp(nowState, lastPublishedState, sizeof(nowState)) != 0 ||
        autoMode  != lastPublishedAutoMode  ||
        emergency != lastPublishedEmergency ||
        isPlnOn   != lastPublishedPlnRelay  ||
        isGensetOn!= lastPublishedGenRelay  ||
        isAlarm   != lastPublishedAlarm     ||
        isWarmup  != lastPublishedWarmup) {
      stateChanged = true;
    }
  }

  if (stateChanged) {
    burstUntil = now + BURST_DURATION_MS;
    Serial.println(F("[ATS_TEST] State change — burst mode 60s"));
    publishData();
    return;
  }

  bool inBurst = (now < burstUntil);
  if (inBurst) {
    if (now - lastPublish >= BURST_PUBLISH_INTERVAL_MS) publishData();
    return;
  }

  bool minIntervalElapsed = (!hasPublishedOnce || (now - lastPublish >= MIN_PUBLISH_INTERVAL_MS));
  if (!minIntervalElapsed) return;

  bool heartbeatExpired  = (!hasPublishedOnce || (now - lastPublish >= STEADY_PUBLISH_INTERVAL_MS));
  bool deadbandExceeded  = (fabs(teganganPln    - lastPublishedPln)    >= DEADBAND_PLN_V ||
                            fabs(teganganGenset - lastPublishedGenset)  >= DEADBAND_GEN_V ||
                            fabs(teganganAki    - lastPublishedAki)     >= DEADBAND_AKI_V);

  if (heartbeatExpired || deadbandExceeded) publishData();
}
