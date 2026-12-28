#pragma once

// 이 파일을 secrets.h로 복사한 뒤 실제 값으로 바꾸기. secrets.h는 커밋하지 않기

// WiFi 이름 (2.4GHz)
#define WIFI_SSID "YOUR_WIFI_SSID"

// WiFi 비밀번호
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// MQTT 토픽 앞부분. 공용 브로커이므로 남과 겹치지 않는 값으로 바꾸기
#define MQTT_TOPIC_PREFIX "example/commute"

// MQTT 클라이언트 ID 앞부분
#define MQTT_CLIENT_PREFIX "example-espA"

// 공공데이터포털 버스 도착정보 서비스 키
#define BUS_SERVICE_KEY "YOUR_BUS_SERVICE_KEY"

// 정류소 ID
#define BUS_STATION_ID "YOUR_STATION_ID"

// OpenWeatherMap API 키
#define WEATHER_API_KEY "YOUR_WEATHER_API_KEY"

// 날씨를 볼 위치의 위도 (문자열)
#define WEATHER_LAT "0.0"

// 날씨를 볼 위치의 경도 (문자열)
#define WEATHER_LON "0.0"

// ntfy 알림 주소 (추측하기 어려운 토픽 이름 사용)
#define NTFY_URL "https://ntfy.sh/YOUR_NTFY_TOPIC"

// 외출 감지에 쓸 휴대폰 핫스팟 이름
#define BEACON_SSID "YOUR_PHONE_HOTSPOT"

// 안내판 채널별 버스 노선 3개씩
#define BUS_ROUTES { {"1", "2", "3"}, {"4", "5", "6"}, {"7", "8", "9"} }
