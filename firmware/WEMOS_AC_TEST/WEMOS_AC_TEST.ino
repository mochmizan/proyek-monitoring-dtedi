// ============================================================================
// WEMOS_AC_TEST.ino — AC Node dengan TLS TOGGLE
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
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_SHT31.h>
#include <EEPROM.h>

#include <Arduino.h>
#include <IRremoteESP8266.h>
#include <IRsend.h>
#include <ir_Gree.h>

#include <ESP8266WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

// Secrets (gitignored)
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
//  OLED & Sensor
// ============================================================================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
Adafruit_SHT31 sht30 = Adafruit_SHT31();

const uint8_t OLED_CANDIDATES[] = {0x3C, 0x3D};
const uint8_t SHT_CANDIDATES[]  = {0x44, 0x45};
uint8_t detectedOledAddr = 0;
uint8_t detectedShtAddr  = 0;
bool isOledPresent = false;
bool isShtPresent  = false;

// ============================================================================
//  IR & Magnetic Sensor Pins
// ============================================================================
const uint16_t IR1_PIN  = D5;
const uint16_t IR2_PIN  = D6;
const uint16_t MAG1_PIN = D0;
const uint16_t MAG2_PIN = D7;

bool isAC1ON = false;
bool isAC2ON = false;

// ============================================================================
//  WiFi & MQTT Config
// ============================================================================
const char* NAMA_WIFI     = WIFI_SSID;
const char* NAMA_PASSWORD = WIFI_PASS;
const char* MQTT_IP       = MQTT_HOST;

#ifdef MQTT_PORT
#undef MQTT_PORT
#endif

#ifdef USE_TLS
  const uint16_t MQTT_PORT = 8883;   // TLS
  BearSSL::WiFiClientSecure wemosClient;
#else
  const uint16_t MQTT_PORT = 1883;   // Plain (uji saja)
  WiFiClient wemosClient;
#endif

PubSubClient client(wemosClient);

const char* DATA_TOPIC    = "hs109rs/ac/data";
const char* COMMAND_TOPIC = "hs109rs/ac/command";

char DEV_NAME[16];
const char* DEV_TYPE = "AC";

static const char* _HUB_NAME_VAL  = HUB_NAME;
static const char* _MQTT_USER_VAL = MQTT_USER;
static const char* _MQTT_PASS_VAL = MQTT_PASS;
#undef HUB_NAME
#undef MQTT_USER
#undef MQTT_PASS
const char* HUB_NAME  = _HUB_NAME_VAL;
const char* MQTT_USER = _MQTT_USER_VAL;
const char* MQTT_PASS = _MQTT_PASS_VAL;

// ============================================================================
//  Timing & Cadence
// ============================================================================
const unsigned long HEARTBEAT_INTERVAL_MS   = 120000;
const unsigned long MIN_PUBLISH_INTERVAL_MS = 5000;
const unsigned long OLED_INTERVAL_MS        = 1000;
const unsigned long SENSOR_INTERVAL_MS      = 2000;
const unsigned long WIFI_CONNECT_TIMEOUT_MS = 15000;

const float DEADBAND_TEMP  = 0.5f;
const float DEADBAND_HUMID = 2.0f;

unsigned long lastPublish    = 0;
unsigned long lastOLED       = 0;
unsigned long lastSensorRead = 0;

float lastPublishedTemp  = NAN;
float lastPublishedHumid = NAN;
bool  lastSensorError    = false;
bool  hasPublishedOnce   = false;

bool    lastPublishedAc1Power = false;
uint8_t lastPublishedAc1Temp  = 0;
bool    lastPublishedAc2Power = false;
uint8_t lastPublishedAc2Temp  = 0;

unsigned long mqttRetryDelay = 3000;
const unsigned long MQTT_RETRY_DELAY_MAX = 30000;
unsigned long lastMqttAttempt = 0;

float temperature = NAN;
float humidity    = NAN;

String mqttClientId;

IRGreeAC ac1(IR1_PIN);
IRGreeAC ac2(IR2_PIN);

const uint8_t EEPROM_MAGIC = 0xAC;

// ============================================================================
//  EEPROM State Persistence (identical to production)
// ============================================================================
void saveACStateToEEPROM(int unitIndex, IRGreeAC& ac) {
    EEPROM.write(0, EEPROM_MAGIC);
    int offset = (unitIndex == 1) ? 1 : 9;
    const uint8_t* raw = ac.getRaw();
    for (int i = 0; i < kGreeStateLength; i++) EEPROM.write(offset+i, raw[i]);
    EEPROM.commit();
}

void loadOrInitACStates() {
    if (EEPROM.read(0) == EEPROM_MAGIC) {
        uint8_t raw1[kGreeStateLength], raw2[kGreeStateLength];
        for (int i=0;i<kGreeStateLength;i++) { raw1[i]=EEPROM.read(1+i); raw2[i]=EEPROM.read(9+i); }
        ac1.setRaw(raw1); ac1.send();
        ac2.setRaw(raw2); ac2.send();
        Serial.println(F("EEPROM: AC states restored."));
    } else {
        ac1.off(); ac1.setMode(kGreeCool); ac1.setTemp(24); ac1.setFan(kGreeFanAuto); ac1.send();
        ac2.off(); ac2.setMode(kGreeCool); ac2.setTemp(24); ac2.setFan(kGreeFanAuto); ac2.send();
        saveACStateToEEPROM(1,ac1); saveACStateToEEPROM(2,ac2);
        Serial.println(F("EEPROM: Default baseline saved."));
    }
}

// ============================================================================
//  I2C Auto-Probe (identical to production)
// ============================================================================
void scanAndInitI2C() {
    Serial.println(F("--- [I2C Bus Diagnostics] ---"));
    for (uint8_t addr=1;addr<127;addr++) {
        Wire.beginTransmission(addr);
        if (Wire.endTransmission()==0) {
            Serial.printf("Found I2C at 0x%02X", addr);
            if (addr==0x3C||addr==0x3D) Serial.print(" (OLED)");
            if (addr==0x44||addr==0x45) Serial.print(" (SHT30)");
            Serial.println();
        }
    }

    for (size_t i=0;i<sizeof(OLED_CANDIDATES)/sizeof(OLED_CANDIDATES[0]);i++) {
        Wire.beginTransmission(OLED_CANDIDATES[i]);
        if (Wire.endTransmission()==0) {
            if (display.begin(SSD1306_SWITCHCAPVCC, OLED_CANDIDATES[i])) {
                isOledPresent=true; detectedOledAddr=OLED_CANDIDATES[i];
                Serial.printf("[OLED] Init OK at 0x%02X\n", OLED_CANDIDATES[i]);
                break;
            }
        }
    }

    for (size_t i=0;i<sizeof(SHT_CANDIDATES)/sizeof(SHT_CANDIDATES[0]);i++) {
        Wire.beginTransmission(SHT_CANDIDATES[i]);
        if (Wire.endTransmission()==0) {
            if (sht30.begin(SHT_CANDIDATES[i])) {
                isShtPresent=true; detectedShtAddr=SHT_CANDIDATES[i];
                Serial.printf("[SHT30] Init OK at 0x%02X\n", SHT_CANDIDATES[i]);
                break;
            }
        }
    }

    if (isOledPresent) {
        display.clearDisplay();
        display.setTextColor(SSD1306_WHITE);
        display.setTextSize(1);
        display.setCursor(0,0);
#ifdef USE_TLS
        display.println("AC TEST [TLS ON]");
#else
        display.println("AC TEST [TLS OFF]");
#endif
        display.printf("OLED: 0x%02X [OK]\n", detectedOledAddr);
        display.printf("SHT:  %s\n", isShtPresent ? "OK" : "FAIL");
        display.display();
        delay(1000);
    }
}

// ============================================================================
//  WiFi Connect
// ============================================================================
void connect_wifi() {
    if (WiFi.status()==WL_CONNECTED) return;
    Serial.print(F("Connecting to ")); Serial.println(NAMA_WIFI);
    WiFi.mode(WIFI_STA);
    WiFi.begin(NAMA_WIFI, NAMA_PASSWORD);
    unsigned long start=millis();
    while (WiFi.status()!=WL_CONNECTED) {
        if (millis()-start>WIFI_CONNECT_TIMEOUT_MS) { Serial.println(F("WiFi timeout")); return; }
        delay(250); Serial.print(F("."));
    }
    Serial.println(F("\nWiFi connected")); Serial.println(WiFi.localIP());
}

// ============================================================================
//  MQTT Connect (backoff)
// ============================================================================
void connect_mqtt() {
    if (client.connected()) return;
    if (WiFi.status()!=WL_CONNECTED) return;
    if (millis()-lastMqttAttempt < mqttRetryDelay) return;
    lastMqttAttempt = millis();

    Serial.print(F("[MQTT] connecting"));
#ifdef USE_TLS
    Serial.print(F(" [TLS 8883]"));
#else
    Serial.print(F(" [PLAIN 1883]"));
#endif
    Serial.print(F("... "));

    if (client.connect(mqttClientId.c_str(), MQTT_USER, MQTT_PASS)) {
        client.subscribe(COMMAND_TOPIC);
        Serial.println(F("connected"));
        mqttRetryDelay = 3000;
    } else {
        Serial.print(F("failed rc=")); Serial.println(client.state());
        mqttRetryDelay = min(mqttRetryDelay*2, MQTT_RETRY_DELAY_MAX);
    }
}

// ============================================================================
//  Publish AC Status (identical payload to production, adds _tls flag for test)
// ============================================================================
bool publishACStatus(const IRGreeAC* ac1_inst, const IRGreeAC* ac2_inst) {
    if (!client.connected()) return false;

    StaticJsonDocument<256> doc;
    doc["HUB_NAME"]  = HUB_NAME;
    doc["DEV_ID"]    = WiFi.macAddress();
    doc["DEV_NAME"]  = DEV_NAME;
    doc["DEV_TYPE"]  = DEV_TYPE;
    doc["AC1_POWER"] = ac1_inst->getPower() ? "ON" : "OFF";
    doc["AC1_TEMP"]  = ac1_inst->getTemp();
    doc["AC2_POWER"] = ac2_inst->getPower() ? "ON" : "OFF";
    doc["AC2_TEMP"]  = ac2_inst->getTemp();
    doc["IS_AC1_ON"] = isAC1ON ? "ON" : "OFF";
    doc["IS_AC2_ON"] = isAC2ON ? "ON" : "OFF";

    bool sensorError = (!isShtPresent || isnan(temperature) || isnan(humidity));
    if (sensorError) { doc["TEMP"]=nullptr; doc["HUMID"]=nullptr; doc["STATUS"]="SENSOR_ERROR"; }
    else             { doc["TEMP"]=serialized(String(temperature,1)); doc["HUMID"]=serialized(String(humidity,1)); doc["STATUS"]="OK"; }

#ifdef USE_TLS
    doc["_tls"] = true;
#else
    doc["_tls"] = false;
#endif

    char buf[256];
    serializeJson(doc, buf, sizeof(buf));

    if (client.publish(DATA_TOPIC, buf)) {
        Serial.print(F("[PUB] ")); Serial.println(buf);
        lastPublish=millis(); hasPublishedOnce=true;
        lastPublishedTemp=temperature; lastPublishedHumid=humidity;
        lastSensorError=sensorError;
        lastPublishedAc1Power=ac1_inst->getPower(); lastPublishedAc1Temp=ac1_inst->getTemp();
        lastPublishedAc2Power=ac2_inst->getPower(); lastPublishedAc2Temp=ac2_inst->getTemp();
        return true;
    }
    Serial.println(F("Publish Failed"));
    return false;
}

// ============================================================================
//  MQTT Command Callback (identical to production)
// ============================================================================
void callback(char* topic, byte* payload, unsigned int length) {
    if (strcmp(topic, COMMAND_TOPIC)!=0) return;
    char msg[256];
    if (length>=sizeof(msg)) return;
    memcpy(msg,payload,length); msg[length]='\0';
    StaticJsonDocument<256> doc;
    if (deserializeJson(doc,msg)) return;

    const char* target=doc["target"]; const char* action=doc["action"];
    IRGreeAC* ac=NULL; int unitIndex=0;
    if (target) {
        if (strcmp(target,"AC1")==0) { ac=&ac1; unitIndex=1; }
        if (strcmp(target,"AC2")==0) { ac=&ac2; unitIndex=2; }
    }
    if (!ac) return;

    if (action) {
        if (strcmp(action,"ON")==0)       ac->on();
        else if (strcmp(action,"OFF")==0) ac->off();
        else if (strcmp(action,"SET_TEMP")==0) {
            int temp=doc["temp"]|24;
            if (temp>=16&&temp<=30) ac->setTemp(temp);
        }
        ac->send();
        saveACStateToEEPROM(unitIndex,*ac);
        Serial.printf("MQTT cmd AC%d: %s\n",unitIndex,action);
        publishACStatus(&ac1,&ac2);
    }
}

// ============================================================================
//  Serial CLI (identical to production)
// ============================================================================
void processSerialCommand(String cmd) {
    cmd.trim(); cmd.toUpperCase();
    IRGreeAC* ac=NULL; int unitIndex=0;
    if      (cmd.startsWith("AC1")) { ac=&ac1; unitIndex=1; cmd=cmd.substring(3); }
    else if (cmd.startsWith("AC2")) { ac=&ac2; unitIndex=2; cmd=cmd.substring(3); }
    else { Serial.println(F("Format: AC1/AC2 ON|OFF|TEMP <val>")); return; }
    cmd.trim();
    if      (cmd=="ON")               ac->on();
    else if (cmd=="OFF")              ac->off();
    else if (cmd.startsWith("TEMP")) {
        int temp=cmd.substring(4).toInt();
        if (temp<16||temp>30) { Serial.println(F("Temp 16-30")); return; }
        ac->setTemp(temp);
    } else { Serial.println(F("Unknown cmd")); return; }
    ac->send(); saveACStateToEEPROM(unitIndex,*ac);
    Serial.printf("Serial cmd AC%d\n",unitIndex);
    publishACStatus(&ac1,&ac2);
}

// ============================================================================
//  Setup
// ============================================================================
void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println();
    Serial.println("============================");
#ifdef USE_TLS
    Serial.println("  WEMOS_AC_TEST  [TLS ON]");
#else
    Serial.println("  WEMOS_AC_TEST  [TLS OFF]");
#endif
    Serial.println("============================");

    EEPROM.begin(32);
    Wire.begin(D2,D1);
    Wire.setClock(100000);
    pinMode(MAG1_PIN,INPUT);
    pinMode(MAG2_PIN,INPUT);
    isAC1ON=digitalRead(MAG1_PIN);
    isAC2ON=digitalRead(MAG2_PIN);

    scanAndInitI2C();

    if (isShtPresent) { temperature=sht30.readTemperature(); humidity=sht30.readHumidity(); }
    lastSensorError=(!isShtPresent||isnan(temperature)||isnan(humidity));

    String bootMac=WiFi.macAddress();
    snprintf(DEV_NAME,sizeof(DEV_NAME),"%s-%c%c%c%c",DEV_TYPE,bootMac[12],bootMac[13],bootMac[15],bootMac[16]);
    mqttClientId=String(DEV_NAME)+"-"+WiFi.macAddress();

    connect_wifi();

#ifdef USE_TLS
    mqttTlsConfigure(wemosClient);   // BearSSL public key pinning
#endif

    client.setServer(MQTT_IP, MQTT_PORT);
    client.setCallback(callback);
    client.setKeepAlive(30);
    client.setSocketTimeout(5);

    ac1.begin(); ac2.begin();
    loadOrInitACStates();

    Serial.println(F("========== COMMAND =========="));
    Serial.println(F("AC1 ON / AC1 OFF / AC1 TEMP 24"));
    Serial.println(F("AC2 ON / AC2 OFF / AC2 TEMP 24"));
    Serial.println(F("============================="));
}

// ============================================================================
//  Loop
// ============================================================================
void loop() {
    connect_wifi();
    connect_mqtt();
    client.loop();

    unsigned long now=millis();

    bool newAC1=digitalRead(MAG1_PIN), newAC2=digitalRead(MAG2_PIN);
    bool acStatusChanged=(newAC1!=isAC1ON)||(newAC2!=isAC2ON);
    isAC1ON=newAC1; isAC2ON=newAC2;

    if (now-lastSensorRead>=SENSOR_INTERVAL_MS) {
        lastSensorRead=now;
        if (isShtPresent) {
            float t=sht30.readTemperature(), h=sht30.readHumidity();
            if (!isnan(t)&&!isnan(h)) { temperature=t; humidity=h; }
            else { temperature=NAN; humidity=NAN; }
        }
    }

    bool sensorError=(isnan(temperature)||isnan(humidity)||!isShtPresent);

    if (isOledPresent&&(now-lastOLED>=OLED_INTERVAL_MS)) {
        lastOLED=now;
        display.clearDisplay();
        display.setTextColor(SSD1306_WHITE);
        if (WiFi.status()!=WL_CONNECTED) {
            display.setTextSize(1); display.setCursor(0,0); display.println("WiFi Connecting"); display.display();
        } else if (!client.connected()) {
            display.setTextSize(1); display.setCursor(0,0);
#ifdef USE_TLS
            display.println("MQTT[TLS] Connecting");
#else
            display.println("MQTT[PLAIN] Conn...");
#endif
            display.display();
        } else if (sensorError) {
            display.setTextSize(2); display.setCursor(0,20); display.println("Sensor"); display.println("Error"); display.display();
        } else {
            display.setTextSize(1); display.setCursor(0,0); display.println("AC Node Monitor");
            display.drawLine(0,10,128,10,SSD1306_WHITE);
            display.setTextSize(2); display.setCursor(0,18);
            display.print("T:"); display.print(temperature,1); display.println("C");
            display.setCursor(0,45);
            display.print("H:"); display.print(humidity,1); display.println("%");
            display.display();
        }
    } else if (!isOledPresent&&(now-lastOLED>=OLED_INTERVAL_MS)) {
        lastOLED=now;
        if (!sensorError) {
            Serial.printf("T: %.1f C  H: %.1f %%\n", temperature, humidity);
        }
    }

    bool sensorStatusChanged=(sensorError!=lastSensorError);
    bool minIntervalElapsed=(!hasPublishedOnce||(now-lastPublish>=MIN_PUBLISH_INTERVAL_MS));
    bool heartbeatExpired=(!hasPublishedOnce||(now-lastPublish>=HEARTBEAT_INTERVAL_MS));
    bool deadbandExceeded=false;
    if (!sensorError&&!isnan(lastPublishedTemp)&&!isnan(lastPublishedHumid)) {
        if (fabs(temperature-lastPublishedTemp)>=DEADBAND_TEMP||fabs(humidity-lastPublishedHumid)>=DEADBAND_HUMID)
            deadbandExceeded=true;
    } else if (!sensorError) { deadbandExceeded=true; }

    if ((minIntervalElapsed&&(heartbeatExpired||sensorStatusChanged||deadbandExceeded))||acStatusChanged) {
        if (client.connected()) publishACStatus(&ac1,&ac2);
    }

    if (Serial.available()) {
        String cmd=Serial.readStringUntil('\n');
        processSerialCommand(cmd);
    }
}
