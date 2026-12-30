#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <Wire.h>
#include <DHT.h>
#include <Adafruit_GFX.h>
#include <Adafruit_IS31FL3731.h>
#include <esp_timer.h>
#include <esp_system.h>
#include "secrets.h"   // secrets.example.h를 복사해서 만들기

// ===== 주기 설정 =====
constexpr unsigned long PIR_SETTLE_SEC  = 13;
constexpr unsigned long PIR_SAMPLE_SEC  = 3;
constexpr unsigned long WIFI_WINDOW_SEC = 5;
constexpr unsigned long STATUS_SEC      = 4;

constexpr unsigned long MQTT_DRAIN_MS = 200;
constexpr unsigned long STATUS_MS = STATUS_SEC * 1000UL;

struct CycleTiming {
  unsigned long sampleStartMs;
  unsigned long wifiStartMs;
  unsigned long reportMs;
};

// 첫 준비 주기는 방 알람에 맞춰 30초.
constexpr CycleTiming PREPARE_TIMING = {15000, 20000, 30000};
constexpr CycleTiming ACTIVE_TIMING = {
  PIR_SETTLE_SEC * 1000UL,
  (PIR_SETTLE_SEC + PIR_SAMPLE_SEC) * 1000UL,
  (PIR_SETTLE_SEC + PIR_SAMPLE_SEC + WIFI_WINDOW_SEC) * 1000UL
};

static_assert(PIR_SETTLE_SEC > 0 && PIR_SAMPLE_SEC > 0 &&
              WIFI_WINDOW_SEC > 0 && STATUS_SEC > 0,
              "Timing values must be positive");

enum class State {
  WAIT_START,
  SETTLE,
  SAMPLE,
  RECONNECT,
  LOCAL_WAIT_LOW,
  LOCAL_LIGHT
};

struct FanStatus {
  bool running;
  bool seen;
};

const CycleTiming& currentTiming();
void checkSerialReset();
void printStatus(const char* phaseOverride = nullptr);
const char* routineStatus(const FanStatus& fan);
const char* cycleStatus();
void wifiOn();
void wifiOff();
void serviceMqtt();
bool subscribeTopics();
void onMqttMessage(char* topic, byte* payload, unsigned int length);
void startRoutine();
void finishCycle();
void handleWarning();
void stopWarningBuzzer(void* arg);
void turnOnBathLight(void* arg);
void rgbMonitorTask(void* arg);
void fanTask(void* arg);
void drawFan(const uint8_t* bitmap, uint8_t brightness);
void updateFanState(bool on);
void beginFanTracking();
FanStatus readFanStatus();

// ===== 핀 =====
constexpr int PIR_PIN      = 32;  // D3
constexpr int BATH_LED_PIN = 15;  // D1
constexpr int DHT_PIN      = 26;  // D2
constexpr int SDA_PIN      = 21;
constexpr int SCL_PIN      = 22;
constexpr int RGB_RED      = 12;
constexpr int RGB_GREEN    = 13;
constexpr int RGB_BLUE     = 14;

// D0(GPIO2)은 부저 전원과 겹치므로 비워 둔다.
constexpr int BUZZER_POWER_PIN = 2;
constexpr int BUZZER_PWM_PIN   = 25;
constexpr int BUZZER_CHANNEL   = 0;
constexpr int BUZZER_FREQ      = 2000;
constexpr int BUZZER_BITS      = 8;
constexpr int BUZZER_DUTY      = 128;
constexpr uint64_t WARNING_DURATION_US = 10000000ULL;

// ===== WiFi / MQTT =====
const char* SSID     = WIFI_SSID;
const char* PASSWORD = WIFI_PASSWORD;
const char* BROKER   = "broker.emqx.io";

const char* CONTROL_TOPIC = MQTT_TOPIC_PREFIX "/control";
const char* PIR_TOPIC     = MQTT_TOPIC_PREFIX "/pir";
const char* FAN_ACK_TOPIC = MQTT_TOPIC_PREFIX "/fan_ack";
const char* BUS_TOPIC     = MQTT_TOPIC_PREFIX "/bus/+";
const char* WEATHER_TOPIC = MQTT_TOPIC_PREFIX "/weather";

WiFiClient network;
PubSubClient client(network);
char clientId[40];
char sessionId[17];

unsigned long wifiStartedAt = 0;
unsigned long lastMqttAttempt = 0;
bool mqttAttempted = false;
bool startRequested = false;
bool setupReady = false;

// ===== 출근 루틴 =====
State state = State::WAIT_START;
unsigned long cycleStartedAt = 0;
unsigned long localStartedAt = 0;
unsigned long nextStatusAt = 0;
unsigned int cycleNumber = 0;

bool sampledMotion = false;
bool entryReported = false;
bool fanAckReceived = false;
bool warnDone = false;

esp_timer_handle_t bathLightTimer = nullptr;
esp_timer_handle_t warningTimer = nullptr;
TaskHandle_t rgbTaskHandle = nullptr;

// ===== 상시 환풍기 =====
constexpr bool TEST_FORCE_ON = false;
constexpr float H_ON  = 94.0f;
constexpr float H_OFF = 80.0f;
constexpr unsigned long READ_INTERVAL_MS  = 2000;
constexpr unsigned long FRAME_INTERVAL_MS = 150;
constexpr uint8_t BRIGHT_ON  = 100;
constexpr uint8_t BRIGHT_OFF = 40;

DHT dht(DHT_PIN, DHT11);
Adafruit_IS31FL3731 matrix;

portMUX_TYPE fanLock = portMUX_INITIALIZER_UNLOCKED;
bool fanRunning = false;
bool fanTracking = false;
bool fanSeen = false;

static const uint8_t PROGMEM fanPlus[] = {
  B00011000, B00011000, B00011000, B11111111,
  B11111111, B00011000, B00011000, B00011000
};

static const uint8_t PROGMEM fanX[] = {
  B11000011, B11100111, B01111110, B00111100,
  B00111100, B01111110, B11100111, B11000011
};

void setup() {
  Serial.begin(115200);

  pinMode(PIR_PIN, INPUT);
  pinMode(BATH_LED_PIN, OUTPUT);
  digitalWrite(BATH_LED_PIN, LOW);

  pinMode(BUZZER_POWER_PIN, OUTPUT);
  digitalWrite(BUZZER_POWER_PIN, LOW);
  if (ledcSetup(BUZZER_CHANNEL, BUZZER_FREQ, BUZZER_BITS) == 0) {
    Serial.printf("LOG\t%lu\t부저 PWM 설정 실패\n", millis());
    return;
  }
  ledcAttachPin(BUZZER_PWM_PIN, BUZZER_CHANNEL);
  ledcWrite(BUZZER_CHANNEL, 0);

  pinMode(RGB_RED, OUTPUT);
  pinMode(RGB_GREEN, OUTPUT);
  pinMode(RGB_BLUE, OUTPUT);
  digitalWrite(RGB_RED, LOW);
  digitalWrite(RGB_GREEN, HIGH);
  digitalWrite(RGB_BLUE, LOW);

  esp_timer_create_args_t lightArgs = {};
  lightArgs.callback = turnOnBathLight;
  lightArgs.name = "bath-light";
  if (esp_timer_create(&lightArgs, &bathLightTimer) != ESP_OK) {
    Serial.printf("LOG\t%lu\t화장실 조명 타이머 생성 실패\n", millis());
    return;
  }

  esp_timer_create_args_t warningArgs = {};
  warningArgs.callback = stopWarningBuzzer;
  warningArgs.name = "warning-off";
  if (esp_timer_create(&warningArgs, &warningTimer) != ESP_OK) {
    Serial.printf("LOG\t%lu\t경고 부저 타이머 생성 실패\n", millis());
    return;
  }

  if (xTaskCreate(rgbMonitorTask, "pir-rgb", 2048, nullptr, 1,
                  &rgbTaskHandle) != pdPASS) {
    Serial.printf("LOG\t%lu\tRGB 작업 생성 실패\n", millis());
    return;
  }

  if (xTaskCreate(fanTask, "humidity-fan", 4096, nullptr, 1,
                  nullptr) != pdPASS) {
    Serial.printf("LOG\t%lu\t환풍기 작업 생성 실패\n", millis());
    return;
  }

  snprintf(clientId, sizeof(clientId), "bath-B-%012llX",
           (unsigned long long)ESP.getEfuseMac());

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  client.setServer(BROKER, 1883);
  client.setCallback(onMqttMessage);
  client.setBufferSize(1024);
  client.setSocketTimeout(1);

  wifiOn();
  setupReady = true;
  Serial.printf("LOG\t%lu\tESP_B 시작 / r: 재부팅 / active %lu-%lu-%lu초\n",
                millis(), PIR_SETTLE_SEC, PIR_SAMPLE_SEC, WIFI_WINDOW_SEC);
}

void loop() {
  checkSerialReset();
  if (!setupReady) {
    delay(20);
    return;
  }

  const CycleTiming& timing = currentTiming();
  const unsigned long elapsed = millis() - cycleStartedAt;

  switch (state) {
    case State::WAIT_START:
      serviceMqtt();
      if (startRequested) {
        startRequested = false;
        startRoutine();
      }
      break;

    case State::SETTLE:
      if (elapsed >= timing.sampleStartMs) {
        state = State::SAMPLE;
        sampledMotion = digitalRead(PIR_PIN) == HIGH;
        if (sampledMotion && cycleNumber >= 2 && !entryReported) {
          beginFanTracking();
        }
        printStatus("PIR 수집");
      }
      break;

    case State::SAMPLE:
      if (elapsed >= timing.wifiStartMs) {
        state = State::RECONNECT;
        printStatus("WiFi 연결 시작");
        wifiOn();
      } else if (!sampledMotion && digitalRead(PIR_PIN) == HIGH) {
        sampledMotion = true;
        if (cycleNumber >= 2 && !entryReported) {
          beginFanTracking();
        }
      }
      break;

    case State::RECONNECT:
      if (elapsed >= timing.reportMs) {
        finishCycle();
      } else {
        serviceMqtt();
      }
      break;

    case State::LOCAL_WAIT_LOW:
      if (digitalRead(PIR_PIN) == LOW) {
        state = State::LOCAL_LIGHT;
        printStatus("자동조명 시작");
      }
      break;

    case State::LOCAL_LIGHT:
      digitalWrite(BATH_LED_PIN, digitalRead(PIR_PIN));
      break;
  }

  printStatus();
  delay(1);
}

const CycleTiming& currentTiming() {
  return cycleNumber == 1 ? PREPARE_TIMING : ACTIVE_TIMING;
}

// ===== 시리얼 모니터 =====

void checkSerialReset() {
  while (Serial.available() > 0) {
    if (Serial.read() == 'r') {
      Serial.printf("LOG\t%lu\tRESET / ESP_B 재부팅\n", millis());
      Serial.flush();
      ESP.restart();
      return;
    }
  }
}

const char* routineStatus(const FanStatus& fan) {
  if (!entryReported) {
    return "입장 대기";
  }
  if (!fan.seen) {
    return "환풍기 ON 대기";
  }
  if (!fanAckReceived) {
    return "방 ACK 대기";
  }
  return "퇴장 감지 대기";
}

const char* cycleStatus() {
  switch (state) {
    case State::SETTLE:
      return "WiFi OFF · PIR 안정화";
    case State::SAMPLE:
      return "PIR 수집";
    case State::RECONNECT:
      if (WiFi.status() != WL_CONNECTED) {
        return "WiFi 연결 중";
      }
      if (!client.connected()) {
        return "MQTT 연결 중";
      }
      return "MQTT 보고 대기";
    default:
      return "";
  }
}

void printStatus(const char* phaseOverride) {
  if (state == State::WAIT_START) {
    return;
  }

  const bool local = state == State::LOCAL_WAIT_LOW ||
                     state == State::LOCAL_LIGHT;
  const unsigned long startedAt = local ? localStartedAt : cycleStartedAt;
  const unsigned long elapsed = millis() - startedAt;

  // 전환 로그는 즉시 출력한다. 다음 정기 출력은 그로부터 4초 뒤다.
  if (phaseOverride == nullptr) {
    if (elapsed < nextStatusAt ||
        (!local && elapsed >= currentTiming().reportMs)) {
      return;
    }
  }

  nextStatusAt = elapsed + STATUS_MS;
  const unsigned long seconds = elapsed / 1000UL;

  if (!local && cycleNumber == 1) {
    if (phaseOverride != nullptr) {
      Serial.printf("%u-%lu | 알람 대기 & %s | - | -\n",
                    cycleNumber, seconds, phaseOverride);
    } else {
      Serial.printf("%u-%lu | 알람 대기 | - | -\n", cycleNumber, seconds);
    }
    return;
  }

  const FanStatus fan = readFanStatus();

  if (local) {
    const bool waiting = state == State::LOCAL_WAIT_LOW;
    const char* pir = waiting ? "-" : (digitalRead(PIR_PIN) == HIGH ? "1" : "0");
    const char* phase = phaseOverride;
    if (phase == nullptr) {
      phase = waiting ? "PIR LOW 대기" : "자동조명";
    }
    Serial.printf("LOCAL-%lu | WiFi OFF · %s | PIR=%s | FAN=%d\n",
                  seconds, phase, pir, fan.running ? 1 : 0);
    return;
  }

  const char* phase = phaseOverride != nullptr ? phaseOverride : cycleStatus();
  const char* pir = state == State::SETTLE ? "-" : (sampledMotion ? "1" : "0");
  Serial.printf("%u-%lu | %s & %s | PIR=%s | FAN=%d\n",
                cycleNumber, seconds, routineStatus(fan), phase,
                pir, fan.running ? 1 : 0);
}

// ===== 지각 경고 =====

void handleWarning() {
  if (state == State::WAIT_START ||
      state == State::LOCAL_WAIT_LOW ||
      state == State::LOCAL_LIGHT) {
    Serial.printf("LOG\t%lu\tWARNING ignored: not in cycle\n", millis());
    return;
  }

  if (warnDone) {
    Serial.printf("LOG\t%lu\tWARNING duplicate: ignored\n", millis());
    return;
  }

  digitalWrite(BUZZER_POWER_PIN, HIGH);
  ledcWrite(BUZZER_CHANNEL, BUZZER_DUTY);
  if (esp_timer_start_once(warningTimer, WARNING_DURATION_US) != ESP_OK) {
    ledcWrite(BUZZER_CHANNEL, 0);
    digitalWrite(BUZZER_POWER_PIN, LOW);
    Serial.printf("LOG\t%lu\tWARNING timer start failed\n", millis());
    return;
  }

  warnDone = true;
  Serial.printf("LOG\t%lu\tWARNING received: buzzer ON (10s)\n", millis());
}

void stopWarningBuzzer(void* arg) {
  ledcWrite(BUZZER_CHANNEL, 0);
  digitalWrite(BUZZER_POWER_PIN, LOW);
  Serial.printf("LOG\t%lu\tWARNING buzzer OFF\n", millis());
}

// ===== 화장실 조명 / 온보드 RGB =====

void turnOnBathLight(void* arg) {
  digitalWrite(BATH_LED_PIN, HIGH);
}

void rgbMonitorTask(void* arg) {
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  digitalWrite(RGB_GREEN, LOW);

  int previous = -1;
  for (;;) {
    const int pir = digitalRead(PIR_PIN);
    if (pir != previous) {
      digitalWrite(RGB_RED,  pir == LOW  ? HIGH : LOW);
      digitalWrite(RGB_BLUE, pir == HIGH ? HIGH : LOW);
      previous = pir;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// ===== WiFi / MQTT =====

void wifiOn() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(SSID, PASSWORD);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  wifiStartedAt = millis();
  mqttAttempted = false;
}

void wifiOff() {
  if (client.connected()) {
    client.disconnect();
  }
  network.stop();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}

bool subscribeTopics() {
  return client.subscribe(CONTROL_TOPIC) &&
         client.subscribe(FAN_ACK_TOPIC) &&
         client.subscribe(BUS_TOPIC) &&
         client.subscribe(WEATHER_TOPIC);
}

void serviceMqtt() {
  if (WiFi.status() != WL_CONNECTED) {
    if (state == State::WAIT_START && millis() - wifiStartedAt >= 15000) {
      wifiOn();
    }
    return;
  }

  if (!client.connected()) {
    if (mqttAttempted && millis() - lastMqttAttempt < 2000) {
      return;
    }

    mqttAttempted = true;
    lastMqttAttempt = millis();
    if (!client.connect(clientId)) {
      return;
    }

    if (!subscribeTopics()) {
      client.disconnect();
      return;
    }

    if (state == State::WAIT_START) {
      Serial.println("=== start 대기중 ===");
    }
  }

  client.loop();
}

void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  if (strcmp(topic, CONTROL_TOPIC) == 0) {
    if (length == 5 && memcmp(payload, "start", 5) == 0) {
      if (state == State::WAIT_START) {
        startRequested = true;
      }
    } else if (length == 7 && memcmp(payload, "warning", 7) == 0) {
      handleWarning();
    }
    return;
  }

  if (strcmp(topic, FAN_ACK_TOPIC) == 0) {
    if (!fanAckReceived && entryReported && readFanStatus().seen &&
        length == strlen(sessionId) &&
        memcmp(payload, sessionId, length) == 0) {
      fanAckReceived = true;
      Serial.printf("LOG\t%lu\t방에서 fan=1 수신 확인 / session=%s\n",
                    millis(), sessionId);
    }
    return;
  }

  Serial.printf("DATA\t%s\t%.*s\n", topic, (int)length,
                reinterpret_cast<const char*>(payload));
}

// ===== 준비 / PIR 보고 =====

void startRoutine() {
  snprintf(sessionId, sizeof(sessionId), "%08lx%08lx",
           (unsigned long)esp_random(), (unsigned long)esp_random());

  cycleNumber = 1;
  nextStatusAt = 0;
  entryReported = false;
  fanAckReceived = false;
  sampledMotion = false;
  warnDone = false;

  portENTER_CRITICAL(&fanLock);
  fanTracking = false;
  fanSeen = false;
  portEXIT_CRITICAL(&fanLock);

  cycleStartedAt = millis();
  state = State::SETTLE;
  esp_timer_start_once(bathLightTimer, PREPARE_TIMING.reportMs * 1000ULL);
  xTaskNotifyGive(rgbTaskHandle);

  Serial.println("=== start 받음 ===");
  wifiOff();
}

void finishCycle() {
  const unsigned long nextCycleStart = millis();
  const bool prepare = (cycleNumber == 1);
  const bool reportFan = !prepare && readFanStatus().seen;
  const bool exitReady =
      !prepare && entryReported && fanAckReceived && !sampledMotion;

  char message[160];
  snprintf(message, sizeof(message),
           "{\"session\":\"%s\",\"cycle\":%u,\"phase\":\"%s\","
           "\"pir\":%d,\"fan\":%d,\"exit\":%d}",
           sessionId, cycleNumber, prepare ? "prepare" : "active",
           sampledMotion ? 1 : 0, reportFan ? 1 : 0, exitReady ? 1 : 0);

  const bool sent = client.connected() && client.publish(PIR_TOPIC, message);
  printStatus(sent ? "MQTT 보고 전송" : "MQTT 보고 실패");
  Serial.printf("LOG\t%lu\t%s %s %s\n", millis(),
                sent ? "TX" : "전송 실패", PIR_TOPIC, message);

  if (sent && !prepare && sampledMotion) {
    entryReported = true;
  }

  if (sent && exitReady) {
    digitalWrite(BATH_LED_PIN, LOW);
  }

  if (sent) {
    const unsigned long drainStarted = millis();
    while (client.connected() && millis() - drainStarted < MQTT_DRAIN_MS) {
      client.loop();
      delay(5);
    }
  }

  wifiOff();
  nextStatusAt = 0;

  if (sent && exitReady) {
    localStartedAt = millis();
    state = State::LOCAL_WAIT_LOW;
    Serial.printf("LOG\t%lu\t퇴장 확정 / 조명 OFF / WiFi 종료\n", millis());
    return;
  }

  ++cycleNumber;
  sampledMotion = false;
  cycleStartedAt = nextCycleStart;
  state = State::SETTLE;
}

// ===== 환풍기 상태 =====

void updateFanState(bool on) {
  portENTER_CRITICAL(&fanLock);
  fanRunning = on;
  if (fanTracking && on) {
    fanSeen = true;
  }
  portEXIT_CRITICAL(&fanLock);
}

void beginFanTracking() {
  portENTER_CRITICAL(&fanLock);
  if (!fanTracking) {
    fanTracking = true;
    fanSeen = fanRunning;
  }
  portEXIT_CRITICAL(&fanLock);
}

FanStatus readFanStatus() {
  portENTER_CRITICAL(&fanLock);
  const FanStatus status = {fanRunning, fanSeen};
  portEXIT_CRITICAL(&fanLock);
  return status;
}

// ===== DHT11 / 환풍기 애니메이션 =====

void drawFan(const uint8_t* bitmap, uint8_t brightness) {
  matrix.clear();
  matrix.drawBitmap(0, 0, bitmap, 8, 8, brightness);
}

void fanTask(void* arg) {
  dht.begin();
  Wire.begin(SDA_PIN, SCL_PIN);
  vTaskDelay(pdMS_TO_TICKS(1000));

  bool matrixFound = false;
  for (int i = 0; i < 3; ++i) {
    if (matrix.begin()) {
      matrixFound = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }

  Serial.printf("LOG\t%lu\tLED MATRIX %s\n",
                millis(), matrixFound ? "OK" : "not found");

  bool fanOn = TEST_FORCE_ON;
  bool showX = false;
  updateFanState(fanOn);
  if (matrixFound) {
    drawFan(fanPlus, fanOn ? BRIGHT_ON : BRIGHT_OFF);
  }

  unsigned long lastRead = millis();
  unsigned long lastFrame = lastRead;

  for (;;) {
    const unsigned long now = millis();

    if (now - lastRead >= READ_INTERVAL_MS) {
      lastRead = now;
      const float humidity = dht.readHumidity();

      if (!isnan(humidity)) {
        const bool previous = fanOn;
        if (!TEST_FORCE_ON) {
          if (humidity >= H_ON) {
            fanOn = true;
          } else if (humidity <= H_OFF) {
            fanOn = false;
          }
        }

        updateFanState(fanOn);
        if (fanOn != previous) {
          showX = false;
          if (!fanOn && matrixFound) {
            drawFan(fanPlus, BRIGHT_OFF);
          }
        }
      }

      const char* fanJson = fanOn ? "true" : "false";
      if (isnan(humidity)) {
        Serial.printf("DATA\t" MQTT_TOPIC_PREFIX "/bathroom\t{\"humidity\":null,\"fanOn\":%s}\n",
                      fanJson);
      } else {
        Serial.printf("DATA\t" MQTT_TOPIC_PREFIX "/bathroom\t{\"humidity\":%.1f,\"fanOn\":%s}\n",
                      humidity, fanJson);
      }
    }

    if (matrixFound && fanOn && now - lastFrame >= FRAME_INTERVAL_MS) {
      lastFrame = now;
      drawFan(showX ? fanX : fanPlus, BRIGHT_ON);
      showX = !showX;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
