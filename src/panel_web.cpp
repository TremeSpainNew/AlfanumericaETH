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
void selectField(String &html, const char *label, const char *name, uint8_t selected,
                 const char *const *options, uint8_t count) {
  html += F("<label>");
  html += label;
  html += F("<select name=");
  html += name;
  html += '>';
  for (uint8_t i = 0; i < count; ++i) {
    html += F("<option value=");
    html += i;
    if (i == selected) html += F(" selected");
    html += '>';
    html += options[i];
    html += F("</option>");
  }
  html += F("</select></label>");
}

bool validGlyph(char glyph) {
  return !glyph || glyph == ' ' || panelGlyphIndex(glyph) >= 0 ||
         isWhiteSymbol(glyph) || glyph == '!';
}

void appendPreviewFont(String &html) {
  // Cada fila de ocho píxeles se envía como dos cifras hexadecimales.
  constexpr char hex[] = "0123456789abcdef";
  html += F("<script>const font={");
  for (uint8_t glyph = '!'; glyph <= '~'; ++glyph) {
    if (!validGlyph(glyph)) continue;
    html += glyph; // Código numérico como clave de JavaScript.
    html += F(":\"");
    for (uint8_t y = 0; y < 8; ++y) {
      uint8_t row = 0;
      for (uint8_t x = 0; x < 8; ++x) {
        if (panelSymbolPixel(glyph, x, y)) row |= 0x80 >> x;
      }
      html += hex[row >> 4];
      html += hex[row & 15];
    }
    html += F("\",");
  }
  html += F("};</script>");
}

bool storeSettings(const PanelSettings &settings) {
  Preferences preferences;
  return preferences.begin("alfanum", false) &&
         preferences.putBytes("settings3", &settings, sizeof(settings)) == sizeof(settings);
}

String formatStatus(const PanelSettings &settings, const MqttStatus &status) {
  using Result = MqttStatus::Result;
  String text;
  if (!settings.broker[0] || !settings.topic[0]) {
    text = F("MQTT sin configurar");
  } else {
    text = status.connected ? F("MQTT conectado") : F("MQTT desconectado");
  }

  if (status.result == Result::Waiting) {
    text += F("\nA la espera del primer mensaje");
  } else {
    text += F("\nÚltimo mensaje hace ");
    text += (millis() - status.receivedAt) / 1000;
    text += F(" s");
    if (status.result == Result::Invalid) {
      text += F(" · JSON inválido o campo ausente/no textual");
    } else {
      text += F("\nÚltimo valor: ");
      text += status.value[0] ? status.value : "(vacío)";
      if (status.truncated) text += F("…");
      if (status.result == Result::Unmapped) text += F(" · sin correspondencia");
    }
  }

  text += F("\nMatriz: ");
  if (status.testing) {
    text += F("prueba en curso");
  } else if (status.glyph == ' ' || status.brightness == 0) {
    text += F("apagada");
  } else if (status.glyph == '!') {
    text += F("flecha recta sin cifra");
  } else if (isSpeedArrow(status.glyph)) {
    const bool straight = status.glyph >= 'u';
    const bool right = !straight && status.glyph >= 'k';
    text += straight ? F("recta") : (right ? F("derecha") : F("izquierda"));
    text += ' ';
    const char first = straight ? 'u' : (right ? 'k' : 'a');
    text += (status.glyph - first) * 10;
    text += F(" km/h");
  } else {
    text += status.glyph;
  }
  return text;
}

}

void PanelWeb::begin(bool wifi) {
  useWifi = wifi;
  if (!token.length()) {
    char value[17];
    snprintf(value, sizeof(value), "%08lx%08lx",
             static_cast<unsigned long>(esp_random()),
             static_cast<unsigned long>(esp_random()));
    token = value;
  }
  if (useWifi) {
    wifiServer.begin();
  } else if (!ethernetServer) {
    ethernetServer.begin();
  }
}

void PanelWeb::end() {
  reset();
  if (useWifi) wifiServer.end();
}

void PanelWeb::reset() {
  if (client) {
    client->stop();
    client = nullptr;
  }

  request = "";
  bodyStart = 0;
  contentLength = 0;
}

bool PanelWeb::readHeaders() {
  if (request.startsWith("GET / HTTP/1.") || request.startsWith("GET /status HTTP/1.")) return true;
  if (!request.startsWith("POST / HTTP/1.") &&
      !request.startsWith("POST /test HTTP/1.") && !request.startsWith("POST /preview HTTP/1.") &&
      !request.startsWith("POST /brightness HTTP/1.")) return false;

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

PanelWeb::Action PanelWeb::poll(PanelSettings &settings, const MqttStatus &mqttStatus) {
  if (!client) {
    if (useWifi) {
      wifiClient = wifiServer.accept();
      if (!wifiClient) return Action::None;
      client = &wifiClient;
    } else {
      ethernetClient = ethernetServer.accept();
      if (!ethernetClient) return Action::None;
      ethernetClient.setConnectionTimeout(150);
      client = &ethernetClient;
    }
    startedAt = millis();
  }

  if (millis() - startedAt >= requestTimeout) {
    reset();
    return Action::None;
  }

  for (unsigned int count = 0; count < 256 && client->available(); ++count) {
    const int byte = client->read();
    if (byte < 0) break;
    if (!request.concat(static_cast<char>(byte))) {
      reset();
      return Action::None;
    }
    if (!bodyStart && request.endsWith("\r\n\r\n")) {
      bodyStart = request.length();
      if (!readHeaders()) {
        respond("400 Bad Request", "Petición no válida.");
        reset();
        return Action::None;
      }
    }
    if (bodyStart && request.length() == bodyStart + contentLength) {
      Action action = Action::None;
      if (!contentLength) {
        if (request.startsWith("GET /status ")) {
          respond("200 OK", formatStatus(settings, mqttStatus).c_str(), "text/plain; charset=utf-8");
        } else {
          page(settings, mqttStatus);
        }
      } else {
        const String body = request.substring(bodyStart);
        char submittedToken[17];
        if (!formValue(body, "token", submittedToken, sizeof(submittedToken)) ||
            token != submittedToken) {
          respond("403 Forbidden", "Abre de nuevo la página de configuración.");
        } else if (request.startsWith("POST /test ")) {
          action = Action::Test;
        } else if (request.startsWith("POST /preview ")) {
          char glyph[2];
          if (formValue(body, "glyph", glyph, sizeof(glyph)) && validGlyph(glyph[0])) {
            glyphToPreview = glyph[0] ? glyph[0] : ' ';
            action = Action::Preview;
          } else {
            respond("400 Bad Request", "El carácter no está disponible en la fuente.");
          }
        } else if (request.startsWith("POST /brightness ")) {
          char number[4], saveValue[2];
          uint32_t level;
          const bool persist = formValue(body, "save", saveValue, sizeof(saveValue)) &&
                               strcmp(saveValue, "1") == 0;
          if (!formValue(body, "brightness", number, sizeof(number)) ||
              !unsignedNumber(number, 255, level)) {
            respond("400 Bad Request", "El brillo ha de estar entre 0 y 255.");
          } else {
            PanelSettings next = settings;
            next.brightness = level;
            if (persist && level != settings.brightness && !storeSettings(next)) {
              respond("500 Internal Server Error", "No se pudo guardar la intensidad.");
            } else {
              if (persist) settings.brightness = level;
              brightnessToApply = level;
              action = Action::Brightness;
              if (persist) {
                client->print(F("HTTP/1.1 303 See Other\r\nLocation: /\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"));
              } else {
                client->print(F("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n"));
              }
            }
          }
        } else if (save(body, settings)) {
          action = Action::Saved;
        }
        if (action == Action::Preview) {
          client->print(F("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n"));
        } else if (action == Action::Saved || action == Action::Test) {
          client->print(F("HTTP/1.1 303 See Other\r\nLocation: /\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"));
        }
      }
      reset();
      return action;
    }
    if (!bodyStart && request.length() >= maxHeaders) {
      respond("431 Request Header Fields Too Large", "Cabeceras demasiado grandes.");
      reset();
      return Action::None;
    }
  }

  if (!client->connected() && !client->available()) reset();
  return Action::None;
}

bool PanelWeb::save(const String &body, PanelSettings &settings) {
  PanelSettings next = settings;
  char password[sizeof(next.password)], number[6];
  uint32_t parsed;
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

  if (!formValue(body, "matrixSize", number, sizeof(number)) ||
      !unsignedNumber(number, 16, parsed) || (parsed != 8 && parsed != 16)) {
    respond("400 Bad Request", "Selecciona un tamaño de matriz de 8×8 o 16×16.");
    return false;
  }
  next.matrixSize = parsed;

  if (!formValue(body, "rotation", number, sizeof(number)) || !unsignedNumber(number, 3, parsed)) {
    respond("400 Bad Request", "Selecciona un giro válido.");
    return false;
  }
  next.rotation = parsed;
  if (!formValue(body, "corner", number, sizeof(number)) || !unsignedNumber(number, 3, parsed)) {
    respond("400 Bad Request", "Selecciona una esquina de inicio válida.");
    return false;
  }
  next.startCorner = parsed;
  if (!formValue(body, "serpentine", number, sizeof(number)) || !unsignedNumber(number, 1, parsed)) {
    respond("400 Bad Request", "Selecciona un orden de filas válido.");
    return false;
  }
  next.serpentine = parsed;

  unsigned int row = 0;
  for (auto &indication : next.indications) {
    char valueName[8], glyphName[8], glyph[2];
    snprintf(valueName, sizeof(valueName), "value%u", row);
    snprintf(glyphName, sizeof(glyphName), "glyph%u", row++);
    if (!formValue(body, valueName, indication.value, sizeof(indication.value)) ||
        !formValue(body, glyphName, glyph, sizeof(glyph)) ||
        !validGlyph(glyph[0])) {
      respond("400 Bad Request", "Usa un dígito, una letra A–Z o un código de símbolo del panel por fila.");
      return false;
    }
    indication.glyph = indication.value[0] ? (glyph[0] ? glyph[0] : ' ') : '\0';
  }

  if (!storeSettings(next)) {
    respond("500 Internal Server Error", "No se pudieron guardar los ajustes.");
    return false;
  }
  settings = next;
  return true;
}

void PanelWeb::page(const PanelSettings &settings, const MqttStatus &mqttStatus) {
  String html;
  html.reserve(8000);
  html += F("<!doctype html><html lang=es><meta charset=utf-8>"
            "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
            "<title>Alfanumérica Ethernet</title><style>"
            "body{font:16px system-ui;margin:2rem auto;padding:0 1rem;max-width:42rem;color:#17233b;background:#f4f6fa}"
            "fieldset{border:1px solid #c5cedd;border-radius:8px;margin:1.2rem 0;padding:1rem;background:#fff}"
            "label{display:block;margin:.6rem 0}input:not([type=checkbox]),select{display:block;box-sizing:border-box;width:100%;padding:.55rem;border:1px solid #8997ae;border-radius:4px;font:inherit}"
            "table{width:100%;text-align:left}td+td{width:10rem}button{background:#183c73;color:white;padding:.7rem 1rem;border:0;border-radius:5px;font:inherit}"
            ".glyph-input{display:flex;align-items:center;gap:.45rem}"
            ".glyph-input input{width:2.5rem;flex:none;text-align:center}"
            ".glyph-input canvas{width:24px;height:24px;image-rendering:pixelated;background:#17233b;border-radius:3px}"
            ".glyph-input button{padding:.35rem .5rem}.glyph-input button:disabled{opacity:.5}"
            "#mqtt-status{white-space:pre-wrap;overflow-wrap:anywhere}"
            "</style><h1>Alfanumérica Ethernet</h1><p>IP ");
  html += (useWifi ? WiFi.localIP() : Ethernet.localIP()).toString();
  html += useWifi ? F(" · Wi-Fi") : F(" · Ethernet");
  html += F("</p><section><h2>Diagnóstico MQTT</h2><p id=mqtt-status>");
  escape(html, formatStatus(settings, mqttStatus).c_str());
  html += F("</p></section><form id=brightness-form method=post action=/brightness>"
            "<input type=hidden name=save value=1><input type=hidden name=token value=\"");
  html += token;
  html += F("\"><fieldset><legend>Intensidad de la matriz</legend>"
            "<label>Brillo de 0 a 255 <output id=brightness-value>");
  html += mqttStatus.brightness;
  html += F("</output><input type=range name=brightness min=0 max=255 value=");
  html += mqttStatus.brightness;
  html += F("></label><button>Guardar intensidad</button>"
            "<p id=brightness-status role=status></p></fieldset></form>"
            "<form method=post action=/><input type=hidden name=token value=\"");
  html += token;
  html += F("\"><fieldset><legend>MQTT</legend>");
  field(html, "Dirección del broker", "broker", settings.broker, sizeof(settings.broker) - 1);
  field(html, "Puerto", "port", String(settings.port).c_str(), 5);
  field(html, "Usuario", "user", settings.user, sizeof(settings.user) - 1);
  field(html, "Nueva contraseña", "password", "", sizeof(settings.password) - 1, "password");
  html += F("<label><input type=checkbox name=clear value=1> Borrar contraseña guardada</label>");
  field(html, "Topic", "topic", settings.topic, sizeof(settings.topic) - 1);
  field(html, "Campo para mensajes JSON (opcional)", "json", settings.jsonField,
        sizeof(settings.jsonField) - 1);
  html += F("</fieldset><fieldset><legend>Matriz</legend>");
  html += F("<label>Tamaño<select name=matrixSize><option value=8");
  if (settings.matrixSize == 8) html += F(" selected");
  html += F(">8×8</option><option value=16");
  if (settings.matrixSize == 16) html += F(" selected");
  html += F(">16×16</option></select></label>");
  const char *const rotations[] = {"0°", "90°", "180°", "270°"};
  const char *const corners[] = {"Superior izquierda", "Superior derecha",
                                 "Inferior izquierda", "Inferior derecha"};
  const char *const layouts[] = {"Progresivas", "Zigzag"};
  selectField(html, "Giro del carácter", "rotation", settings.rotation, rotations, 4);
  selectField(html, "Esquina de inicio (DIN)", "corner", settings.startCorner, corners, 4);
  selectField(html, "Orden de las filas", "serpentine", settings.serpentine, layouts, 2);
  html += F("<p>El panel interpreta directamente las letras y los dígitos individuales. "
            "Los códigos I10, D10 y 10 dibujan izquierda, derecha y recta "
            "con la velocidad completa. R muestra la flecha recta sola y Apagada apaga la matriz. "
            "La fuente admite velocidades hasta 90 en pasos de 10. La tabla permite personalizar una indicación y tiene prioridad.</p>"
            "<p>Usa 0–9, A–Z o un código de símbolo. Deja vacío el carácter para apagar la matriz con ese valor. Pulsa Probar en una fila para enviar el carácter sin guardar.</p>"
            "<table><thead><tr><th>Valor MQTT</th><th>Carácter y vista previa</th></tr></thead><tbody>");
  unsigned int row = 0;
  for (const auto &indication : settings.indications) {
    char valueName[8], glyphName[8], glyph[] = {indication.glyph, '\0'};
    snprintf(valueName, sizeof(valueName), "value%u", row);
    snprintf(glyphName, sizeof(glyphName), "glyph%u", row++);
    html += F("<tr><td>");
    input(html, valueName, indication.value, sizeof(indication.value) - 1);
    html += F("</td><td><div class=glyph-input>");
    input(html, glyphName, glyph, 1);
    html += F("<canvas width=8 height=8 aria-hidden=true></canvas>"
              "<button type=button>Probar</button></div></td></tr>");
  }
  html += F("</tbody></table><p id=preview-status role=status></p></fieldset><button>Guardar ajustes</button></form>"
            "<form method=post action=/test><input type=hidden name=token value=\"");
  html += token;
  html += F("\"><p>Guarda los ajustes antes de probar. La prueba ilumina las esquinas "
            "en sentido horario desde la superior izquierda y termina con una R.</p>"
            "<button>Probar matriz</button></form>");
  appendPreviewFont(html);
  html += F("<script>const previewStatus=document.getElementById('preview-status');"
            "for(const row of document.querySelectorAll('.glyph-input')){"
            "const field=row.querySelector('input'),button=row.querySelector('button'),"
            "canvas=row.querySelector('canvas'),ctx=canvas.getContext('2d');"
            "function draw(){const glyph=field.value,bits=font[glyph.charCodeAt(0)];"
            "button.disabled=glyph!==''&&glyph!==' '&&!bits;"
            "ctx.clearRect(0,0,8,8);ctx.fillStyle='#ffb000';"
            "if(bits)for(let y=0;y<8;y++){const line=parseInt(bits.slice(y*2,y*2+2),16);"
            "for(let x=0;x<8;x++)if(line&(128>>x))ctx.fillRect(x,y,1,1);}}"
            "field.addEventListener('input',draw);draw();"
            "button.addEventListener('click',async()=>{button.disabled=true;"
            "try{const r=await fetch('/preview',{method:'POST',body:new URLSearchParams({"
            "token:field.form.elements.token.value,glyph:field.value}),signal:AbortSignal.timeout(3000)});"
            "if(!r.ok)throw Error();previewStatus.textContent='Prueba enviada a la matriz';}"
            "catch{previewStatus.textContent='No se pudo iniciar la prueba';}finally{draw();}});}"
            "const brightnessForm=document.getElementById('brightness-form');"
            "const intensity=brightnessForm.elements.brightness;"
            "let intensityTimer,intensityRequest=Promise.resolve();"
            "intensity.addEventListener('input',()=>{"
            "document.getElementById('brightness-value').value=intensity.value;"
            "clearTimeout(intensityTimer);"
            "intensityTimer=setTimeout(()=>{const value=intensity.value;"
            "intensityRequest=intensityRequest.then(async()=>{"
            "const feedback=document.getElementById('brightness-status');"
            "try{const r=await fetch('/brightness',{method:'POST',body:new URLSearchParams({"
            "token:brightnessForm.elements.token.value,brightness:value}),signal:AbortSignal.timeout(3000)});"
            "if(!r.ok)throw Error();feedback.textContent='';}"
            "catch{feedback.textContent='No se pudo aplicar la intensidad';}});},160);});"
            "brightnessForm.addEventListener('submit',e=>{e.preventDefault();clearTimeout(intensityTimer);"
            "intensityRequest.then(()=>brightnessForm.submit());});"
            "const statusBox=document.getElementById('mqtt-status');"
            "async function refresh(){try{const r=await fetch('/status',{cache:'no-store',"
            "signal:AbortSignal.timeout(3000)});if(!r.ok)throw Error();statusBox.textContent=await r.text();}"
            "catch{statusBox.textContent='Sin respuesta del panel';}setTimeout(refresh,2000);}"
            "setTimeout(refresh,2000);</script></html>");
  respond("200 OK", html.c_str());
}

void PanelWeb::respond(const char *status, const char *body, const char *contentType) {
  client->print(F("HTTP/1.1 "));
  client->println(status);
  client->print(F("Content-Type: "));
  client->println(contentType);
  client->print(F("Cache-Control: no-store\r\n"
                 "Connection: close\r\nContent-Length: "));
  const size_t length = strlen(body);
  client->println(length);
  client->println();
  for (size_t offset = 0; offset < length;) {
    // Ethernet corta las escrituras mayores que el buffer TX del W5500.
    const size_t chunk = min(static_cast<size_t>(1024), length - offset);
    const size_t written = client->write(reinterpret_cast<const uint8_t *>(body + offset), chunk);
    if (!written) break;
    offset += written;
  }
}
