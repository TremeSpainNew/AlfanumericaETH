#pragma once

#include <Ethernet.h>
#include <WiFi.h>

#include "panel_settings.h"

struct MqttStatus {
  enum class Result { Waiting, Mapped, Unmapped, Invalid };
  Result result = Result::Waiting;
  uint32_t receivedAt = 0;
  char value[97] = {};
  bool truncated = false;
  bool connected = false;
  bool testing = false;
  char glyph = ' ';
  uint8_t brightness = 0;
};

class PanelWeb {
public:
  void begin(bool wifi);
  void end();
  bool busy() { return client != nullptr; }
  enum class Action { None, Saved, Test, Preview, Brightness };
  uint8_t requestedBrightness() const { return brightnessToApply; }
  char previewGlyph() const { return glyphToPreview; }
  Action poll(PanelSettings &settings, const MqttStatus &mqttStatus);

private:
  // Algunos cores ESP32 requieren Server::begin(uint16_t).
  class HttpServer : public EthernetServer {
  public:
    HttpServer() : EthernetServer(80) {}
    using EthernetServer::begin;
    // En otros cores esta sobrecarga no pertenece a la clase base.
    void begin(uint16_t) { EthernetServer::begin(); }
  };

  HttpServer ethernetServer;
  WiFiServer wifiServer{80};
  EthernetClient ethernetClient;
  WiFiClient wifiClient;
  Client *client = nullptr;
  bool useWifi = false;
  String request;
  unsigned int bodyStart = 0;
  unsigned int contentLength = 0;
  uint32_t startedAt = 0;
  String token;
  uint8_t brightnessToApply = 0;
  char glyphToPreview = ' ';

  void reset();
  bool readHeaders();
  bool save(const String &body, PanelSettings &settings);
  void page(const PanelSettings &settings, const MqttStatus &mqttStatus);
  void respond(const char *status, const char *body,
               const char *contentType = "text/html; charset=utf-8");
};
