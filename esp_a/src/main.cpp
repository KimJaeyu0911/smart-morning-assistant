#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include "PubSubClient.h"
#include "secrets.h"   // secrets.example.h를 복사해서 만들기

// ===== 출력 모드 =====
bool PRETTY_LOG = true;   // true: 시리얼 모니터용 표 / false: Node-RED용 DATA·LOG (노트북 연결 시 false)

// ===== WiFi / MQTT =====
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASSWORD;
const char* mqttServer = "broker.emqx.io";
int port = 1883;
char clientId[50];
WiFiClient espClient;
PubSubClient client(espClient);

const char* pirTopic     = MQTT_TOPIC_PREFIX "/pir";       // B → A: 주기 보고 JSON
const char* statusTopic  = MQTT_TOPIC_PREFIX "/status";    // B → A: 대기 상태 알림 "ready" (로그만)
const char* controlTopic = MQTT_TOPIC_PREFIX "/control";   // A → B: start, warning
const char* fanAckTopic  = MQTT_TOPIC_PREFIX "/fan_ack";   // A → B: 환풍기 확인 session (retain)
const char* weatherTopic = MQTT_TOPIC_PREFIX "/weather";   // A → B: 날씨 (retain)
const char* displayTopic = MQTT_TOPIC_PREFIX "/display";   // 방 노트북 USB 전용 (화면 전환)
const char* channelTopics[3] = {
  MQTT_TOPIC_PREFIX "/bus/ch1", MQTT_TOPIC_PREFIX "/bus/ch2", MQTT_TOPIC_PREFIX "/bus/ch3"
};

// ===== 테스트 모드 =====
bool TEST_MODE = true;                                   // true: s로 시험 / false: 실제 시각 운영
const unsigned long TEST_ALARM_DELAY_MS     = 30000;     // 시험: s 후 알람까지
const unsigned long TEST_WARN_DELAY_MS      = 110000;    // 시험: s 후 지각 경고 판단까지
const unsigned long TEST_LIGHT_OFF_DELAY_MS = 600000;    // 시험: s 후 방 조명 OFF까지 (07:30 역할)

// ===== 시간 설정 (운영 모드) =====
int WAKE_HOUR   = 15;                  // 기상 알람 시
int WAKE_MIN    = 49;                 // 기상 알람 분
int ARRIVE_HOUR = 16;                  // 정류장 도착 목표 시 (이때 방 조명 OFF)
int ARRIVE_MIN  = 0;                 // 정류장 도착 목표 분
const int WARN_BEFORE_MIN    = 2;    // 도착 목표 몇 분 전에 경고 판단
const int START_BEFORE_SEC   = 30;    // 알람 몇 초 전에 start
const int TRIGGER_WINDOW_SEC = 120;   // 이 시간(초) 안에서 늦게라도 실행 (놓침 방지)
const int QUIET_SEC          = 20;    // start~알람 전후 API 호출 쉬는 시간(초)
int BUS_START_HOUR = 15;               // 버스 API 호출 시작 시
int BUS_END_HOUR   = 17;               // 버스 API 호출 종료 시 (미만)

// ===== 지각 경고 반복 발행 =====
const unsigned long WARN_INTERVAL_MS = 1000;    // warning 발행 간격 (B의 WiFi 창이 약 5초라 1초로)
const unsigned long WARN_DURATION_MS = 32000;   // warning 반복 시간 (B 주기보다 길게)
bool warnActive = false;
unsigned long warnStartMs = 0;
unsigned long lastWarnSend = 0;
int warnSendCount = 0;

// ===== 버스 =====
String serviceKey = BUS_SERVICE_KEY;
String stationId  = BUS_STATION_ID;       // 정류소 ID
String channelRoutes[3][3] = BUS_ROUTES;
unsigned long lastCall = 0;
const unsigned long CALL_INTERVAL = 60000;   // 버스 API 호출 간격 (60초)
const int HTTP_TIMEOUT_MS = 3000;            // API 응답 최대 대기

// ===== 날씨 =====
String weatherKey = WEATHER_API_KEY;
unsigned long lastWeather = 0;
const unsigned long WEATHER_INTERVAL = 1800000;   // 날씨 API 호출 간격 (30분)

// ===== [빠른 표시] USB 재전송 (노트북 화면을 빨리 채우기, API 호출 아님) =====
String lastBusText[3] = {"", "", ""};            // 마지막 버스 정보 ch1~3
String lastWeatherMsg = "";                       // 마지막 날씨 JSON
unsigned long lastResend = 0;
const unsigned long RESEND_INTERVAL = 10000;      // 10초마다 USB로 다시 보냄

// ===== [ntfy 추가] 휴대폰 푸시 알림 =====
// 휴대폰 ntfy 앱에서 NTFY_URL의 토픽을 구독하면 알림을 받음
// (ntfy 토픽에는 '/'를 쓸 수 없음)
const char* ntfyUrl = NTFY_URL;
String busTextForPhone     = "버스 정보 없음";   // ch1 버스 정보 (<br> 대신 줄바꿈)
String weatherTextForPhone = "날씨 정보 없음";   // 최근 날씨 한 줄
bool pendingNtfy = false;                        // 보낼 알림이 있는지 (loop에서 전송)

// ===== [외출 감지] 팀원 핫스팟 감시 (화장실 퇴장 이후에만 동작) =====
const char* beaconSsid = BEACON_SSID;   // ★ 팀원 핫스팟 이름으로 바꾸기 (대소문자까지 똑같이)
const unsigned long SCAN_INTERVAL_MS = 3000;     // 검색이 끝나고 3초 뒤 다음 WiFi 검색 (그 3초 동안 HTTP 처리)
const int           MISS_LIMIT       = 2;        // 2번 연속 안 보이면 외출 확정
const unsigned long NTFY_INTERVAL_MS = 60000;    // 외출 후 1분마다 알림
const int           TEST_NTFY_MAX    = 3;        // 시험 모드: 알림 최대 3번

#define AWAY_OFF      0   // 감시 안 함
#define AWAY_WATCHING 1   // 퇴장 후 핫스팟 감시 중 (아직 집 안)
#define AWAY_LEFT     2   // 외출 확정, 1분마다 알림 중
const char* awayNames[] = {"OFF", "WATCHING", "LEFT"};
int awayState = AWAY_OFF;

bool scanRunning      = false;   // 비동기 검색이 진행 중인지
bool beaconSeenOnce   = false;   // 감시 시작 후 핫스팟을 한 번이라도 봤는지
int  missCount        = 0;       // 연속으로 안 보인 횟수
unsigned long lastScanMs = 0;
unsigned long lastNtfyMs = 0;
int  ntfySendCount    = 0;       // 이번 외출에서 보낸 알림 수

// ===== 부저 / LED =====
#define BUZZER_POWER 2    // 부저 전원
#define BUZZER_PIN   25   // 부저 PWM
#define BLINK_LED    15   // 빨간 LED (사용 안 함, 꺼 둠)
#define RGB_R        12   // RGB 빨강 (HIGH = ON)
#define RGB_G        13   // RGB 초록
#define RGB_B        14   // RGB 파랑

int channel = 0;          // PWM 채널
int freq = 2000;          // 부저 음 높이 (Hz)
int resolution = 8;       // PWM 해상도 (0~255)

#define BUZZ_OFF  0
#define BUZZ_WAKE 1       // 기상 알람
#define BUZZ_FAN  2       // 환풍기 미확인 알림
const char* buzzNames[] = {"OFF", "기상 알람", "환풍기 알림"};
int buzzMode = BUZZ_OFF;
bool beepState = false;
unsigned long lastBeep = 0;
const unsigned long BEEP_INTERVAL = 500;   // 삑/조용 전환 간격
bool roomLightOn = false;

// ===== 이번 루틴 상태 (start 때마다 초기화) =====
#define VISIT_WAIT_ENTRY 0
#define VISIT_INSIDE     1
#define VISIT_LEFT       2
const char* visitNames[] = {"WAIT_ENTRY", "INSIDE", "LEFT"};

bool routineStarted = false;   // start 보낸 뒤인지
bool alarmStarted   = false;   // 이번 루틴에서 알람이 울렸는지
bool sessionKnown   = false;
String sessionId    = "";
int lastCycle       = -1;      // 처리한 마지막 cycle
int visit           = VISIT_WAIT_ENTRY;
bool fanConfirmed   = false;

// ===== 기타 상태 =====
int lastStartDay    = -1;
int lastAlarmDay    = -1;
int lastWarnDay     = -1;
int lastLightOffDay = -1;          // 오늘 07:30 조명 OFF를 했는지
bool pendingStart = false;
bool testWaiting = false;
bool testWarnChecked = false;
bool testLightOffDone = false;     // 시험: 이번 시험에서 조명 OFF를 했는지
unsigned long testStartMs = 0;
int testNo = 0;
unsigned long lastMqttTry = 0;
unsigned long lastClockLog = 0;

// ===== 함수 원형 =====
void wifiConnect();
void mqttReconnect();
void callback(char* topic, byte* payload, unsigned int length);
void handlePirReport(byte* payload, unsigned int length);
void confirmFan(int cycle);
void updateBusInfo();
void updateWeather();
void resendCached();                   // [빠른 표시]
void sendData(const char* topic, String payload);
void logLine(const char* tag, String text);
void printReportHeader();
void printReportRow(int cycle, String phase, int pir, int fan, int exitF, String result);
void printStatus();
String nowText();
String elapsedText();
void checkSchedule();
void checkSerialCommand();
void startTest();
void beginRoutine(String reason);
void publishPendingStart();
void checkWarn(String reason);
void warnUpdate();
void stopWarn(String reason);
bool busAllowedNow();
bool quietNow();
void roomLight(bool on);
void alarmStart(String reason);
void buzzerOn(int mode, String reason);
void buzzerOff(String reason);
void buzzerUpdate();
void sendNtfy();   // [ntfy 추가]
void startAwayWatch();                 // [외출 감지]
void stopAwayWatch(String reason);     // [외출 감지]
void awayUpdate();                     // [외출 감지]
void handleScanResult(bool found);     // [외출 감지]
void requestNtfy(String reason);       // [외출 감지]

void setup() {
  Serial.begin(115200);
  randomSeed(analogRead(0));

  pinMode(BLINK_LED, OUTPUT);
  digitalWrite(BLINK_LED, LOW);
  pinMode(RGB_R, OUTPUT);
  pinMode(RGB_G, OUTPUT);
  pinMode(RGB_B, OUTPUT);
  roomLight(false);

  pinMode(BUZZER_POWER, OUTPUT);
  digitalWrite(BUZZER_POWER, LOW);
  ledcSetup(channel, freq, resolution);
  ledcAttachPin(BUZZER_PIN, channel);
  ledcWrite(channel, 0);

  wifiConnect();

  configTime(9 * 3600, 0, "pool.ntp.org", "time.google.com", "kr.pool.ntp.org");
  struct tm t;
  while (!getLocalTime(&t)) {
    logLine("SYS", "NTP 시각 받는 중...");
    delay(1000);
  }
  logLine("SYS", "NTP 동기화 완료");

  client.setServer(mqttServer, port);
  client.setCallback(callback);
  client.setBufferSize(1024);

  if (TEST_MODE) {
    logLine("SYS", "TEST_MODE: s = 시험 시작, x = 부저 정지, p = 현재 상태, n = 휴대폰 알림 시험");
  } else {
    char buf[110];
    sprintf(buf, "운영 모드: 알람 %02d:%02d, 경고 판단 %d분 전, 방 조명 OFF %02d:%02d, p = 현재 상태",
            WAKE_HOUR, WAKE_MIN, WARN_BEFORE_MIN, ARRIVE_HOUR, ARRIVE_MIN);
    logLine("SYS", buf);
  }
}

void wifiConnect() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) { delay(500); }
  logLine("SYS", "WiFi connected");
}

// 5초에 한 번만 재접속 시도 (알람 처리가 밀리지 않게)
void mqttReconnect() {
  if (lastMqttTry != 0 && millis() - lastMqttTry < 5000) return;
  lastMqttTry = millis();

  long r = random(1000);
  sprintf(clientId, MQTT_CLIENT_PREFIX "-%ld", r);
  if (client.connect(clientId)) {
    logLine("MQTT", "connected");
    client.subscribe(pirTopic);
    client.subscribe(statusTopic);
  } else {
    logLine("MQTT", "failed, rc=" + String(client.state()));
  }
}

// ===== 출력 =====
// 노트북 USB용 DATA 줄 (표 모드에서는 숨김)
void sendData(const char* topic, String payload) {
  if (PRETTY_LOG) return;
  Serial.print("DATA\t");
  Serial.print(topic);
  Serial.print("\t");
  Serial.println(payload);
}

// 로그: 표 모드는 "시각 | 경과 | 태그 | 내용", Node-RED 모드는 LOG<TAB>millis<TAB>[태그] 내용
void logLine(const char* tag, String text) {
  if (PRETTY_LOG) {
    Serial.printf("%-8s | %-8s | %-5s | %s\n", nowText().c_str(), elapsedText().c_str(), tag, text.c_str());
  } else {
    Serial.print("LOG\t");
    Serial.print(millis());
    Serial.print("\t[");
    Serial.print(tag);
    Serial.print("] ");
    Serial.println(text);
  }
}

// PIR 보고 표 머리
void printReportHeader() {
  if (!PRETTY_LOG) return;
  Serial.println();
  Serial.println("TIME     | +SEC     | CYC | PHASE   | PIR | FAN | EXIT | A 판단");
  Serial.println("---------+----------+-----+---------+-----+-----+------+------------------------");
}

// PIR 보고 표 한 줄
void printReportRow(int cycle, String phase, int pir, int fan, int exitF, String result) {
  if (PRETTY_LOG) {
    Serial.printf("%-8s | %-8s | %3d | %-7s |  %d  |  %d  |  %d   | %s\n",
                  nowText().c_str(), elapsedText().c_str(), cycle, phase.c_str(), pir, fan, exitF, result.c_str());
  } else {
    logLine("PIR", "cycle=" + String(cycle) + " phase=" + phase + " pir=" + String(pir)
            + " fan=" + String(fan) + " exit=" + String(exitF) + " → " + result);
  }
}

// p 입력: 현재 상태 요약
void printStatus() {
  String warnText = warnActive ? ("반복 중 (" + String(warnSendCount) + "회)") : "반복 안 함";
  if (PRETTY_LOG) {
    Serial.println();
    Serial.println("+------------+--------------------------+");
    Serial.printf("| 부저       | %-24s |\n", buzzNames[buzzMode]);
    Serial.printf("| 방 조명    | %-24s |\n", roomLightOn ? "ON" : "OFF");
    Serial.printf("| 화장실     | %-24s |\n", visitNames[visit]);
    Serial.printf("| 환풍기     | %-24s |\n", fanConfirmed ? "확인" : "미확인");
    Serial.printf("| session    | %-24s |\n", sessionKnown ? sessionId.c_str() : "(없음)");
    Serial.printf("| 마지막 cyc | %-24d |\n", lastCycle);
    Serial.printf("| warning    | %-24s |\n", warnText.c_str());
    Serial.printf("| 외출 감지  | %-24s |\n", awayNames[awayState]);   // [외출 감지]
    Serial.printf("| 시각       | %-24s |\n", nowText().c_str());
    Serial.println("+------------+--------------------------+");
  } else {
    logLine("STAT", String("부저=") + buzzNames[buzzMode] + " 조명=" + (roomLightOn ? "ON" : "OFF")
            + " 화장실=" + visitNames[visit] + " 환풍기=" + (fanConfirmed ? "확인" : "미확인")
            + " session=" + sessionId + " cycle=" + String(lastCycle) + " warning=" + warnText
            + " away=" + awayNames[awayState]);   // [외출 감지]
  }
}

String nowText() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return "--:--:--";
  char buf[10];
  strftime(buf, sizeof(buf), "%H:%M:%S", &t);
  return String(buf);
}

// 시험: s 입력 후 경과 시간 ("+31.2s"), 시험 전에는 "-"
String elapsedText() {
  if (testNo == 0) return "-";
  float sec = (millis() - testStartMs) / 1000.0;
  return "+" + String(sec, 1) + "s";
}

void callback(char* topic, byte* payload, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }

  if (String(topic) == pirTopic) {
    sendData(pirTopic, msg);
    handlePirReport(payload, length);
  }
  else if (String(topic) == statusTopic) {
    sendData(statusTopic, msg);
    if (msg == "ready") {
      logLine("STAT", "화장실 대기 상태(ready) 수신");   // 조명은 끄지 않음 (07:30에만 OFF)
    }
  }
}

// ===== PIR 보고 처리 (판단 → 표 한 줄 출력 → 실행 순서) =====
void handlePirReport(byte* payload, unsigned int length) {
  // 1. 파싱과 필드 확인
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, (const char*)payload, length);
  if (err) {
    logLine("PIR", "JSON 파싱 실패 → 무시");
    return;
  }
  if (!doc["session"].is<const char*>() || !doc["cycle"].is<int>() || !doc["phase"].is<const char*>()
      || !doc["pir"].is<int>() || !doc["fan"].is<int>() || !doc["exit"].is<int>()) {
    logLine("PIR", "필드 누락 또는 형식 오류 → 무시");
    return;
  }

  String session = doc["session"].as<String>();
  int cycle = doc["cycle"];
  String phase = doc["phase"].as<String>();
  int pir  = doc["pir"];
  int fan  = doc["fan"];
  int exitF = doc["exit"];

  if (session.length() == 0 || (pir != 0 && pir != 1) || (fan != 0 && fan != 1) || (exitF != 0 && exitF != 1)
      || (phase != "prepare" && phase != "active")) {
    logLine("PIR", "값 범위 오류 → 무시");
    return;
  }

  // 2. start 전 보고는 무시
  if (!routineStarted) {
    printReportRow(cycle, phase, pir, fan, exitF, "start 전 보고 → 무시");
    return;
  }

  // 3. session 정하기
  String prefix = "";
  if (!sessionKnown) {
    sessionId = session;
    sessionKnown = true;
    lastCycle = cycle;
    if (phase == "prepare") {
      printReportRow(cycle, phase, pir, fan, exitF, "session 기억 (" + sessionId + ")");
      return;
    }
    prefix = "prepare 유실, session 확정 / ";
  } else {
    if (session != sessionId) {
      printReportRow(cycle, phase, pir, fan, exitF, "다른 session → 무시");
      return;
    }
    // 4. 중복(또는 이전) cycle 무시
    if (cycle <= lastCycle) {
      printReportRow(cycle, phase, pir, fan, exitF, "이미 처리한 cycle → 무시");
      return;
    }
    lastCycle = cycle;
  }

  if (phase != "active") {
    printReportRow(cycle, phase, pir, fan, exitF, "prepare → 판단 안 함");
    return;
  }

  // 5. 입장 판정: 알람 이후 첫 active pir=1
  if (visit == VISIT_WAIT_ENTRY) {
    if (alarmStarted && pir == 1) {
      String result = prefix + "입장 확인 → 기상 알람 OFF";
      if (fan == 1) result += " + 환풍기 확인(ACK)";
      printReportRow(cycle, phase, pir, fan, exitF, result);

      visit = VISIT_INSIDE;
      if (buzzMode != BUZZ_OFF) buzzerOff("입장 확인 (cycle " + String(cycle) + ")");
      if (fan == 1) confirmFan(cycle);   // 입장 보고의 fan=0으로는 다시 안 울림
    } else if (!alarmStarted) {
      printReportRow(cycle, phase, pir, fan, exitF, prefix + "알람 전 → 입장 판단 안 함");
    } else {
      printReportRow(cycle, phase, pir, fan, exitF, prefix + "입장 대기 → 알람 유지");
    }
    return;
  }

  // 6. 입장 후: 무엇을 할지 먼저 정하기
  bool doFanConfirm = (fan == 1);
  bool doFanBuzz    = (!doFanConfirm && visit == VISIT_INSIDE && !fanConfirmed && buzzMode != BUZZ_FAN);
  bool keepFanBuzz  = (!doFanConfirm && visit == VISIT_INSIDE && !fanConfirmed && buzzMode == BUZZ_FAN);
  bool fanAfter     = fanConfirmed || doFanConfirm;
  bool doExit       = (visit == VISIT_INSIDE && fanAfter && pir == 0 && exitF == 1);
  bool exitBlocked  = (visit == VISIT_INSIDE && !fanAfter && pir == 0 && exitF == 1);

  String result = prefix;
  if (doFanConfirm) result += "환풍기 확인(ACK)";
  if (doFanBuzz)    result += "환풍기 미확인 → 부저 ON";
  if (keepFanBuzz)  result += "환풍기 미확인 → 부저 유지";
  if (doExit)       result += String(result.length() > prefix.length() ? " + " : "") + "퇴장 확정 → 방 화면";
  if (exitBlocked)  result += " (exit=1이나 환풍기 미확인 → 퇴장 아님)";
  if (result.length() == prefix.length()) result += (visit == VISIT_LEFT) ? "퇴장 후 → 변화 없음" : "변화 없음";

  printReportRow(cycle, phase, pir, fan, exitF, result);

  // 7. 실행
  if (doFanConfirm) confirmFan(cycle);
  if (doFanBuzz)    buzzerOn(BUZZ_FAN, "환풍기 미확인 (cycle " + String(cycle) + ")");
  if (doExit) {
    visit = VISIT_LEFT;
    logLine("PIR", "화장실 상태: INSIDE → LEFT (퇴장 확정, B 사이클 종료)");
    // 방 조명은 여기서 끄지 않음 → 도착 목표 시각(07:30)에 OFF
    sendData(displayTopic, "room");   // 방 노트북 화면 전환
    if (warnActive) stopWarn("퇴장 확정");
    startAwayWatch();                                   // [외출 감지] 퇴장 확정 → 핫스팟 감시 시작
  }
}

// fan=1: 처음이면 부저 OFF + 확인 상태, 매번 ACK 발행
void confirmFan(int cycle) {
  if (!fanConfirmed) {
    fanConfirmed = true;
    if (buzzMode == BUZZ_FAN) buzzerOff("환풍기 확인 (cycle " + String(cycle) + ")");
  }
  bool ok = client.publish(fanAckTopic, sessionId.c_str(), true);
  logLine("FAN", "fan_ack 발행 " + String(ok ? "성공" : "실패") + " (" + sessionId + ")");
}

// ===== 루틴 시작 (상태 초기화 + start 예약) =====
void beginRoutine(String reason) {
  routineStarted = true;
  alarmStarted = false;
  sessionKnown = false;
  sessionId = "";
  lastCycle = -1;
  visit = VISIT_WAIT_ENTRY;
  fanConfirmed = false;
  if (warnActive) stopWarn("새 루틴 시작");
  if (buzzMode != BUZZ_OFF) buzzerOff("새 루틴 시작");
  if (awayState != AWAY_OFF) stopAwayWatch("새 루틴 시작");   // [외출 감지]
  roomLight(false);

  pendingStart = true;
  logLine("START", "루틴 초기화 + start 예약 (" + reason + ")");
}

void publishPendingStart() {
  if (!pendingStart || !client.connected()) return;
  bool ok = client.publish(controlTopic, "start", false);
  logLine("START", "start 발행 " + String(ok ? "성공" : "실패") + " (B 수신은 B 로그로 확인)");
  if (ok) {
    pendingStart = false;
    printReportHeader();   // 이제부터 B 보고가 오니까 표 머리 출력
  }
}

// ===== 지각 경고 =====
void checkWarn(String reason) {
  if (visit == VISIT_INSIDE) {
    warnActive = true;
    warnStartMs = millis();
    lastWarnSend = 0;
    warnSendCount = 0;
    logLine("WARN", "[측정] 판단(" + reason + "): INSIDE → warning 반복 시작");
  } else if (visit == VISIT_LEFT) {
    logLine("WARN", "판단(" + reason + "): 이미 나옴 → 경고 안 함");
  } else {
    logLine("WARN", "판단(" + reason + "): 입장 기록 없음 → 경고 안 함");
  }
}

void warnUpdate() {
  if (!warnActive) return;
  if (millis() - warnStartMs >= WARN_DURATION_MS) {
    stopWarn("반복 시간 경과");
    return;
  }
  if (!client.connected()) return;
  if (lastWarnSend == 0 || millis() - lastWarnSend >= WARN_INTERVAL_MS) {
    lastWarnSend = millis();
    bool ok = client.publish(controlTopic, "warning", false);
    if (ok) warnSendCount++;
    logLine("WARN", "warning #" + String(warnSendCount) + (ok ? "" : " 실패"));
  }
}

void stopWarn(String reason) {
  warnActive = false;
  logLine("WARN", "warning 반복 종료 (" + reason + "), 총 " + String(warnSendCount) + "회");
}

// ===== 시각 판정 (운영 모드) =====
void checkSchedule() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return;

  // 30초마다 시각 출력 (표 모드에서는 생략해서 화면을 깔끔하게)
  if (!PRETTY_LOG && millis() - lastClockLog >= 30000) {
    lastClockLog = millis();
    logLine("SYS", "현재 시각 " + nowText());
  }

  if (TEST_MODE) return;

  long nowSec    = t.tm_hour * 3600L + t.tm_min * 60 + t.tm_sec;
  long wakeSec   = WAKE_HOUR * 3600L + WAKE_MIN * 60;
  long startSec  = wakeSec - START_BEFORE_SEC;
  long arriveSec = ARRIVE_HOUR * 3600L + ARRIVE_MIN * 60;            // 도착 목표 시각
  long warnSec   = arriveSec - WARN_BEFORE_MIN * 60L;

  if (lastStartDay != t.tm_yday && nowSec >= startSec && nowSec < startSec + TRIGGER_WINDOW_SEC) {
    lastStartDay = t.tm_yday;
    beginRoutine("기상 30초 전");
  }
  if (lastAlarmDay != t.tm_yday && nowSec >= wakeSec && nowSec < wakeSec + TRIGGER_WINDOW_SEC) {
    lastAlarmDay = t.tm_yday;
    alarmStart("기상 시각");
  }
  if (lastWarnDay != t.tm_yday && nowSec >= warnSec && nowSec < warnSec + TRIGGER_WINDOW_SEC) {
    lastWarnDay = t.tm_yday;
    checkWarn("도착 목표 20분 전");
  }
  // 도착 목표 시각(07:30): 방 조명 OFF
  if (lastLightOffDay != t.tm_yday && nowSec >= arriveSec && nowSec < arriveSec + TRIGGER_WINDOW_SEC) {
    lastLightOffDay = t.tm_yday;
    logLine("LIGHT", "도착 목표 시각 → 방 조명 OFF");
    roomLight(false);
    if (awayState != AWAY_OFF) stopAwayWatch("도착 목표 시각");   // [외출 감지] 07:30에 알림 종료
  }
}

// API 호출을 쉬는 구간인지
bool quietNow() {
  if (warnActive) return true;
  if (TEST_MODE) return testWaiting;
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;
  long nowSec   = t.tm_hour * 3600L + t.tm_min * 60 + t.tm_sec;
  long wakeSec  = WAKE_HOUR * 3600L + WAKE_MIN * 60;
  long startSec = wakeSec - START_BEFORE_SEC;
  return (nowSec >= startSec - QUIET_SEC && nowSec <= wakeSec + QUIET_SEC);
}

// 버스 API를 호출해도 되는 시간대인지
bool busAllowedNow() {
  if (TEST_MODE) return true;
  if (lastCall == 0) return true;   // [빠른 표시] 부팅 직후 첫 호출은 시간대와 상관없이 (화면 바로 채우기)
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;
  return (t.tm_hour >= BUS_START_HOUR && t.tm_hour < BUS_END_HOUR);
}

// ===== 시리얼 명령: s = 시험 시작, x = 부저 정지, p = 현재 상태, n = 휴대폰 알림 시험 =====
void checkSerialCommand() {
  if (Serial.available() <= 0) return;
  char c = Serial.read();
  if (c == '\r' || c == '\n') return;

  if (c == 's' && TEST_MODE) {
    startTest();
  } else if (c == 'x') {
    if (buzzMode != BUZZ_OFF) buzzerOff("시리얼 수동 정지(x)");
    else logLine("SYS", "x: 부저가 울리는 중이 아님");
  } else if (c == 'p') {
    printStatus();
  } else if (c == 'n') {                                // [ntfy 추가] 알림만 따로 시험
    pendingNtfy = true;
    logLine("NTFY", "시리얼 n → 휴대폰 알림 시험 예약");
  }
}

void startTest() {
  testNo++;
  testWaiting = true;
  testWarnChecked = false;
  testLightOffDone = false;
  testStartMs = millis();
  if (PRETTY_LOG) Serial.println();
  logLine("TEST", "===== 시험 #" + String(testNo) + " 시작 =====");
  beginRoutine("TEST s 입력");
}

// ===== 버스 =====
void updateBusInfo() {
  HTTPClient http;
  String url = "http://apis.data.go.kr/6410000/busarrivalservice/v2/getBusArrivalListv2?serviceKey="
               + serviceKey + "&stationId=" + stationId + "&format=json";
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.begin(url);
  int code = http.GET();
  if (code != 200) {
    logLine("BUS", "HTTP 오류 " + String(code));
    http.end();
    return;
  }
  String body = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, body)) { logLine("BUS", "JSON 오류"); return; }
  JsonArray list = doc["response"]["msgBody"]["busArrivalList"];

  for (int ch = 0; ch < 3; ch++) {
    String text = "";
    for (int k = 0; k < 3; k++) {
      String target = channelRoutes[ch][k];
      String line = target + "번 : 도착 정보 없음";
      for (JsonObject bus : list) {
        String name = bus["routeName"].as<String>();
        if (name == target) {
          String tt = bus["predictTime1"].as<String>();
          if (tt != "") line = name + "번 : " + tt + "분 후 (" + bus["locationNo1"].as<String>() + "정거장 전)";
          break;
        }
      }
      text += line + "<br>";
    }
    if (ch == 0) {                                      // [ntfy 추가] ch1을 휴대폰용으로 저장
      busTextForPhone = text;
      busTextForPhone.replace("<br>", "\n");
    }
    lastBusText[ch] = text;                             // [빠른 표시] USB 재전송용 저장
    client.publish(channelTopics[ch], text.c_str(), true);   // retain
    sendData(channelTopics[ch], text);
  }
  logLine("BUS", "ch1~3 발행 완료");
}

// ===== 날씨 =====
void updateWeather() {
  HTTPClient http;
  String url = "http://api.openweathermap.org/data/2.5/forecast?lat=" WEATHER_LAT "&lon=" WEATHER_LON "&appid="
               + weatherKey + "&units=metric&lang=kr&cnt=1";
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.begin(url);
  int code = http.GET();
  if (code != 200) {
    logLine("WTHR", "HTTP 오류 " + String(code));
    http.end();
    return;
  }
  String body = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, body)) { logLine("WTHR", "JSON 오류"); return; }

  float temp  = doc["list"][0]["main"]["temp"];
  String desc = doc["list"][0]["weather"][0]["description"].as<String>();
  float pop   = doc["list"][0]["pop"];

  JsonDocument out;
  out["temp"] = round(temp * 10) / 10.0;
  out["desc"] = desc;
  out["pop"]  = (int)round(pop * 100);
  String msg;
  serializeJson(out, msg);

  lastWeatherMsg = msg;                                 // [빠른 표시] USB 재전송용 저장
  client.publish(weatherTopic, msg.c_str(), true);   // retain
  sendData(weatherTopic, msg);
  weatherTextForPhone = String(round(temp * 10) / 10.0, 1) + "° " + desc
                        + " / 강수 " + String((int)round(pop * 100)) + "%";   // [ntfy 추가]
  logLine("WTHR", String(round(temp * 10) / 10.0, 1) + "° " + desc + " 강수 " + String((int)round(pop * 100)) + "%");
}

// ===== [빠른 표시] 마지막 버스·날씨를 10초마다 USB로 다시 보내기 (API 호출 아님) =====
// Node-RED를 배포하거나 새로 켜도 10초 안에 화면이 채워짐
// 같은 버스 내용은 Node-RED가 걸러서 카운트다운이 초기화되지 않음
void resendCached() {
  if (PRETTY_LOG) return;
  if (millis() - lastResend < RESEND_INTERVAL) return;
  lastResend = millis();
  for (int ch = 0; ch < 3; ch++) {
    if (lastBusText[ch] != "") sendData(channelTopics[ch], lastBusText[ch]);
  }
  if (lastWeatherMsg != "") sendData(weatherTopic, lastWeatherMsg);
}

// ===== [ntfy 추가] 휴대폰 알림 보내기 =====
void sendNtfy() {
  if (!pendingNtfy) return;
  if (scanRunning) return;   // [외출 감지] WiFi 검색 중에는 HTTP를 미루기 (검색 끝나면 전송)
  pendingNtfy = false;       // 실패해도 한 번만 시도 (알림이 계속 오는 것 방지)

  String message = "집을 나섰어요! 버스 확인하세요\n" + weatherTextForPhone + "\n" + busTextForPhone;

  HTTPClient http;
  http.setConnectTimeout(HTTP_TIMEOUT_MS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.begin(ntfyUrl);
  http.addHeader("Title", "Godsaeng Helper");   // 제목은 영어로 (한글 헤더는 깨질 수 있음)
  http.addHeader("Tags", "bus");               // 알림에 버스 이모지 표시
  int code = http.POST(message);               // 본문(한글 가능)이 알림 내용
  http.end();

  logLine("NTFY", "휴대폰 알림 " + String(code == 200 ? "성공" : "실패") + " (HTTP " + String(code) + ")");
}

// ===== [외출 감지] 핫스팟 감시 =====
// 퇴장 확정 때 호출: 감시 시작
void startAwayWatch() {
  awayState = AWAY_WATCHING;
  beaconSeenOnce = false;
  missCount = 0;
  lastScanMs = 0;          // 바로 첫 검색
  ntfySendCount = 0;
  logLine("AWAY", String("핫스팟 감시 시작 (") + beaconSsid + ")");
}

void stopAwayWatch(String reason) {
  awayState = AWAY_OFF;    // 진행 중인 검색은 awayUpdate에서 끝까지 받아서 정리
  logLine("AWAY", "감시 종료 (" + reason + "), 보낸 알림 " + String(ntfySendCount) + "회");
}

// loop에서 계속 호출: 검색 결과 확인 → 새 검색 시작 → 1분 알림
void awayUpdate() {
  // 1. 진행 중인 검색이 끝났는지 확인
  if (scanRunning) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;   // 아직 검색 중 → 다음 loop에서 다시 확인
    scanRunning = false;

    bool found = false;
    for (int i = 0; i < n; i++) {         // n이 음수(실패)면 반복 안 함
      if (WiFi.SSID(i) == beaconSsid) {
        found = true;
        break;
      }
    }
    WiFi.scanDelete();                    // 검색 결과 메모리 정리
    lastScanMs = millis();                // [3초 주기] 검색이 끝난 시점부터 3초 쉬기 (버스·날씨·ntfy가 끼어들 틈)

    if (n == WIFI_SCAN_FAILED) logLine("AWAY", "검색 실패 → 이번 결과 무시");
    else handleScanResult(found);
  }

  if (awayState == AWAY_OFF) return;

  // 2. 3초마다 새 검색 시작 (비동기: 바로 돌아옴)
  if (lastScanMs == 0 || millis() - lastScanMs >= SCAN_INTERVAL_MS) {
    lastScanMs = millis();
    int r = WiFi.scanNetworks(true);      // true = 비동기 검색
    scanRunning = (r == WIFI_SCAN_RUNNING);
    if (!scanRunning) logLine("AWAY", "검색 시작 실패 → 3초 뒤 다시");
  }

  // 3. 외출 확정 후 1분마다 알림
  if (awayState == AWAY_LEFT && millis() - lastNtfyMs >= NTFY_INTERVAL_MS) {
    requestNtfy("1분 주기");
  }
}

// 검색 한 번의 결과로 판단
void handleScanResult(bool found) {
  if (awayState == AWAY_OFF) return;      // 감시가 끝난 뒤 늦게 온 결과는 무시

  if (awayState == AWAY_WATCHING) {
    if (found) {
      beaconSeenOnce = true;
      missCount = 0;
      logLine("AWAY", "핫스팟 보임 → 집 안");
    } else if (!beaconSeenOnce) {
      logLine("AWAY", "핫스팟을 아직 한 번도 못 봄 → 판단 보류 (이름·켜짐 확인)");
    } else {
      missCount++;
      logLine("AWAY", "핫스팟 안 보임 (" + String(missCount) + "/" + String(MISS_LIMIT) + ")");
      if (missCount >= MISS_LIMIT) {
        awayState = AWAY_LEFT;
        logLine("AWAY", "외출 확정 → 휴대폰 알림 시작");
        requestNtfy("외출 확정");
      }
    }
  } else if (awayState == AWAY_LEFT) {
    if (found) stopAwayWatch("핫스팟 다시 보임 (집에 돌아옴)");
  }
}

// 알림 한 번 예약 (실제 전송은 sendNtfy)
void requestNtfy(String reason) {
  pendingNtfy = true;
  lastNtfyMs = millis();
  ntfySendCount++;
  logLine("NTFY", "알림 예약 #" + String(ntfySendCount) + " (" + reason + ")");
  if (TEST_MODE && ntfySendCount >= TEST_NTFY_MAX) {
    stopAwayWatch("시험 모드 최대 " + String(TEST_NTFY_MAX) + "회");   // 이번 알림은 그대로 전송됨
  }
}

// ===== 방 조명 (RGB 흰색) =====
void roomLight(bool on) {
  digitalWrite(RGB_R, on ? HIGH : LOW);
  digitalWrite(RGB_G, on ? HIGH : LOW);
  digitalWrite(RGB_B, on ? HIGH : LOW);
  if (roomLightOn != on) logLine("LIGHT", String("방 조명 ") + (on ? "ON" : "OFF"));
  roomLightOn = on;
}

// ===== 부저 =====
void alarmStart(String reason) {
  alarmStarted = true;
  roomLight(true);
  buzzerOn(BUZZ_WAKE, reason);
}

void buzzerOn(int mode, String reason) {
  buzzMode = mode;
  digitalWrite(BUZZER_POWER, HIGH);
  lastBeep = millis();
  logLine(mode == BUZZ_WAKE ? "ALARM" : "BUZZ", "[측정] 부저 ON (" + String(buzzNames[mode]) + ") - " + reason);
}

void buzzerOff(String reason) {
  int before = buzzMode;
  buzzMode = BUZZ_OFF;
  ledcWrite(channel, 0);
  digitalWrite(BUZZER_POWER, LOW);
  logLine(before == BUZZ_WAKE ? "ALARM" : "BUZZ", "[측정] 부저 OFF (" + String(buzzNames[before]) + ") - " + reason
          + " millis=" + String(millis()));
}

void buzzerUpdate() {
  if (buzzMode == BUZZ_OFF) return;
  if (millis() - lastBeep >= BEEP_INTERVAL) {
    lastBeep = millis();
    beepState = !beepState;
    if (beepState) ledcWrite(channel, 125);   // 125 = 소리 크기(duty)
    else           ledcWrite(channel, 0);
  }
}

void loop() {
  if (!client.connected()) mqttReconnect();
  client.loop();

  checkSerialCommand();
  checkSchedule();
  publishPendingStart();

  if (testWaiting && millis() - testStartMs >= TEST_ALARM_DELAY_MS) {
    testWaiting = false;
    alarmStart("TEST: start 후 30초");
  }
  if (testNo > 0 && !testWarnChecked && millis() - testStartMs >= TEST_WARN_DELAY_MS) {
    testWarnChecked = true;
    checkWarn("TEST: start 후 3분");
  }
  // 시험: s 후 4분 → 방 조명 OFF (07:30 역할)
  if (testNo > 0 && !testLightOffDone && millis() - testStartMs >= TEST_LIGHT_OFF_DELAY_MS) {
    testLightOffDone = true;
    logLine("LIGHT", "TEST: start 후 4분(도착 목표 역할) → 방 조명 OFF");
    roomLight(false);
  }

  warnUpdate();
  buzzerUpdate();
  awayUpdate();     // [외출 감지] 핫스팟 감시 (퇴장 후에만 동작)
  sendNtfy();       // [ntfy 추가] 예약된 알림이 있으면 전송
  resendCached();   // [빠른 표시] 마지막 버스·날씨를 10초마다 USB로 다시 보냄

  if (!quietNow() && !scanRunning) {   // [외출 감지] WiFi 검색 중에는 API 호출 미루기
    if (busAllowedNow() && (lastCall == 0 || millis() - lastCall >= CALL_INTERVAL)) {
      lastCall = millis();
      updateBusInfo();
    }
    if (lastWeather == 0 || millis() - lastWeather >= WEATHER_INTERVAL) {
      lastWeather = millis();
      updateWeather();
    }
  }
}