#pragma once

#include <stdint.h>

struct PanelSettingsV1 {
  char broker[96] = "";
  uint16_t port = 1883;
  char user[64] = "";
  char password[64] = "";
  char topic[128] = "";
  char jsonField[48] = "Aspecto";
  uint8_t brightness = 32;

  struct Indication {
    char value[64];
    char glyph;
  };
  Indication indications[8] = {
      {"Apagado", ' '}, {"Ruta1", '1'}, {"Ruta2", '2'}, {"Ruta3", '3'},
  };
};

struct PanelSettings : PanelSettingsV1 {
  uint8_t matrixSize = 8;
};
