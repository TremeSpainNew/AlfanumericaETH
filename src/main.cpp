#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include <ArduinoJson.h>
#include <Ethernet.h>
#include <Dhcp.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <SPI.h>

#include "config.h"
#include "panel_font.h"
#include "panel_web.h"

namespace {
constexpr uint32_t retryInterval = 5000;
constexpr uint16_t packetSize = 2048;

Adafruit_NeoPixel matrix(64, Config::ledPin, NEO_GRB + NEO_KHZ800);
EthernetClient ethernetClient;
PubSubClient mqtt(ethernetClient);
uint8_t mac[6] = {};
char clientId[24] = {};
bool hasAddress = false;
uint32_t lastDhcpAttempt = 0;
uint32_t lastMqttAttempt = 0;
PanelSettings settings;
PanelWeb web;
char displayed = '\0';

void show(char glyph) {
  if (glyph == displayed) return;
  displayed = glyph;
  matrix.clear();
  if (glyph != ' ') {
    const uint8_t size = settings.matrixSize;
    const uint8_t scale = size / 8;
    for (uint8_t y = 0; y < size; ++y) {
      for (uint8_t x = 0; x < size; ++x) {
        // Filas progresivas con el carácter girado 180°.
        if (panelSymbolPixel(glyph, (size - 1 - x) / scale, (size - 1 - y) / scale)) {
          matrix.setPixelColor(y * size + x, Config::color);
        }
      }
    }
  }
  matrix.show();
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
  StaticJsonDocument<512> document;
  const char *value = reinterpret_cast<const char *>(payload);
  if (settings.jsonField[0]) {
    const auto error = deserializeJson(document, payload, length);
    JsonString field = document[settings.jsonField].as<JsonString>();
    if (error || field.isNull()) {
      show(' ');
      return;
    }
    value = field.c_str();
    length = field.size();
  }

  for (const auto &indication : settings.indications) {
    if (indication.value[0] && strlen(indication.value) == length &&
        memcmp(indication.value, value, length) == 0) {
      show(indication.glyph);
      return;
    }
  }
  show(' ');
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
  ethernetClient.stop();
}
}

void setup() {
  Serial.begin(115200);
  Preferences preferences;
  if (preferences.begin("alfanum", true)) {
    PanelSettings saved;
    if (preferences.getBytesLength("settings2") == sizeof(saved) &&
        preferences.getBytes("settings2", &saved, sizeof(saved)) == sizeof(saved) &&
        (saved.matrixSize == 8 || saved.matrixSize == 16)) {
      settings = saved;
    } else {
      PanelSettingsV1 previous;
      if (preferences.getBytesLength("settings1") == sizeof(previous) &&
          preferences.getBytes("settings1", &previous, sizeof(previous)) == sizeof(previous)) {
        static_cast<PanelSettingsV1 &>(settings) = previous;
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

  SPI.begin(Config::ethernetSck, Config::ethernetMiso, Config::ethernetMosi,
            Config::ethernetCs);
  Ethernet.init(Config::ethernetCs);
  ethernetClient.setConnectionTimeout(1500);
  mqtt.setServer(settings.broker, settings.port);
  mqtt.setCallback(onMessage);
  mqtt.setKeepAlive(5);
  mqtt.setSocketTimeout(2);
  if (!mqtt.setBufferSize(packetSize)) {
    Serial.println("Memoria insuficiente para el buffer MQTT");
  }

  lastDhcpAttempt = millis() - retryInterval;
  lastMqttAttempt = millis() - retryInterval;
}

void loop() {
  if (hasAddress && (Ethernet.linkStatus() == LinkOFF ||
                     Ethernet.maintain() == DHCP_CHECK_REBIND_FAIL)) {
    show(' ');
    web.reset();
    ethernetClient.stop();
    hasAddress = false;
  }

  if (!hasAddress && millis() - lastDhcpAttempt >= retryInterval) {
    hasAddress = Ethernet.begin(mac, 2500, 1000) != 0;
    lastDhcpAttempt = millis();
    if (hasAddress) {
      web.begin();
      Serial.print("Configuración web: http://");
      Serial.println(Ethernet.localIP());
    } else {
      Serial.println("Sin dirección DHCP");
    }
  }

  if (hasAddress) {
    const bool mqttConnected = mqtt.loop();
    if (!mqttConnected) show(' ');

    if (web.poll(settings, mqttConnected)) {
      mqtt.disconnect();
      applyMatrixSettings();
      mqtt.setServer(settings.broker, settings.port);
      lastMqttAttempt = millis() - retryInterval;
    } else if (!mqttConnected && !web.busy() && settings.broker[0] && settings.topic[0] &&
               millis() - lastMqttAttempt >= retryInterval) {
      retryMqtt();
      lastMqttAttempt = millis();
    }
  }
  delay(1);
}
