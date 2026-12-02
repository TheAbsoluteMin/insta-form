#include <Arduino.h>
#include <Wire.h>
#include <LSM6DSV16XSensor.h>
#include "char_data.h"

#define RX 17   
#define TX 11   
#define I2C_SDA 13   
#define I2C_SCL 14   
#define IMU_INT1 12   
#define BUTTON 30   
#define CHRG_ADC 29
#define OLED_EN 31
#define OLED_RES 41 
#define FLASH_CS 21 
#define FLASH_SO 22  
#define FLASH_SI 23  
#define FLASH_SCLK 24  
#define BATTERY_ADC 18  
#define USB_DETECT 14  
#define OLED_I2C_ADDR 0x3C

TwoWire uPenWire(NRF_TWIM0, NRF_TWIS0, SPIM0_SPIS0_TWIM0_TWIS0_SPI0_TWI0_IRQn, 29, 28);
LSM6DSV16XSensor imu(&uPenWire, LSM6DSV16X_I2C_ADD_L);

bool imuOn = false, oledOn = false, writing = false, screenOn = true;
uint8_t oledBuffer[512], wordLength = 0, tapCount = 0;
uint16_t count = 0;
Pt2D points[300];
char wordBuffer[21] = "", lastCharacter = '-';
float confidenceLevel = 0, bGx = 0, bGy = 0, bGz = 0, px = 0, py = 0;

void commandScreen(uint8_t c) {
  uPenWire.beginTransmission(OLED_I2C_ADDR);
  uPenWire.write(0x00); uPenWire.write(c);
  uPenWire.endTransmission();
}

void cleanScreen() {
  if (!oledOn) return;
  for (uint8_t p = 0; p < 4; p++) {
    commandScreen(0xB0 + p); commandScreen(0x00); commandScreen(0x10);
    for (uint8_t col = 0; col < 128; col += 16) {
      uPenWire.beginTransmission(OLED_I2C_ADDR);
      uPenWire.write(0x40); uPenWire.write(&oledBuffer[p * 128 + col], 16);
      uPenWire.endTransmission();
    }
  }
}

void screenText(uint8_t x, uint8_t p, const char* s) {
  while (*s && x <= 122) {
    char c = *s++;
    if (c >= 'a' && c <= 'z') c -= 32;
    if (c < 32 || c > 95) c = ' ';
    memcpy(&oledBuffer[p * 128 + x], FONT5X7[c - 32], 5);
    oledBuffer[p * 128 + x + 5] = 0;
    x += 6;
  }
}

void updateScreen() {
  if (!oledOn) return;
  memset(oledBuffer, 0, 512);
  char line[24];
  float bat = ((analogRead(BATTERY_ADC) / 1023.0f) * 3.0f) * 2.0f;
  snprintf(line, sizeof(line), "%s  BAT:%.2fV", writing ? "DRAWING.." : "READY    ", bat); screenText(0, 0, line);
  snprintf(line, sizeof(line), "CHAR: %c  CONF:%3.0f%%", lastCharacter, confidenceLevel); screenText(0, 1, line);
  snprintf(line, sizeof(line), ">%s_", wordBuffer); screenText(0, 2, line);
  screenText(0, 3, "2X:CLR  3X:OLED OFF");
  cleanScreen();
}

void turnOnScreen() {
  if (oledOn) return;

  nrf_gpio_pin_set(OLED_EN);
  delay(20);

  nrf_gpio_cfg_output(OLED_RES);
  nrf_gpio_pin_clear(OLED_RES); delay(15);
  nrf_gpio_pin_set(OLED_RES);   delay(15);

  const uint8_t seq[] = {
    0xAE, 0xA8, 0x1F,
    0xAD, 0x40,
    0xD3, 0x10, 0xA0, 0xC8, 0xA6, 0x40, 0xA4,
    0x81, 0x10,
    0xD9, 0x22, 0xD5, 0x80, 0xDA, 0x10, 0x20, 0x02, 0xDB, 0x30,
    0x8D, 0x12
  };
  for (uint8_t b : seq) commandScreen(b);

  delay(100);
  commandScreen(0xAF);
  oledOn = true;
  updateScreen();
}

void turnOffScreen() {
  if (!oledOn) return;
  commandScreen(0xAE);
  commandScreen(0x8D); commandScreen(0x10);
  delay(100);
  oledOn = false;
}

void setup() {
  nrf_gpio_cfg_output(OLED_EN); nrf_gpio_pin_clear(OLED_EN);
  nrf_gpio_cfg_input(BUTTON, NRF_GPIO_PIN_NOPULL);
  nrf_gpio_cfg_input(CHRG_ADC, NRF_GPIO_PIN_NOPULL);
  nrf_gpio_cfg_input(IMU_INT1, NRF_GPIO_PIN_NOPULL);

  Serial1.begin(115200);
  NRF_UARTE0->ENABLE = 0; NRF_UARTE0->PSELRXD = RX; NRF_UARTE0->PSELTXD = TX;
  NRF_UARTE0->PSELCTS = 0xFFFFFFFF; NRF_UARTE0->PSELRTS = 0xFFFFFFFF; NRF_UARTE0->ENABLE = 8;

  initRecognizer();

  uPenWire.begin();
  NRF_TWIM0->ENABLE = 0; NRF_TWIM0->PSEL.SDA = I2C_SDA; NRF_TWIM0->PSEL.SCL = I2C_SCL; NRF_TWIM0->ENABLE = 6;
  uPenWire.setClock(400000);
  turnOnScreen();

  uint8_t id = 0;
  if (imu.begin() == LSM6DSV16X_OK && imu.ReadID(&id) == LSM6DSV16X_OK && id == 0x70) {
    imu.Enable_X(); imu.Enable_G(); imu.Set_X_ODR(120.0f); imu.Set_G_ODR(120.0f); imu.Set_X_FS(4); imu.Set_G_FS(2000);
    imuOn = true;
    Serial1.println("Hold SW4 to write, Press x2 to clear and x3 to turn OLED Off.");
  }
}

void loop() {
  static uint32_t lastUs = 0, lastBatMs = 0, lastTapMs = 0;
  static bool wasDown = false;
  uint32_t nowMs = millis();

  bool down = (nrf_gpio_pin_read(BUTTON) == 0);

  if (down && !wasDown) {
    delay(20);
    if (nrf_gpio_pin_read(BUTTON) == 0) {
      if (!oledOn) {
        turnOnScreen();
        tapCount = 0;
        Serial1.println("OLED is on.");
      } else {
        tapCount = (nowMs - lastTapMs < 400) ? (tapCount + 1) : 1;
        lastTapMs = nowMs;

        if (tapCount == 2) {
          wordLength = 0; wordBuffer[0] = 0; lastCharacter = '-'; confidenceLevel = 0;
          writing = false; screenOn = true;
        } else if (tapCount >= 3) {
          tapCount = 0; writing = false;
          turnOffScreen();
          Serial1.println("OLED is off.");
        } else {
          writing = true; count = 0; px = 0.0f; py = 0.0f; screenOn = true;
        }
      }
    }
  }

  if (!down && wasDown && writing) {
    writing = false;
    if (count >= 8) {
      lastCharacter = classifyStroke(points, count, &confidenceLevel);
      if (wordLength < 20) { wordBuffer[wordLength++] = lastCharacter; wordBuffer[wordLength] = 0; }
      Serial1.printf("Char '%c' (conf: %.0f%%, pts: %u) -> \"%s\"\n", lastCharacter, confidenceLevel, count, wordBuffer);
    }
    count = 0;
    screenOn = true;
  }
  wasDown = down;

  if (imuOn && micros() - lastUs >= 10000) {
    float dt = (micros() - lastUs) * 1e-6f;
    if (dt > 0.05f) dt = 0.01f;
    lastUs = micros();

    int32_t g[3];
    imu.Get_G_Axes(g);
    float gx = g[0] * 0.001f, gy = g[1] * 0.001f, gz = g[2] * 0.001f;

    if (!writing) {
      bGx = bGx * 0.95f + gx * 0.05f;
      bGy = bGy * 0.95f + gy * 0.05f;
      bGz = bGz * 0.95f + gz * 0.05f;
    } else {
      float cgy = gy - bGy;
      float cgz = gz - bGz;
      px += (-cgz) * dt * 100.0f;
      py += ( cgy) * dt * 100.0f;
      if (count < 300) points[count++] = {px, py};
    }
  }

  if (oledOn && !writing && (screenOn || nowMs - lastBatMs >= 2000)) {
    screenOn = false; lastBatMs = nowMs; updateScreen();
  }
}
