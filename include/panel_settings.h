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

struct PanelSettingsV2 : PanelSettingsV1 {
  uint8_t matrixSize = 8;
};

struct PanelSettings : PanelSettingsV2 {
  uint8_t rotation = 2;  // Cuartos de vuelta en sentido horario.
  uint8_t startCorner = 0;  // Bit 0: derecha. Bit 1: abajo.
  uint8_t serpentine = 0;

  bool validLayout() const {
    return (matrixSize == 8 || matrixSize == 16) &&
           rotation < 4 && startCorner < 4 && serpentine < 2;
  }
};
