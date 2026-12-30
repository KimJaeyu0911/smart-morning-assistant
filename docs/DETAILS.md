# 상세 설명

[← README로 돌아가기](../README.md)

README에 요약한 통신 구조, 기능, 설정과 한계를 자세히 정리한 문서입니다.

## MQTT 토픽

토픽 앞부분은 `secrets.h`에서 정합니다. 아래는 예시 값입니다.

| 토픽 | 방향 | 내용 | retain |
|---|---|---|:---:|
| `example/commute/control` | A → B | `start`, `warning` | |
| `example/commute/pir` | B → A | `session, cycle, phase, pir, fan, exit` JSON | |
| `example/commute/status` | B → A | 대기 상태 `ready` (ESP_A에 수신 코드만 있고, 현재 ESP_B는 보내지 않음) | |
| `example/commute/fan_ack` | A → B | 환풍기를 확인한 session | O |
| `example/commute/bus/ch1`, `ch2`, `ch3` | A → B | 채널별 노선 3개의 도착 정보 | O |
| `example/commute/weather` | A → B | `temp, desc, pop` JSON | O |

ESP_B는 WiFi를 잠깐씩만 켜므로, 버스와 날씨는 retain으로 발행해 접속하자마자 최신 값을 받게 했습니다.

## 주요 기능

| 기능 | 동작 | 담당 보드 |
|---|---|---|
| 기상 알람 | 정한 시각에 부저와 방 조명을 켬 | ESP_A |
| 알람 해제 | 알람 이후 화장실에서 움직임이 보고되면 부저를 끔 | ESP_B → ESP_A |
| 환풍기 확인 | 입장 후에도 환풍기가 꺼져 있으면 방 부저로 알림 | ESP_A, ESP_B |
| 환풍기 표시 | 습도 94% 이상이면 ON, 80% 이하면 OFF를 LED Matrix에 표시 | ESP_B |
| 지각 경고 | 도착 목표 시각이 가까운데 아직 화장실 안이면 `warning`을 반복 발행 | ESP_A → ESP_B |
| 화장실 조명 | 알람과 함께 켜지고, 퇴장이 확정되면 꺼짐. 그 뒤에는 움직임이 있을 때만 켜짐 | ESP_B |
| 버스·날씨 안내 | 버스는 60초, 날씨는 30분마다 갱신 | ESP_A |
| 외출 알림 | 화장실에서 나온 뒤 휴대폰 핫스팟이 2회 연속 안 보이면 외출로 보고 1분마다 ntfy 알림 | ESP_A |

환풍기는 실제 환풍기를 제어하지 않고 LED Matrix로 동작만 표시합니다.

## 문제 해결: PIR 센서와 WiFi 간섭

**현상:** ESP_B에서 WiFi를 켜면 사람이 없어도 PIR 센서 값이 1로 고정됐습니다.

**원인 좁히기**

| 시험 | 결과 |
|---|---|
| WiFi만 켜고 끄기 | 끄면 정상 |
| PIR 센서를 버튼으로 바꾸기 | WiFi와 상관없이 정상 → 센서 쪽 문제로 판단 |
| 금속 차폐막과 절연테이프 사용 | 반응은 줄었지만 오작동 가능성이 남음 |

**해결:** WiFi를 쓰는 시간과 PIR을 읽는 시간을 나눴습니다. ESP_B는 21초 주기로 움직입니다.

| 주기 안의 시간 | WiFi | 동작 |
|---|---|---|
| 0–13초 | OFF | 센서가 안정될 때까지 PIR 값을 무시 |
| 13–16초 | OFF | PIR 값 수집 |
| 16–21초 | ON | 메시지를 받고 결과를 보고 |

WiFi 송신 출력도 8.5 dBm으로 낮췄습니다.

**이 방식 때문에 추가로 처리한 것**

- **알람이 울리자마자 꺼질 위험:** 첫 주기는 알람 전에 측정한 값입니다. `prepare`로 표시하고 알람 해제 판단에서 뺐습니다.
- **경고를 놓칠 위험:** ESP_B는 주기마다 약 5초만 접속합니다. ESP_A가 `warning`을 1초 간격으로 32초 동안 반복합니다.
- **중복되거나 이전에 보낸 보고:** `session`과 `cycle` 번호로 걸러냅니다.

**남은 문제:** 간섭 자체를 없앤 것은 아닙니다. 21초 중 3초만 측정하므로 짧은 움직임을 놓칠 수 있습니다. 또 화장실에 들어간 뒤 알람이 꺼지기까지 약 5–26초가 걸립니다. 이 시간은 실제로 측정한 값이 아니라 주기와 타이머 값으로 계산한 값입니다.

## 실행 방법

> **확인 범위:** 비밀 값을 `secrets.h`로 분리한 뒤 두 보드 코드를 ESP32 Arduino 코어 2.0.17로 컴파일해 오류가 없는 것을 확인했습니다. 링크와 보드 실행은 확인하지 않았습니다. 두 안내판 플로우는 Node-RED 3에서 예시 데이터를 넣어 화면에 표시되는 것을 확인했습니다. 시리얼 연결은 확인하지 않았습니다.

### 준비물

- ESP32 보드 2대, PIR 센서, DHT11 온습도 센서, 8×8 이상 LED Matrix(IS31FL3731), LED
- PlatformIO 또는 Arduino 개발 환경 (ESP32 Arduino 코어 2.x)
- 공공데이터포털 버스 도착정보 키, OpenWeatherMap 키, ntfy 앱
- Node-RED, `node-red-dashboard` 1.x 계열(Dashboard 2.0 아님), `node-red-node-serialport`

| | ESP_A (방) | ESP_B (화장실) |
|---|---|---|
| 라이브러리 | PubSubClient, ArduinoJson 7 | PubSubClient, DHT sensor library, Adafruit GFX, Adafruit IS31FL3731 |
| 부저 | GPIO 2(전원), 25(PWM) | GPIO 2(전원), 25(PWM) |
| RGB LED | GPIO 12, 13, 14 | GPIO 12, 13, 14 |
| 센서와 출력 | 없음 | PIR 32, 화장실 조명 15, DHT11 26, LED Matrix SDA 21·SCL 22 |

`ledcSetup`과 `ledcAttachPin`을 사용하므로 코어 3.x에서는 컴파일되지 않습니다. 라이브러리의 정확한 버전 기록은 없어 `platformio.ini`는 넣지 않았습니다.

### 순서

1. `esp_a/include`와 `esp_b/include`의 `secrets.example.h`를 각각 같은 폴더에 `secrets.h`로 복사하고 실제 값을 넣습니다. `MQTT_TOPIC_PREFIX`는 두 보드에 같은 값을 씁니다. `secrets.h`는 `.gitignore`에 등록되어 있습니다.
2. `esp_a/src/main.cpp`에서 아래 설정을 확인합니다.
3. 두 보드에 업로드하고 시리얼 모니터를 115200 baud로 엽니다.

| 설정 | 현재 값 | 설명 |
|---|---|---|
| `TEST_MODE` | `true` | `true`면 시리얼에 `s`를 입력해 시험, `false`면 실제 시각에 맞춰 동작 |
| `PRETTY_LOG` | `true` | `true`면 사람이 읽는 표, Node-RED에 연결할 때는 `false` |
| `WAKE_HOUR`, `WAKE_MIN` | 15:49 | 기상 알람 시각 |
| `ARRIVE_HOUR`, `ARRIVE_MIN` | 16:00 | 정류장 도착 목표 시각 |
| `WARN_BEFORE_MIN` | 2 | 도착 목표 몇 분 전에 지각을 판단할지 |

현재 시각 값은 아침 시간이 아니므로 실제로 쓰려면 바꿔야 합니다. 보고서의 운영 기준은 기상 06:30, 도착 07:30, 지각 판단 20분 전입니다. 버스 조회 시간대인 `BUS_START_HOUR`와 `BUS_END_HOUR`도 함께 맞춰야 합니다.

| 시리얼 입력 | 동작 |
|---|---|
| `s` | 시험 시작 (시험 모드에서만) |
| `x` | 부저 정지 |
| `p` | 현재 상태 출력 |
| `n` | 휴대폰 알림 시험 |

ESP_B가 없으면 화장실 입장 보고가 오지 않습니다. 알람이 저절로 꺼지지 않으니 `x`로 멈춰야 합니다. ESP_B는 시리얼에 `r`을 입력하면 재부팅합니다.

### 안내판

![안내판 화면](dashboard.png)

<sub>화장실 안내판에 예시 데이터를 넣은 화면입니다. 방 안내판은 습도와 경고 없이 버스와 날씨를 보여 줍니다. 버스 번호는 실제 노선이 아닙니다.</sub>

1. 방 노트북은 `node_red/room_flow.json`, 화장실 노트북은 `node_red/bathroom_flow.json`을 Node-RED 메뉴의 Import에서 가져옵니다.
2. `ESP_A 수신` 또는 `ESP_B 수신` 노드의 시리얼 포트를 보드가 연결된 포트로 바꿉니다(COM3, COM13은 예시 값).
3. function 노드 맨 위의 `PREFIX`를 `secrets.h`의 `MQTT_TOPIC_PREFIX`와 같게 바꿉니다.
4. Deploy한 뒤 `http://localhost:1880/ui`를 엽니다. 시리얼 모니터가 켜져 있으면 포트가 겹치므로 닫습니다. 방 보드는 `PRETTY_LOG`를 `false`로 바꿔 업로드해야 안내판에 데이터를 보냅니다.

두 보드는 시리얼로 `DATA<탭>토픽<탭>내용` 형식의 줄을 보냅니다. 첫 번째 function 노드가 이 줄을 나누고, 두 번째 노드가 필요한 정보를 하나로 모아 화면에 전달합니다.

## 한계

- **PIR 측정에 공백이 있습니다.** 21초 중 3초만 측정합니다.
- **외출 감지가 핫스팟에 의존합니다.** 휴대폰 핫스팟을 켜 두어야 하고, 이름이 바뀌면 동작하지 않습니다.
- **통신이 공개되어 있습니다.** 공용 MQTT 브로커와 공개 ntfy 토픽을 사용해, 이름을 알면 누구나 볼 수 있습니다. API도 HTTP로 호출합니다.
- **메모리 문제가 생길 수 있습니다.** 버스 API 응답 전체를 매번 저장하고 해석하므로, 오래 켜 두면 메모리가 조각날 수 있습니다.
- **설정을 바꾸려면 다시 업로드해야 합니다.** 기상 시각과 도착 시각이 코드에 들어 있습니다.
- **성능 측정 기록이 부족합니다.** 보고서의 응답 시간은 대부분 코드의 주기와 타이머 값으로 계산한 것입니다.
