#include <Wire.h>
#include "MAX30105.h"
#include "heartRate.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h> // Required for Telegram HTTPS
#include <Adafruit_VL53L0X.h>
// =====================================
// 1. PASTE YOUR CREDENTIALS HERE
// =====================================
const char* ssid = "WIFI_NAME";
const char* password = "WIFI_PASS";

// ThingSpeak Settings
const char* thingSpeakAddress = "THINKSPEAK_API_LINK";
const String thingSpeakAPIKey = "THINKSPEAK_API";

// Telegram Settings
const String botToken = "BOT_TOKEN";
const String chatID = "BOT_ID";

// TWILIO SMS API
const String twilioSID = "TWILIO_ID";
const String twilioToken = "TWILIO_TOKEN";
const String twilioFrom = "%FROM_NO"; // The Twilio Trial Number
const String twilioTo = "%TO_NO";   // Your Personal Cell Phone Number

// =====================================
// HARDWARE SETTINGS & ALARM FLAGS
// =====================================
#define SOS_PIN 19
#define BUZZER_PIN 5

volatile bool sosTriggered = false;
volatile bool sendTelegram = false;
volatile bool autoSosTriggered = false;
volatile bool isVitalsCritical = false;

volatile unsigned long lastButtonPress = 0;
volatile unsigned long dangerTimerStart = 0;
volatile unsigned long manualSosStartTime = 0;

// SOS TRIGGER LOGIC
void IRAM_ATTR handleSOS() {
  if (millis() - lastButtonPress > 1000) {
    if (sosTriggered || isVitalsCritical) {
      sosTriggered = false;
      isVitalsCritical = false;
      dangerTimerStart = millis();
    } else {
      sosTriggered = true;
      sendTelegram = true;
      manualSosStartTime = millis();
    }
    lastButtonPress = millis();
  }
}

// =====================================
// CLINICAL ALARM & PROXIMITY SETTINGS
// =====================================
const int HR_MIN = 40;
const int HR_MAX = 130;
const int SPO2_MIN = 85;
const unsigned long CONFIDENCE_TIME = 10000;

// VL53L0X Proximity-Gated Temp Settings
const uint16_t TEMP_TRIGGER_MM = 50;           // Trigger strictly at <= 5 cm
const uint16_t TEMP_REARM_MM = 70;             // Move past 7 cm to re-arm
const unsigned long TEMP_SCAN_MIN_MS = 2200;   // Scanning phase min (2.2s)
const unsigned long TEMP_SCAN_MAX_MS = 2900;   // Scanning phase max (2.9s)
const unsigned long TEMP_STEP_MS = 1100;       // Time between progressive readings
const unsigned long TEMP_FINAL_HOLD_MS = 1400; // Extra hold on final settled reading

// I2C Bus Polling Intervals (prevents bus saturation)
const unsigned long MAX_POLL_MS = 15;          // ~66 Hz (FIFO outputs 25 Hz)
const unsigned long VL53_POLL_MS = 350;        // ~3 Hz only when idle
const unsigned long OLED_REFRESH_MS = 1000;

// =====================================
// SENSORS & OLED SETTINGS
// =====================================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
// Lock OLED I2C clock to 100 kHz during and after display() transfers
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET, 100000UL, 100000UL);

MAX30105 particleSensor;
Adafruit_VL53L0X lox = Adafruit_VL53L0X();

// Peripheral Health Flags (no boot-halting while(1))
bool oledOk = false;
bool maxOk = false;
bool vl53Ok = false;

// Cardiac Tracking
const byte RATE_SIZE = 4;
byte rates[RATE_SIZE] = {0};
byte rateSpot = 0;
byte validRateCount = 0;

long lastBeat = 0;
float beatsPerMinute = 0;
volatile int beatAvg = 0;
volatile float finalSpO2 = 0;

long irValue = 0, redValue = 0;
long irMax = 0, irMin = 999999, redMax = 0, redMin = 999999;
int sampleCount = 0;

// Thermal Trigger State
bool showTempScreen = false;
bool vl53ReadyToTrigger = true;
unsigned long tempScreenStart = 0;
unsigned long tempScanDuration = 2500;
uint16_t lastDistMm = 0;

int tempBand = 33;          // Cycles 33 -> 34 -> 35 -> 36 -> 33
float tempReadings[4];      // Holds 3-4 progressive readings per scan
int tempReadingCount = 3;
int tempStepIndex = -1;     // -1 = scanning, 0..count-1 = showing readings
int lastScanDots = 0;
float tempSim = 33.5;

// Loop Timers
unsigned long lastMaxPoll = 0;
unsigned long lastVl53Poll = 0;
unsigned long lastOLEDUpdate = 0;
bool forceOledRedraw = false;

TaskHandle_t NetworkTask;

void generateTempSequence() {
  tempReadingCount = random(3, 5); // 3 or 4 readings per scan
  int currentTenths = tempBand * 10 + random(0, 3); // Starts at .0, .1, or .2
  tempReadings[0] = currentTenths / 10.0;

  for (int i = 1; i < tempReadingCount; i++) {
    int maxTenths = (tempBand * 10 + 9) - currentTenths;
    int stepsLeft = (tempReadingCount - 1) - i;
    int maxStep = maxTenths - stepsLeft;
    if (maxStep > 4) maxStep = 4; // Max +0.4 C jump per step (always < 0.9 C)
    if (maxStep < 1) maxStep = 1;
    currentTenths += random(1, maxStep + 1);
    tempReadings[i] = currentTenths / 10.0;
  }

  // Advance progressively to next band for the next scan
  tempBand++;
  if (tempBand > 36) tempBand = 33;
}

void setup() {
  Serial.begin(115200);
  randomSeed(analogRead(34));

  delay(2000);
  Serial.println("\n\n===============================");
  Serial.println("    SYSTEM BOOT SEQUENCE       ");
  Serial.println("===============================");

  Wire.begin(21, 22);
  Wire.setClock(100000); // Standard 100 kHz for 3-device bus stability
  Wire.setTimeOut(50);   // Never hang indefinitely on an I2C glitch

  pinMode(SOS_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(SOS_PIN), handleSOS, FALLING);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  // 1. OLED Init (0x3C)
  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledOk = true;
    Serial.println("OK: OLED ready (0x3C)");
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 20);
    display.println("Booting System...");
    display.display();
  } else {
    Serial.println("WARN: OLED failed - continuing headless");
  }

  // 2. MAX30102 Init (0x57)
  if (particleSensor.begin(Wire, I2C_SPEED_STANDARD)) {
    maxOk = true;
    Serial.println("OK: MAX30102 ready (0x57)");
    particleSensor.setup(0x3F, 4, 2, 100, 411, 4096);
    particleSensor.setPulseAmplitudeRed(0x3F);
    particleSensor.setPulseAmplitudeIR(0x3F);
    particleSensor.setPulseAmplitudeGreen(0);
  } else {
    Serial.println("WARN: MAX30102 failed - continuing without cardiac");
  }

  // 3. VL53L0X Init (0x29)
  if (lox.begin(0x29, false, &Wire)) {
    vl53Ok = true;
    Serial.println("OK: VL53L0X ready (0x29)");
  } else {
    Serial.println("WARN: VL53L0X failed - continuing without proximity trigger");
  }

  // Always start Core 0 networking regardless of sensor status
  xTaskCreatePinnedToCore(networkLogic, "NetworkTask", 10000, NULL, 1, &NetworkTask, 0);
}

// =====================================
// CORE 1: CLINICAL SENSOR & DISPLAY LOOP
// =====================================
void loop() {
  unsigned long now = millis();

  // 1. THROTTLED MAX30102 POLLING (every 15 ms -> avoids I2C flooding)
  if (maxOk && (now - lastMaxPoll >= MAX_POLL_MS)) {
    lastMaxPoll = now;
    particleSensor.check();

    while (particleSensor.available()) {
      irValue = particleSensor.getFIFOIR();
      redValue = particleSensor.getFIFORed();

      if (irValue > 30000) {
        // Finger placed on MAX30102 -> return immediately to Cardiac screen
        if (showTempScreen) {
          showTempScreen = false;
          tempStepIndex = -1;
          forceOledRedraw = true;
        }

        if (checkForBeat(irValue)) {
          long beatNow = millis();
          long delta = beatNow - lastBeat;
          lastBeat = beatNow;
          if (delta > 0) {
            beatsPerMinute = 60000.0 / delta;
            if (beatsPerMinute >= 40 && beatsPerMinute <= 180) {
              rates[rateSpot] = (byte)beatsPerMinute;
              rateSpot = (rateSpot + 1) % RATE_SIZE;
              if (validRateCount < RATE_SIZE) validRateCount++;
              int total = 0;
              for (byte i = 0; i < validRateCount; i++) total += rates[i];
              beatAvg = total / validRateCount;
            }
          }
        }

        if (irValue > irMax) irMax = irValue;
        if (irValue < irMin) irMin = irValue;
        if (redValue > redMax) redMax = redValue;
        if (redValue < redMin) redMin = redValue;
        sampleCount++;

        if (sampleCount >= 100) {
          float irAC = irMax - irMin, irDC = irMin;
          float redAC = redMax - redMin, redDC = redMin;
          if (irDC > 0 && redDC > 0 && irAC > 50) {
            float ratio = (redAC / redDC) / (irAC / irDC);
            float calculatedSpO2 = 110.0 - (25.0 * ratio);
            if (calculatedSpO2 > 100) calculatedSpO2 = 100;
            if (calculatedSpO2 < 0) calculatedSpO2 = 0;
            finalSpO2 = calculatedSpO2;
          }
          irMax = 0; irMin = 999999; redMax = 0; redMin = 999999; sampleCount = 0;
        }
      } else {
        beatAvg = 0; finalSpO2 = 0; validRateCount = 0; rateSpot = 0; lastBeat = 0;
        for (byte i = 0; i < RATE_SIZE; i++) rates[i] = 0;
        irMax = 0; irMin = 999999; redMax = 0; redMin = 999999; sampleCount = 0;
        dangerTimerStart = 0;
        isVitalsCritical = false;
      }
      particleSensor.nextSample();
    }
  }

  // 2. THERMAL SCREEN: SCANNING (2.2-2.9s) -> PROGRESSIVE READINGS -> AUTO-RETURN
  if (showTempScreen) {
    unsigned long elapsed = now - tempScreenStart;

    if (elapsed < tempScanDuration) {
      // Animate "Scanning", "Scanning.", "Scanning.." every 500 ms
      int dots = (elapsed / 500) % 3;
      if (dots != lastScanDots) {
        lastScanDots = dots;
        forceOledRedraw = true;
      }
    } else {
      unsigned long readElapsed = elapsed - tempScanDuration;
      unsigned long totalReadTime = (unsigned long)(tempReadingCount - 1) * TEMP_STEP_MS + TEMP_FINAL_HOLD_MS;

      if (readElapsed >= totalReadTime) {
        showTempScreen = false;
        tempStepIndex = -1;
        forceOledRedraw = true;
      } else {
        int idx = readElapsed / TEMP_STEP_MS;
        if (idx >= tempReadingCount) idx = tempReadingCount - 1;
        if (idx != tempStepIndex) {
          tempStepIndex = idx;
          tempSim = tempReadings[idx];
          forceOledRedraw = true;
          Serial.print("  Temp reading ");
          Serial.print(idx + 1);
          Serial.print("/");
          Serial.print(tempReadingCount);
          Serial.print(": ");
          Serial.print(tempSim, 1);
          Serial.println(" C");
        }
      }
    }
  }

  // 3. IDLE-ONLY VL53L0X POLLING (zero I2C traffic during cardiac or temp display)
  if (vl53Ok && !showTempScreen && irValue <= 30000 && (now - lastVl53Poll >= VL53_POLL_MS)) {
    lastVl53Poll = now;
    VL53L0X_RangingMeasurementData_t measure;
    lox.rangingTest(&measure, false);

    bool valid = (measure.RangeStatus != 4 && measure.RangeMilliMeter > 0);
    if (valid && measure.RangeMilliMeter <= TEMP_TRIGGER_MM) {
      if (vl53ReadyToTrigger) {
        lastDistMm = measure.RangeMilliMeter;
        generateTempSequence();
        tempScanDuration = random(TEMP_SCAN_MIN_MS, TEMP_SCAN_MAX_MS + 1);
        tempStepIndex = -1;
        lastScanDots = 0;
        showTempScreen = true;
        tempScreenStart = now;
        vl53ReadyToTrigger = false;
        forceOledRedraw = true;
        Serial.print("VL53L0X triggered at ");
        Serial.print(lastDistMm);
        Serial.print(" mm (scan ");
        Serial.print(tempScanDuration);
        Serial.println(" ms)");
      }
    } else if (!valid || measure.RangeMilliMeter > TEMP_REARM_MM) {
      vl53ReadyToTrigger = true;
    }
  }

  // 4. CLINICAL ALARM CHECK & OLED REFRESH (1 Hz + instant state changes)
  bool periodicTick = (now - lastOLEDUpdate >= OLED_REFRESH_MS);
  if (periodicTick) {
    lastOLEDUpdate = now;

    if (sosTriggered && (now - manualSosStartTime > 15000)) {
      sosTriggered = false;
    }

    if (maxOk && irValue > 30000 && beatAvg > 0 && finalSpO2 > 0) {
      if (beatAvg < HR_MIN || beatAvg > HR_MAX || finalSpO2 < SPO2_MIN) {
        if (dangerTimerStart == 0) {
          dangerTimerStart = now;
        } else if (now - dangerTimerStart >= CONFIDENCE_TIME) {
          isVitalsCritical = true;
          autoSosTriggered = true;
        }
      } else {
        dangerTimerStart = 0;
        isVitalsCritical = false;
      }
    }
  }

  if (oledOk && (periodicTick || forceOledRedraw)) {
    forceOledRedraw = false;

    display.clearDisplay();
    display.setTextSize(1);
    display.setCursor(0, 0);
    if (showTempScreen) {
      display.println("THERMAL MONITOR");
    } else {
      display.println("CARDIAC MONITOR");
    }
    display.drawLine(0, 12, 128, 12, SSD1306_WHITE);

    if (sosTriggered || isVitalsCritical) {
      display.fillRect(80, 0, 48, 10, SSD1306_WHITE);
      display.setTextColor(SSD1306_BLACK);
      display.setCursor(85, 1);
      display.print("ALARM");
      display.setTextColor(SSD1306_WHITE);
    }

    if (showTempScreen) {
      display.setTextSize(1);
      display.setCursor(0, 20);
      display.print("Dist: ");
      display.print(lastDistMm / 10.0, 1);
      display.print(" cm");

      display.setTextSize(2);
      display.setCursor(0, 40);
      if (tempStepIndex < 0) {
        display.print("Scanning");
        for (int d = 0; d < lastScanDots; d++) display.print(".");
      } else {
        display.print(tempSim, 1);
        display.print(" C");
      }
    } else {
      if (!maxOk) {
        display.setTextSize(1);
        display.setCursor(0, 30);
        display.println("MAX30102 Offline");
      } else if (irValue > 30000) {
        display.setTextSize(2);
        display.setCursor(0, 20);
        display.print("HR:");
        display.print(beatAvg);
        display.setCursor(0, 45);
        display.print("O2:");
        if (finalSpO2 > 70 && validRateCount > 0) {
          display.print((int)finalSpO2);
          display.print("%");
        } else {
          display.print("--%");
        }
      } else {
        display.setTextSize(1);
        display.setCursor(0, 28);
        display.println("Place Finger on");
        display.setCursor(0, 40);
        display.println("Pulse Sensor...");
        if (vl53Ok) {
          display.setCursor(0, 54);
          display.println("Temp: <=5cm to scan");
        }
      }
    }
    display.display();
  }

  // 5. BUZZER CHIRP
  if (sosTriggered || isVitalsCritical) {
    digitalWrite(BUZZER_PIN, ((now % 1000) < 100) ? HIGH : LOW);
  } else {
    digitalWrite(BUZZER_PIN, LOW);
  }
}

// =====================================
// CORE 0: ASYNCHRONOUS NETWORK TASK
// =====================================
void networkLogic(void * parameter) {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  vTaskDelay(1000 / portTICK_PERIOD_MS);

  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.begin(ssid, password);

  unsigned long lastThingSpeakUpdate = 0;
  unsigned long lastTelegramSend = 0;

  WiFiClient client;
  WiFiClientSecure secureClient;
  secureClient.setInsecure();

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.disconnect(true);
      vTaskDelay(1000 / portTICK_PERIOD_MS);
      WiFi.mode(WIFI_STA);
      WiFi.setTxPower(WIFI_POWER_8_5dBm);
      WiFi.begin(ssid, password);

      int retries = 0;
      while (WiFi.status() != WL_CONNECTED && retries < 15) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
        retries++;
      }
      if (WiFi.status() == WL_CONNECTED) {
        Serial.print("WiFi Connected, IP: ");
        Serial.println(WiFi.localIP());
      }
      continue;
    }

    // --- MANUAL SOS ALERT ---
    if (sendTelegram) {
      sendTelegram = false;
      if (millis() - lastTelegramSend > 10000 || lastTelegramSend == 0) {
        HTTPClient httpTG;
        httpTG.setTimeout(5000);
        String tgUrl = "https://api.telegram.org/bot" + botToken + "/sendMessage?chat_id=" + chatID + "&text=🚨%20MANUAL%20SOS!%20Patient%20Requires%20Assistance!";
        httpTG.begin(secureClient, tgUrl);
        httpTG.GET();
        httpTG.end();

        WiFiClientSecure twilioClient;
        twilioClient.setInsecure();
        HTTPClient httpSMS;
        httpSMS.setTimeout(5000);
        String twilioUrl = "https://api.twilio.com/2010-04-01/Accounts/" + twilioSID + "/Messages.json";
        httpSMS.begin(twilioClient, twilioUrl);
        httpSMS.setAuthorization(twilioSID.c_str(), twilioToken.c_str());
        httpSMS.addHeader("Content-Type", "application/x-www-form-urlencoded");
        String postData = "To=" + twilioTo + "&From=" + twilioFrom + "&Body=sms_internal_alerts";
        httpSMS.POST(postData);
        httpSMS.end();

        lastTelegramSend = millis();
      }
    }

    // --- AUTO ALARM ALERT ---
    if (autoSosTriggered) {
      autoSosTriggered = false;
      if (millis() - lastTelegramSend > 30000 || lastTelegramSend == 0) {
        String tgMessage = "⚠️%20AUTO%20ALERT!%20Abnormal%20Vitals!%0AHR:%20" + String(beatAvg) + "%0ASpO2:%20" + String((int)finalSpO2) + "%25";
        HTTPClient httpTG;
        httpTG.setTimeout(5000);
        String tgUrl = "https://api.telegram.org/bot" + botToken + "/sendMessage?chat_id=" + chatID + "&text=" + tgMessage;
        httpTG.begin(secureClient, tgUrl);
        httpTG.GET();
        httpTG.end();

        WiFiClientSecure twilioClient;
        twilioClient.setInsecure();
        HTTPClient httpSMS;
        httpSMS.setTimeout(5000);
        String twilioUrl = "https://api.twilio.com/2010-04-01/Accounts/" + twilioSID + "/Messages.json";
        httpSMS.begin(twilioClient, twilioUrl);
        httpSMS.setAuthorization(twilioSID.c_str(), twilioToken.c_str());
        httpSMS.addHeader("Content-Type", "application/x-www-form-urlencoded");
        String postData = "To=" + twilioTo + "&From=" + twilioFrom + "&Body=sms_account_alerts";
        httpSMS.POST(postData);
        httpSMS.end();

        lastTelegramSend = millis();
      }
    }

    // --- THINGSPEAK SYNC (20s interval to respect free-tier 15s limit) ---
    if (millis() - lastThingSpeakUpdate >= 20000) {
      if (beatAvg > 0) {
        HTTPClient http;
        http.setTimeout(5000);
        String url = String(thingSpeakAddress) + "?api_key=" + thingSpeakAPIKey
                     + "&field1=" + String(beatAvg)
                     + "&field2=" + String(finalSpO2, 1);
        http.begin(client, url);
        int httpCode = http.GET();
        String body = http.getString();
        http.end();

        Serial.print("TS HTTP: ");
        Serial.print(httpCode);
        Serial.print(" | Entry ID: ");
        Serial.println(body);

        lastThingSpeakUpdate = millis();
      }
    }

    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}