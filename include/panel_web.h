#pragma once

#include <Ethernet.h>

#include "panel_settings.h"

class PanelWeb {
public:
  void begin();
  void reset();
  bool busy() { return static_cast<bool>(client); }
  bool poll(PanelSettings &settings, bool mqttConnected);

private:
  // Algunos cores ESP32 requieren Server::begin(uint16_t).
  class HttpServer : public EthernetServer {
  public:
    HttpServer() : EthernetServer(80) {}
    using EthernetServer::begin;
    // En otros cores esta sobrecarga no pertenece a la clase base.
    void begin(uint16_t) { EthernetServer::begin(); }
  };

  HttpServer server;
  EthernetClient client;
  String request;
  unsigned int bodyStart = 0;
  unsigned int contentLength = 0;
  uint32_t startedAt = 0;
  String token;

  bool readHeaders();
  bool save(PanelSettings &settings);
  void page(const PanelSettings &settings, bool mqttConnected);
  void respond(const char *status, const char *body);
};
