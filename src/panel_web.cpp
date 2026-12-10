#include "panel_web.h"

#include <Preferences.h>
#include <esp_system.h>

#include "panel_font.h"

namespace {
constexpr unsigned int maxHeaders = 2048;
constexpr unsigned int maxBody = 4096;
constexpr uint32_t requestTimeout = 3000;

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool formValue(const String &body, const char *name, char *out, size_t capacity) {
  const size_t nameLength = strlen(name);
  for (unsigned int start = 0; start < body.length();) {
    const int separator = body.indexOf('&', start);
    const unsigned int end = separator < 0 ? body.length() : separator;
    if (start + nameLength < end && body[start + nameLength] == '=' &&
        strncmp(body.c_str() + start, name, nameLength) == 0) {
      size_t used = 0;
      for (unsigned int i = start + nameLength + 1; i < end; ++i) {
        char c = body[i];
        if (c == '+') {
          c = ' ';
        } else if (c == '%') {
          if (i + 2 >= end) return false;
          const int high = hexDigit(body[i + 1]);
          const int low = hexDigit(body[i + 2]);
          if (high < 0 || low < 0) return false;
          c = static_cast<char>(high * 16 + low);
          i += 2;
        }
        if (static_cast<uint8_t>(c) < 32 || used + 1 >= capacity) return false;
        out[used++] = c;
      }
      out[used] = '\0';
      return true;
    }
    start = end + 1;
  }
  return false;
}

bool unsignedNumber(const char *text, uint32_t limit, uint32_t &value) {
  if (!*text) return false;
  value = 0;
  for (; *text; ++text) {
    if (*text < '0' || *text > '9') return false;
    value = value * 10 + (*text - '0');
    if (value > limit) return false;
  }
  return true;
}

void escape(String &html, const char *value) {
  for (; *value; ++value) {
    switch (*value) {
      case '&': html += F("&amp;"); break;
      case '<': html += F("&lt;"); break;
      case '>': html += F("&gt;"); break;
      case '"': html += F("&quot;"); break;
      default: html += *value; break;
    }
  }
}

void input(String &html, const char *name, const char *value, size_t limit,
           const char *type = "text") {
  html += F("<input name=\"");
  html += name;
  html += F("\" type=\"");
  html += type;
  html += F("\" maxlength=\"");
  html += limit;
  html += F("\" value=\"");
  escape(html, value);
  html += F("\">");
}

void field(String &html, const char *label, const char *name, const char *value,
           size_t limit, const char *type = "text") {
  html += F("<label>");
  html += label;
  input(html, name, value, limit, type);
  html += F("</label>");
}
}

void PanelWeb::begin() {
  if (!token.length()) {
    char value[17];
    snprintf(value, sizeof(value), "%08lx%08lx",
             static_cast<unsigned long>(esp_random()),
             static_cast<unsigned long>(esp_random()));
    token = value;
  }
  if (!server) server.begin();
}

void PanelWeb::reset() {
  client.stop();
  request = "";
  bodyStart = 0;
  contentLength = 0;
}

bool PanelWeb::readHeaders() {
  if (request.startsWith("GET / HTTP/1.")) return true;
  if (!request.startsWith("POST / HTTP/1.")) return false;

  int lineStart = request.indexOf("\r\n") + 2;
  while (lineStart < static_cast<int>(bodyStart) - 2) {
    const int lineEnd = request.indexOf("\r\n", lineStart);
    String header = request.substring(lineStart, lineEnd);
    header.toLowerCase();
    if (header.startsWith("content-length:")) {
      String length = header.substring(15);
      length.trim();
      uint32_t parsed;
      if (!unsignedNumber(length.c_str(), maxBody, parsed) || !parsed || contentLength) return false;
      contentLength = parsed;
    }
    if (header.startsWith("transfer-encoding:")) return false;
    lineStart = lineEnd + 2;
  }
  return contentLength != 0;
}

bool PanelWeb::poll(PanelSettings &settings, bool mqttConnected) {
  if (!client) {
    client = server.accept();
    if (!client) return false;
    client.setConnectionTimeout(150);
    startedAt = millis();
  }

  if (millis() - startedAt >= requestTimeout) {
    reset();
    return false;
  }

  for (unsigned int count = 0; count < 256 && client.available(); ++count) {
    const int byte = client.read();
    if (byte < 0) break;
    if (!request.concat(static_cast<char>(byte))) {
      reset();
      return false;
    }
    if (!bodyStart && request.endsWith("\r\n\r\n")) {
      bodyStart = request.length();
      if (!readHeaders()) {
        respond("400 Bad Request", "Petición no válida.");
        reset();
        return false;
      }
    }
    if (bodyStart && request.length() == bodyStart + contentLength) {
      const bool changed = contentLength && save(settings);
      if (!contentLength) {
        page(settings, mqttConnected);
      } else if (changed) {
        client.print(F("HTTP/1.1 303 See Other\r\nLocation: /\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"));
      }
      reset();
      return changed;
    }
    if (!bodyStart && request.length() >= maxHeaders) {
      respond("431 Request Header Fields Too Large", "Cabeceras demasiado grandes.");
      reset();
      return false;
    }
  }

  if (!client.connected() && !client.available()) reset();
  return false;
}

bool PanelWeb::save(PanelSettings &settings) {
  const String body = request.substring(bodyStart);
  PanelSettings next = settings;
  char submittedToken[17], password[sizeof(next.password)], number[6];
  uint32_t parsed;
  if (!formValue(body, "token", submittedToken, sizeof(submittedToken)) ||
      token != submittedToken) {
    respond("403 Forbidden", "Abre de nuevo la página de configuración.");
    return false;
  }
  if (!formValue(body, "broker", next.broker, sizeof(next.broker)) ||
      !formValue(body, "topic", next.topic, sizeof(next.topic)) ||
      !formValue(body, "user", next.user, sizeof(next.user)) ||
      !formValue(body, "password", password, sizeof(password)) ||
      !formValue(body, "json", next.jsonField, sizeof(next.jsonField)) ||
      !formValue(body, "port", number, sizeof(number)) ||
      !unsignedNumber(number, 65535, parsed) || !parsed) {
    respond("400 Bad Request", "Revisa los datos MQTT y el puerto.");
    return false;
  }
  next.port = parsed;
  if (password[0]) strcpy(next.password, password);
  char clearPassword[2];
  if (!next.user[0] || formValue(body, "clear", clearPassword, sizeof(clearPassword))) {
    memset(next.password, 0, sizeof(next.password));
  }

  if (!formValue(body, "brightness", number, sizeof(number)) ||
      !unsignedNumber(number, 255, parsed)) {
    respond("400 Bad Request", "El brillo ha de estar entre 0 y 255.");
    return false;
  }
  next.brightness = parsed;

  if (!formValue(body, "matrixSize", number, sizeof(number)) ||
      !unsignedNumber(number, 16, parsed) || (parsed != 8 && parsed != 16)) {
    respond("400 Bad Request", "Selecciona un tamaño de matriz de 8×8 o 16×16.");
    return false;
  }
  next.matrixSize = parsed;

  unsigned int row = 0;
  for (auto &indication : next.indications) {
    char valueName[8], glyphName[8], glyph[2];
    snprintf(valueName, sizeof(valueName), "value%u", row);
    snprintf(glyphName, sizeof(glyphName), "glyph%u", row++);
    if (!formValue(body, valueName, indication.value, sizeof(indication.value)) ||
        !formValue(body, glyphName, glyph, sizeof(glyph)) ||
        (glyph[0] && glyph[0] != ' ' && panelGlyphIndex(glyph[0]) < 0 &&
         !isWhiteSymbol(glyph[0]) && glyph[0] != '!')) {
      respond("400 Bad Request", "Usa un dígito, una letra A–Z o un código de símbolo del panel por fila.");
      return false;
    }
    indication.glyph = indication.value[0] ? (glyph[0] ? glyph[0] : ' ') : '\0';
  }

  Preferences preferences;
  if (!preferences.begin("alfanum", false) ||
      preferences.putBytes("settings2", &next, sizeof(next)) != sizeof(next)) {
    respond("500 Internal Server Error", "No se pudieron guardar los ajustes.");
    return false;
  }
  settings = next;
  return true;
}

void PanelWeb::page(const PanelSettings &settings, bool mqttConnected) {
  String html;
  html.reserve(4500);
  html += F("<!doctype html><html lang=es><meta charset=utf-8>"
            "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
            "<title>Alfanumérica Ethernet</title><style>"
            "body{font:16px system-ui;margin:2rem auto;padding:0 1rem;max-width:42rem;color:#17233b;background:#f4f6fa}"
            "fieldset{border:1px solid #c5cedd;border-radius:8px;margin:1.2rem 0;padding:1rem;background:#fff}"
            "label{display:block;margin:.6rem 0}input:not([type=checkbox]),select{display:block;box-sizing:border-box;width:100%;padding:.55rem;border:1px solid #8997ae;border-radius:4px;font:inherit}"
            "table{width:100%;text-align:left}td+td{width:7rem}button{background:#183c73;color:white;padding:.7rem 1rem;border:0;border-radius:5px;font:inherit}"
            "</style><h1>Alfanumérica Ethernet</h1><p>IP ");
  html += Ethernet.localIP().toString();
  html += mqttConnected ? F(" · MQTT conectado") : F(" · MQTT desconectado");
  html += F("</p><form method=post action=/><input type=hidden name=token value=\"");
  html += token;
  html += F("\"><fieldset><legend>MQTT</legend>");
  field(html, "Dirección del broker", "broker", settings.broker, sizeof(settings.broker) - 1);
  field(html, "Puerto", "port", String(settings.port).c_str(), 5);
  field(html, "Usuario", "user", settings.user, sizeof(settings.user) - 1);
  field(html, "Nueva contraseña", "password", "", sizeof(settings.password) - 1, "password");
  html += F("<label><input type=checkbox name=clear value=1> Borrar contraseña guardada</label>");
  field(html, "Topic", "topic", settings.topic, sizeof(settings.topic) - 1);
  field(html, "Campo JSON (vacío para texto plano)", "json", settings.jsonField,
        sizeof(settings.jsonField) - 1);
  html += F("</fieldset><fieldset><legend>Matriz</legend>");
  html += F("<label>Tamaño<select name=matrixSize><option value=8");
  if (settings.matrixSize == 8) html += F(" selected");
  html += F(">8×8</option><option value=16");
  if (settings.matrixSize == 16) html += F(" selected");
  html += F(">16×16</option></select></label>");
  field(html, "Brillo (0 a 255)", "brightness", String(settings.brightness).c_str(), 3);
  html += F("<p>Usa 0–9, A–Z o un código de símbolo. Deja vacío el carácter para apagar la matriz con ese valor.</p>"
            "<table><thead><tr><th>Valor MQTT</th><th>Carácter</th></tr></thead><tbody>");
  unsigned int row = 0;
  for (const auto &indication : settings.indications) {
    char valueName[8], glyphName[8], glyph[] = {indication.glyph, '\0'};
    snprintf(valueName, sizeof(valueName), "value%u", row);
    snprintf(glyphName, sizeof(glyphName), "glyph%u", row++);
    html += F("<tr><td>");
    input(html, valueName, indication.value, sizeof(indication.value) - 1);
    html += F("</td><td>");
    input(html, glyphName, glyph, 1);
    html += F("</td></tr>");
  }
  html += F("</tbody></table></fieldset><button>Guardar ajustes</button></form></html>");
  respond("200 OK", html.c_str());
}

void PanelWeb::respond(const char *status, const char *body) {
  client.print(F("HTTP/1.1 "));
  client.println(status);
  client.print(F("Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                 "Connection: close\r\nContent-Length: "));
  const size_t length = strlen(body);
  client.println(length);
  client.println();
  for (size_t offset = 0; offset < length;) {
    // Ethernet corta las escrituras mayores que el buffer TX del W5500.
    const size_t chunk = min(static_cast<size_t>(1024), length - offset);
    if (client.write(reinterpret_cast<const uint8_t *>(body + offset), chunk) != chunk) break;
    offset += chunk;
  }
}
