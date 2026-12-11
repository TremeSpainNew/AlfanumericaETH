#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <ArduinoJson.h>
#include <Ethernet.h>
#include <Dhcp.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_idf_version.h>

#include "config.h"
#include "panel_font.h"
#include "panel_web.h"

#if ESP_IDF_VERSION_MAJOR >= 5
// NeoPixel genera en la pila 24 KiB de símbolos RMT para 256 LED RGB.
SET_LOOP_TASK_STACK_SIZE(36 * 1024)
#endif

namespace {
constexpr uint32_t retryInterval = 5000;
constexpr uint16_t packetSize = 2048;

Adafruit_NeoPixel matrix(64, Config::ledPin, NEO_GRB + NEO_KHZ800);
constexpr bool useWifi = Config::wifiSsid[0] != '\0';
EthernetClient ethernetClient;
WiFiClient wifiClient;
Client &mqttClient = useWifi ? static_cast<Client &>(wifiClient) : static_cast<Client &>(ethernetClient);
PubSubClient mqtt(mqttClient);
uint8_t mac[6] = {};
char clientId[24] = {};
bool hasAddress = false;
uint32_t lastNetworkAttempt = 0;
uint32_t lastMqttAttempt = 0;
PanelSettings settings;
PanelWeb web;
MqttStatus mqttStatus;
char displayed = '\0';
char mqttGlyph = ' ';
constexpr uint8_t testFinished = 5;
constexpr uint8_t glyphPreview = 6;
char previewGlyph = ' ';
uint8_t testStep = testFinished;
uint32_t testStartedAt = 0;

uint16_t pixelIndex(uint8_t x, uint8_t y) {
  const uint8_t last = settings.matrixSize - 1;
  if (settings.startCorner & 2) y = last - y;
  const bool rightToLeft = bool(settings.startCorner & 1) != (settings.serpentine && (y & 1));
  if (rightToLeft) x = last - x;
  return y * settings.matrixSize + x;
}

bool rotatedPixel(char glyph, uint8_t x, uint8_t y) {
  switch (settings.rotation) {
    case 1: return panelSymbolPixel(glyph, y, 7 - x);
    case 2: return panelSymbolPixel(glyph, 7 - x, 7 - y);
    case 3: return panelSymbolPixel(glyph, 7 - y, x);
    default: return panelSymbolPixel(glyph, x, y);
  }
}

void show(char glyph) {
  if (glyph == displayed) return;
  displayed = glyph;
  matrix.clear();
  if (glyph != ' ') {
    const uint8_t size = settings.matrixSize;
    const uint8_t scale = size / 8;
    for (uint8_t y = 0; y < size; ++y) {
      for (uint8_t x = 0; x < size; ++x) {
        if (rotatedPixel(glyph, x / scale, y / scale)) {
          matrix.setPixelColor(pixelIndex(x, y), Config::color);
        }
      }
    }
  }
  matrix.show();
}

void showTestCorner(uint8_t step) {
  matrix.clear();
  const uint8_t last = settings.matrixSize - 1;
  const uint8_t x = step == 1 || step == 2 ? last : 0;
  const uint8_t y = step >= 2 ? last : 0;
  matrix.setPixelColor(pixelIndex(x, y), Config::color);
  matrix.show();
}

void updateDisplay() {
  if (testStep == testFinished) {
    show(mqttGlyph);
    return;
  }

  const uint32_t elapsed = millis() - testStartedAt;
  if (testStep == glyphPreview) {
    if (elapsed < 2500) {
      show(previewGlyph);
    } else {
      testStep = testFinished;
      show(mqttGlyph);
    }
    return;
  }
  // Cuatro esquinas de 600 ms, seguidas de la R durante dos segundos.
  const uint8_t step = elapsed < 2400 ? elapsed / 600 : (elapsed < 4400 ? 4 : testFinished);
  if (step == testStep) return;
  testStep = step;
  displayed = '\0';

  if (step == testFinished) {
    show(mqttGlyph);
  } else if (step == 4) {
    show('R');
  } else {
    showTestCorner(step);
  }
}

void applyMatrixSettings() {
  const uint16_t pixels = settings.matrixSize * settings.matrixSize;
  if (matrix.numPixels() != pixels) {
    // Borra también los LED que quedarían fuera al reducir el tamaño.
    matrix.clear();
    matrix.show();
    matrix.updateLength(pixels);
    if (matrix.numPixels() != pixels) Serial.println("Sin memoria para la matriz");
  }
  matrix.setBrightness(settings.brightness);
  displayed = '\0';
  show(' ');
}

void onMessage(char *, uint8_t *payload, unsigned int length) {
  mqttStatus.receivedAt = millis();
  mqttStatus.value[0] = '\0';
  mqttStatus.truncated = false;
  StaticJsonDocument<512> document;
  const char *value = reinterpret_cast<const char *>(payload);
  // Las indicadoras publican texto plano; las señales también pueden enviar JSON.
  unsigned int first = 0;
  while (first < length && (payload[first] == ' ' || payload[first] == '\t' ||
                            payload[first] == '\r' || payload[first] == '\n')) {
    ++first;
  }
  if (settings.jsonField[0] && first < length && payload[first] == '{') {
    const auto error = deserializeJson(document, payload, length);
    JsonString field = document[settings.jsonField].as<JsonString>();
    if (error || field.isNull()) {
      mqttStatus.result = MqttStatus::Result::Invalid;
      mqttGlyph = ' ';
      return;
    }
    value = field.c_str();
    length = field.size();
  }

  const size_t copied = min(static_cast<size_t>(length), sizeof(mqttStatus.value) - 1);
  mqttStatus.truncated = copied < length;
  for (size_t i = 0; i < copied; ++i) {
    const auto byte = static_cast<uint8_t>(value[i]);
    mqttStatus.value[i] = byte < 32 || byte == 127 ? '?' : value[i];
  }
  mqttStatus.value[copied] = '\0';
  mqttStatus.result = MqttStatus::Result::Unmapped;

  for (const auto &indication : settings.indications) {
    if (indication.value[0] && strlen(indication.value) == length &&
        memcmp(indication.value, value, length) == 0) {
      mqttStatus.result = MqttStatus::Result::Mapped;
      mqttGlyph = indication.glyph;
      return;
    }
  }
  mqttGlyph = directionalSpeedGlyph(value, length);
  if (mqttGlyph == ' ' && length == 1) {
    char character = value[0];
    if (character >= 'a' && character <= 'z') character -= 'a' - 'A';
    if (panelGlyphIndex(character) >= 0) mqttGlyph = character;
  }
  if (mqttGlyph != ' ' ||
      (length == 7 && (memcmp(value, "Apagada", 7) == 0 || memcmp(value, "Apagado", 7) == 0))) {
    mqttStatus.result = MqttStatus::Result::Mapped;
  }
}

void retryMqtt() {
  if (mqtt.connect(clientId, settings.user[0] ? settings.user : nullptr,
                   settings.user[0] ? settings.password : nullptr) &&
      mqtt.subscribe(settings.topic, 1)) {
    Serial.printf("Suscrito a %s\n", settings.topic);
    return;
  }

  Serial.printf("Error al conectar o suscribirse por MQTT (%d)\n", mqtt.state());
  mqtt.disconnect();
  mqttClient.stop();
}
}

void setup() {
  Serial.begin(115200);
  Preferences preferences;
  // Abre en escritura para crear el espacio de ajustes en el primer arranque.
  if (preferences.begin("alfanum", false)) {
    PanelSettings saved;
    if (preferences.getBytesLength("settings3") == sizeof(saved) &&
        preferences.getBytes("settings3", &saved, sizeof(saved)) == sizeof(saved) &&
        saved.validLayout()) {
      settings = saved;
    } else {
      PanelSettingsV2 previous;
      if (preferences.getBytesLength("settings2") == sizeof(previous) &&
          preferences.getBytes("settings2", &previous, sizeof(previous)) == sizeof(previous) &&
          (previous.matrixSize == 8 || previous.matrixSize == 16)) {
        static_cast<PanelSettingsV2 &>(settings) = previous;
      } else {
        PanelSettingsV1 original;
        if (preferences.getBytesLength("settings1") == sizeof(original) &&
            preferences.getBytes("settings1", &original, sizeof(original)) == sizeof(original)) {
          static_cast<PanelSettingsV1 &>(settings) = original;
        }
      }
    }
    preferences.end();
  }
  matrix.begin();
  applyMatrixSettings();

  const uint64_t chipId = ESP.getEfuseMac();
  for (uint8_t i = 0; i < sizeof(mac); ++i) {
    mac[i] = static_cast<uint8_t>(chipId >> (8 * i));
  }
  mac[0] = (mac[0] | 0x02) & 0xFE;
  snprintf(clientId, sizeof(clientId), "panel-%012llX",
           static_cast<unsigned long long>(chipId));

  if (useWifi) {
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(Config::wifiSsid, Config::wifiPassword);
    Serial.println("Conectando al Wi-Fi de pruebas");
  } else {
    SPI.begin(Config::ethernetSck, Config::ethernetMiso, Config::ethernetMosi,
              Config::ethernetCs);
    Ethernet.init(Config::ethernetCs);
    ethernetClient.setConnectionTimeout(1500);
  }
  mqtt.setServer(settings.broker, settings.port);
  mqtt.setCallback(onMessage);
  mqtt.setKeepAlive(5);
  mqtt.setSocketTimeout(2);
  if (!mqtt.setBufferSize(packetSize)) {
    Serial.println("Memoria insuficiente para el buffer MQTT");
  }

  lastNetworkAttempt = useWifi ? millis() : millis() - retryInterval;
  lastMqttAttempt = millis() - retryInterval;
}

void loop() {
  const bool wifiReady = useWifi && WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress();
  if (hasAddress && (useWifi ? !wifiReady
                             : Ethernet.linkStatus() == LinkOFF ||
                                   Ethernet.maintain() == DHCP_CHECK_REBIND_FAIL)) {
    mqttGlyph = ' ';
    testStep = testFinished;
    show(' ');
    web.end();
    mqttClient.stop();
    hasAddress = false;
  }

  if (!hasAddress) {
    if (useWifi) {
      hasAddress = wifiReady;
      // Algunas versiones del core no reintentan si la red no estaba disponible al arrancar.
      if (!hasAddress && millis() - lastNetworkAttempt >= 10000) {
        WiFi.reconnect();
        lastNetworkAttempt = millis();
      }
    } else if (millis() - lastNetworkAttempt >= retryInterval) {
      hasAddress = Ethernet.begin(mac, 2500, 1000) != 0;
      lastNetworkAttempt = millis();
      if (!hasAddress) Serial.println("Sin dirección DHCP");
    }
    if (hasAddress) {
      web.begin(useWifi);
      Serial.print("Configuración web: http://");
      Serial.println(useWifi ? WiFi.localIP() : Ethernet.localIP());
    }
  }

  if (hasAddress) {
    const bool mqttConnected = mqtt.loop();
    if (!mqttConnected) mqttGlyph = ' ';

    mqttStatus.connected = mqttConnected;
    mqttStatus.testing = testStep != testFinished;
    mqttStatus.glyph = mqttGlyph;
    mqttStatus.brightness = matrix.getBrightness();
    const auto action = web.poll(settings, mqttStatus);
    if (action == PanelWeb::Action::Saved) {
      mqttStatus = MqttStatus{};
      mqttGlyph = ' ';
      testStep = testFinished;
      mqtt.disconnect();
      applyMatrixSettings();
      mqtt.setServer(settings.broker, settings.port);
      lastMqttAttempt = millis() - retryInterval;
    } else if (action == PanelWeb::Action::Brightness) {
      matrix.setBrightness(web.requestedBrightness());
      if (testStep < 4) {
        showTestCorner(testStep);
      } else {
        const char previousGlyph = displayed;
        displayed = '\0';
        show(previousGlyph);
      }
    } else if (action == PanelWeb::Action::Test) {
      testStartedAt = millis();
      testStep = 0xFF;
    } else if (action == PanelWeb::Action::Preview) {
      previewGlyph = web.previewGlyph();
      testStartedAt = millis();
      testStep = glyphPreview;
    } else if (testStep == testFinished && !mqttConnected && !web.busy() && settings.broker[0] && settings.topic[0] &&
              millis() - lastMqttAttempt >= retryInterval) {
      retryMqtt();
      lastMqttAttempt = millis();
    }
  }
  updateDisplay();
  delay(1);
}
