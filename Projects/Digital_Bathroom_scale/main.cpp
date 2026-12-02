// EE470 Smart Pet Feeding | Taine Harrison and Steve Gutierrez
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <LittleFS.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <HX711.h>
#include <ArduinoJson.h>
#include <time.h>
extern "C" {
#include <user_interface.h>
}
#include "settings.h"
#include "Session.h"
#include "PowerButton.h"
#include "server_ca.h"
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

HX711 scale;
Adafruit_SSD1306 oled(128, OLED_HEIGHT, &Wire, -1);
FeedingSession session;
PowerButton powerButton;
bool systemEnabled=true;
bool fsReady=false, oledReady=false, calibrated=false;
uint32_t nextSequence=1;
long tareOffset=0, latestRaw=0;
float scaleFactor=1, stableFood=0, samples[8]={0};
float currentFood=0;
bool currentWeightValid=false;
uint32_t currentWeightAt=0;
size_t sampleIndex=0, sampleCount=0;
uint32_t stableAt=0, rawAt=0;
bool weightStable=false, presence=false, rawPresence=false;
uint32_t presenceChanged=0;
bool refillPending=false, redOn=false;
bool buttonRaw=HIGH, buttonStable=HIGH, buttonArmed=false;
uint32_t buttonChanged=0, refillRequested=0;
String operation="STARTING";
float lastAte=0;
#ifdef SIMULATED_SCALE
float simulatedWeight=100;
#endif

bool atomic_json(const char *path, const JsonDocument &doc) {
    if(!fsReady)return false;
    const String temporary=String(path)+".tmp";
    File file=LittleFS.open(temporary,"w");
    if(!file)return false;
    const size_t written=serializeJson(doc,file);file.flush();file.close();
    if(!written || written!=measureJson(doc)){LittleFS.remove(temporary);return false;}
    // LittleFS rename atomically replaces the destination on this core.
    return LittleFS.rename(temporary,path);
}

void reset_weight_filter() {
    sampleCount=sampleIndex=0;
    weightStable=false;
    currentWeightValid=false;
    session.cancel();
}

void IRAM_ATTR on_power_button_change() {
    // Only capture input here; Wi-Fi, display and scale work stays in loop().
    powerButton.edge(digitalRead(POWER_BUTTON_PIN)==LOW,millis());
}

void set_system_enabled(bool enabled) {
    if(enabled==systemEnabled)return;
    systemEnabled=enabled;
    reset_weight_filter();
    rawAt=0;
    refillPending=false;
    buttonArmed=false;
    buttonRaw=buttonStable=digitalRead(REFILL_PIN);
    buttonChanged=millis();
    rawPresence=digitalRead(IR_PIN)==(IR_ACTIVE_LOW?LOW:HIGH);
    presence=rawPresence;
    presenceChanged=millis();
    redOn=false;
    digitalWrite(RED_LED_PIN,LOW);

    if(enabled){
#ifndef SIMULATED_SCALE
        scale.power_up();
#endif
        operation=calibrated?"READY":"SCALE SETUP";
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
        Serial.println("System ON: monitoring resumed with a fresh baseline.");
    }else{
#ifndef SIMULATED_SCALE
        scale.power_down();
#endif
        operation="OFF";
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false);
        WiFi.mode(WIFI_OFF);
        Serial.println("System OFF: monitoring and uploads stopped; USB power remains.");
    }
}

void handle_power_button() {
    noInterrupts();
    const uint8_t presses=powerButton.take(millis());
    interrupts();
    for(uint8_t i=0;i<presses;i++)set_system_enabled(!systemEnabled);
}

bool save_calibration() {
    StaticJsonDocument<192> doc;doc["offset"]=tareOffset;doc["factor"]=scaleFactor;
    return atomic_json("/calibration.json",doc);
}

void load_calibration() {
    File file=LittleFS.open("/calibration.json","r");if(!file)return;
    StaticJsonDocument<192> doc;
    if(!deserializeJson(doc,file) && doc["offset"].is<long>() && doc["factor"].is<float>()) {
        tareOffset=doc["offset"];scaleFactor=doc["factor"];
        calibrated=isfinite(scaleFactor)&&fabs(scaleFactor)>0.00001f;
    }
    file.close();
}

void read_weight() {
    if(!systemEnabled)return;
    const uint32_t now=millis();
#ifdef SIMULATED_SCALE
    if(now-rawAt<100)return;
    latestRaw=long(simulatedWeight*1000);rawAt=now;
    const float grams=simulatedWeight;
#else
    if(!scale.is_ready())return;
    latestRaw=scale.read();rawAt=now;
    if(!calibrated){currentWeightValid=false;return;}
    const float grams=(latestRaw-tareOffset)/scaleFactor;
#endif
    if(!isfinite(grams)||grams < -50 || grams>100000){
        weightStable=false;currentWeightValid=false;return;
    }
    samples[sampleIndex]=grams;sampleIndex=(sampleIndex+1)%8;
    if(sampleCount<8)sampleCount++;
    float lo=samples[0],hi=samples[0],total=0;
    for(size_t i=0;i<sampleCount;i++){
        const float value=samples[i];
        lo=min(lo,value);hi=max(hi,value);total+=value;
    }
    // Live display weight changes even while the bowl is settling.
    currentFood=max(0.0f,total/sampleCount);
    currentWeightAt=now;
    currentWeightValid=true;
    // Event detection and the empty LED still require stable measurements.
    weightStable=sampleCount==8 && hi-lo<=STABLE_RANGE_G;
    if(weightStable){stableFood=currentFood;stableAt=now;}
}

bool stable_recent() {
    return calibrated && sampleCount==8 && millis()-stableAt<=STABLE_FRESH_MS && millis()-rawAt<1000;
}

void read_presence() {
    if(!systemEnabled)return;
    const uint32_t now=millis();
    const bool reading=digitalRead(IR_PIN)==(IR_ACTIVE_LOW?LOW:HIGH);
    if(reading!=rawPresence){rawPresence=reading;presenceChanged=now;}
    if(now-presenceChanged>=100)presence=rawPresence;
}

size_t queue_count() {
    size_t count=0;Dir dir=LittleFS.openDir("/outbox");
    while(dir.next())if(dir.fileName().endsWith(".json"))count++;
    return count;
}

bool queue_event(float duration, float grams, int code) {
    if(!systemEnabled)return false;
    if(!fsReady || queue_count()>=MAX_QUEUED_EVENTS){operation="QUEUE FULL";Serial.println("Event NOT saved: outbox unavailable/full.");return false;}
    char key[40];
    snprintf(key,sizeof(key),"%08lx%08lx%08lx%08lx",(unsigned long)ESP.getChipId(),(unsigned long)os_random(),(unsigned long)os_random(),(unsigned long)os_random());
    StaticJsonDocument<320> doc;doc["key"]=key;
    JsonObject event=doc.createNestedObject("event");
    event["duration_s"]=roundf(duration*1000)/1000;event["ATE_g"]=roundf(grams*1000)/1000;event["code"]=code;
    // Persist the sequence BEFORE the event. Gaps after a power cut are harmless.
    StaticJsonDocument<64> sequence;sequence["next"]=nextSequence+1;
    if(!atomic_json("/sequence.json",sequence)){operation="SAVE ERROR";return false;}
    char filename[40];snprintf(filename,sizeof(filename),"/outbox/%010lu.json",(unsigned long)nextSequence++);
    const String path=filename;
    if(!atomic_json(path.c_str(),doc)){operation="SAVE ERROR";return false;}
    Serial.printf("Queued: <%.3f, %.3f, %d>\n",duration,grams,code);
    return true;
}

void handle_refill() {
    if(!systemEnabled)return;
    const uint32_t now=millis();const bool reading=digitalRead(REFILL_PIN);
    if(reading!=buttonRaw){buttonRaw=reading;buttonChanged=now;}
    if(now-buttonChanged>=40 && buttonStable!=buttonRaw){
        buttonStable=buttonRaw;
        if(buttonStable==HIGH)buttonArmed=true;
        if(buttonStable==LOW && buttonArmed){
            buttonArmed=false;refillPending=true;refillRequested=now;session.cancel();operation="WAIT STABLE";
        }
    }
    // Releasing a button already held at boot arms it without inventing a refill.
    if(buttonStable==HIGH && reading==HIGH && now-buttonChanged>=40)buttonArmed=true;
    if(!refillPending)return;
    if(now-refillRequested>15000){refillPending=false;operation="REFILL RETRY";return;}
    if(!presence && weightStable && stable_recent() && now-refillRequested>=1000){
        if(queue_event(-1,stableFood,-1))operation="REFILL";
        refillPending=false;session.cancel();
    }
}

void detect_session() {
    if(!systemEnabled)return;
    FeedingResult result;
    const bool ready=stable_recent()&&(session.state==FeedingSession::IDLE||weightStable);
    if(session.tick(millis(),presence,ready,stableFood,stableAt,
        refillPending || buttonStable==LOW,MIN_EAT_G,INACTIVITY_MS,
        SESSION_SETTLE_TIMEOUT_MS,MAX_SESSION_MS,result)){
        if(queue_event(result.duration_s,result.grams,1)){lastAte=result.grams;operation="ATE";}
    }
}

void check_warning() {
    if(!systemEnabled){digitalWrite(RED_LED_PIN,LOW);return;}
    if(weightStable && stable_recent()){
        if(stableFood<=EMPTY_ON_G)redOn=true;
        else if(stableFood>=EMPTY_OFF_G)redOn=false;
    }
    digitalWrite(RED_LED_PIN,redOn?HIGH:LOW);
}

void update_oled() {
    static uint32_t last=0;
    const uint32_t now=millis();
    if(!oledReady||now-last<250)return;
    last=now;

    const bool fresh=systemEnabled && calibrated && currentWeightValid && now-currentWeightAt<1000;
    String shown=operation;
    if(!systemEnabled)shown="OFF";
    else if(!fsReady)shown="FS ERROR";
    else if(!calibrated)shown="SETUP";
    else if(!fresh)shown="CHECK SCALE";
    else if(redOn)shown="NO FOOD";
    else if(operation=="ATE")shown="ATE "+String(lastAte,1)+"g";

    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextWrap(false);

    // Line 1: most recent operation, including grams consumed for ATE.
    oled.setTextSize(shown.length()>10?1:2);
    oled.setCursor(0,0);
    oled.print(shown);

    // Line 2: current food weight after the empty-bowl tare.
    oled.setTextSize(2);
    oled.setCursor(0,OLED_HEIGHT>=48?24:16);
    if(fresh)oled.printf("%.1f g",currentFood);
    else oled.print("--.- g");

    if(OLED_HEIGHT>=64){
        oled.setTextSize(1);
        oled.setCursor(0,48);
        if(!systemEnabled)oled.print("MONITORING OFF");
        else{
#ifdef SIMULATED_SCALE
            oled.print("SIMULATED SCALE");
#else
            oled.print(presence?"PET NEAR":"FOOD WEIGHT");
#endif
        }
        oled.setCursor(0,56);
        if(!systemEnabled)oled.print("Press ON/OFF");
        else oled.printf("WiFi %s  %s",WiFi.status()==WL_CONNECTED?"OK":"--",
            !fresh?"NO WEIGHT":weightStable?"STABLE":"SETTLING");
    }
    oled.display();
}

void check_wifi() {
    if(!systemEnabled)return;
    static uint32_t last=0;
    if(WiFi.status()==WL_CONNECTED)return;
    if(millis()-last<15000)return;
    last=millis();
    WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
}

void send_record() {
    if(!systemEnabled)return;
    static uint32_t lastTry=0;static bool attempted=false;
    if(!fsReady||presence||session.busy()||refillPending||WiFi.status()!=WL_CONNECTED)return;
    if(attempted && millis()-lastTry<10000)return;
    // Valid time is required for certificate validation. Event timestamps still come from PHP.
    if(time(nullptr)<1700000000)return;
    Dir dir=LittleFS.openDir("/outbox");String path;
    while(dir.next()){
        // LittleFS Dir.fileName() returns the basename, not the directory path.
        const String candidate=String("/outbox/")+dir.fileName();
        if(candidate.endsWith(".json")&&(path.isEmpty()||candidate<path))path=candidate;
    }
    if(path.isEmpty())return;
    attempted=true;lastTry=millis();
    File file=LittleFS.open(path,"r");StaticJsonDocument<384> doc;
    if(!file||deserializeJson(doc,file)){file.close();operation="QUEUE ERROR";return;}file.close();
    BearSSL::WiFiClientSecure client;BearSSL::X509List root(SERVER_ROOT_CA);
    client.setTrustAnchors(&root);client.setTimeout(5000);
    HTTPClient http;http.setTimeout(5000);
    if(!http.begin(client,EVENT_URL))return;
    http.addHeader("Content-Type","application/json");http.addHeader("X-Device-Token",DEVICE_TOKEN);
    http.addHeader("Idempotency-Key",doc["key"].as<String>());
    String payload;serializeJson(doc["event"],payload);
    const int status=http.POST(payload);
    if(status==200||status==201){
        StaticJsonDocument<768> response;
        if(!deserializeJson(response,http.getString())){
            const String result=response["status"]|"";
            if((result=="stored"||result=="duplicate") &&
                response["event"]["code"].as<int>()==doc["event"]["code"].as<int>() &&
                fabs(response["event"]["ATE_g"].as<float>()-doc["event"]["ATE_g"].as<float>())<0.0011f &&
                fabs(response["event"]["duration_s"].as<float>()-doc["event"]["duration_s"].as<float>())<0.0011f){
                LittleFS.remove(path);Serial.println("Server confirmed event.");
            }
        }
    }else Serial.printf("Upload deferred, HTTP %d. Same event key retained.\n",status);
    http.end();
    // Do not use sensor samples that became stale while TLS/HTTP was running.
    reset_weight_filter();
}

void serial_commands() {
    static String line;
    while(Serial.available()){
        const char c=Serial.read();
        if(c=='\r')continue;
        if(c!='\n'){if(line.length()<80)line+=c;continue;}
        line.trim();
        if(!systemEnabled && line!="s"){
            if(!line.isEmpty())Serial.println("System OFF. Press ON/OFF to resume.");
            line="";continue;
        }
#ifdef SIMULATED_SCALE
        if(line.startsWith("w ")){simulatedWeight=line.substring(2).toFloat();Serial.printf("SIM weight %.1f g\n",simulatedWeight);}
#else
        if(line=="t" && rawAt && millis()-rawAt<1000){
            // Empty bowl must be present. Never tare automatically at startup.
            tareOffset=latestRaw;calibrated=false;reset_weight_filter();operation="CALIBRATE";
            Serial.println("Tare captured. Add known mass, wait, then c <grams>.");
        }else if(line.startsWith("c ") && rawAt && millis()-rawAt<1000){
            const float known=line.substring(2).toFloat();
            if(known>0 && known<=100000 && latestRaw!=tareOffset){
                const float candidate=(latestRaw-tareOffset)/known;
                const float previous=scaleFactor;scaleFactor=candidate;
                if(save_calibration()){calibrated=true;operation="READY";reset_weight_filter();Serial.printf("Saved %.6f raw counts/gram, offset %ld.\n",scaleFactor,tareOffset);}
                else{scaleFactor=previous;operation="SAVE ERROR";}
            }
        }
#endif
        if(line=="s")Serial.printf("enabled=%d raw=%ld calibrated=%d stable=%d food=%.3f present=%d state=%d queue=%u\n",systemEnabled,latestRaw,calibrated,weightStable,stableFood,presence,session.state,fsReady?unsigned(queue_count()):0);
        line="";
    }
}

void setup() {
    Serial.begin(115200);Serial.println("\nSmart Pet Feeding: s=status; t=empty-bowl tare; c 100=calibrate 100 g.");
    pinMode(IR_PIN,INPUT);pinMode(REFILL_PIN,INPUT_PULLUP);pinMode(RED_LED_PIN,OUTPUT);digitalWrite(RED_LED_PIN,LOW);
    pinMode(POWER_BUTTON_PIN,INPUT_PULLUP);
    powerButton.reset(digitalRead(POWER_BUTTON_PIN)==LOW,millis());
    attachInterrupt(digitalPinToInterrupt(POWER_BUTTON_PIN),on_power_button_change,CHANGE);
    // Avoid formatting flash automatically: a reboot must preserve queued events.
    LittleFSConfig config;config.setAutoFormat(false);LittleFS.setConfig(config);
    fsReady=LittleFS.begin();
    if(fsReady){
        LittleFS.mkdir("/outbox");load_calibration();
        File seq=LittleFS.open("/sequence.json","r");StaticJsonDocument<64> seqDoc;
        if(seq&&!deserializeJson(seqDoc,seq))nextSequence=seqDoc["next"]|1U;
        seq.close();
    }
    else Serial.println("LittleFS not mounted. Initial setup: upload an empty filesystem once; see README.");
#ifdef SIMULATED_SCALE
    calibrated=true;Serial.println("SIMULATED SCALE BUILD: w 100 sets 100 g. Not calibration evidence.");
#endif
    scale.begin(HX_DATA,HX_CLOCK);
    Wire.begin(OLED_SDA,OLED_SCL);Wire.setClock(100000);
    // Wire was initialized above with the chosen OLED pins.
    oledReady=oled.begin(SSD1306_SWITCHCAPVCC,OLED_ADDRESS,true,false);
    WiFi.persistent(false);WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);WiFi.begin(WIFI_SSID,WIFI_PASSWORD);
    configTime(0,0,"pool.ntp.org","time.nist.gov");
    operation=calibrated?"READY":"SCALE SETUP";
}

void loop() {
    handle_power_button();
    serial_commands();
    if(!systemEnabled){update_oled();delay(5);return;}
    read_weight();read_presence();handle_refill();detect_session();
    check_warning();update_oled();check_wifi();send_record();yield();
}
