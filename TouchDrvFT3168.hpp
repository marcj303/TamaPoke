#pragma once

// Minimal FT3168 touch driver (I2C) for the Waveshare AMOLED-2.06.
// The interface matches the SensorLib calls the sketch makes: setPins,
// begin, reset, getPoint, setMaxCoordinates, setMirrorXY and setSwapXY.
// Register map: Waveshare Arduino_FT3x68.h (Arduino_DriveBus library).
// SensorLib TouchDrvFT6X36 does not list the FT3168 chip ID.

#include <Arduino.h>
#include <Wire.h>

class TouchDrvFT3168 {
 public:
  // The sketch attaches the INT pin itself.
  void setPins(int rst, int irq) {
    _rst = rst;
    (void)irq;
  }

  bool begin(TwoWire &wire, uint8_t addr, int sda, int scl) {
    _wire = &wire;
    _addr = addr;
    _wire->begin(sda, scl);
    reset();
    _wire->beginTransmission(_addr);
    if (_wire->endTransmission() != 0) return false;
    _id = _readReg(FT3168_DEVICE_ID);
    // Monitor mode: the chip scans, reports touches and pulses INT.
    // After reset it reports no touches until this is written.
    _writeReg(FT3168_POWER_MODE, FT3168_POWER_MONITOR);
    delay(20);
    return true;
  }

  // Pulse timing from the Waveshare driver.
  void reset() {
    if (_rst < 0) return;
    pinMode(_rst, OUTPUT);
    digitalWrite(_rst, HIGH);
    delay(1);
    digitalWrite(_rst, LOW);
    delay(20);
    digitalWrite(_rst, HIGH);
    delay(50);
  }

  // Register 0xA0. 0x03 = FT3168.
  uint8_t getDeviceId() const { return _id; }

  void setMaxCoordinates(uint16_t x, uint16_t y) {
    _xMax = x;
    _yMax = y;
  }
  void setMirrorXY(bool mirrorX, bool mirrorY) {
    _mirrorX = mirrorX;
    _mirrorY = mirrorY;
  }
  void setSwapXY(bool swap) { _swapXY = swap; }

  // Returns the number of touch points, 0 for no touch.
  // Reports the first point only. Writes 0,0 when there is no touch.
  uint8_t getPoint(int16_t *x, int16_t *y, uint8_t point = 0) {
    (void)point;
    *x = 0;
    *y = 0;
    uint8_t d[5];
    if (!_readBlock(FT3168_FINGER_NUM, d, sizeof(d))) return 0;
    uint8_t touches = d[0] & 0x0F;
    if (touches == 0 || touches > 2) return 0;
    // Coordinates are 12 bits: the low nibble of the high byte holds bits 11:8.
    int16_t px = ((d[1] & 0x0F) << 8) | d[2];
    int16_t py = ((d[3] & 0x0F) << 8) | d[4];
    if (_swapXY) {
      int16_t t = px;
      px = py;
      py = t;
    }
    if (_mirrorX) px = (int16_t)_xMax - 1 - px;
    if (_mirrorY) py = (int16_t)_yMax - 1 - py;
    *x = px;
    *y = py;
    return touches;
  }

 private:
  static const uint8_t FT3168_FINGER_NUM = 0x02;  // then X1H, X1L, Y1H, Y1L
  static const uint8_t FT3168_DEVICE_ID = 0xA0;
  static const uint8_t FT3168_POWER_MODE = 0xA5;
  static const uint8_t FT3168_POWER_MONITOR = 0x01;

  TwoWire *_wire = nullptr;
  uint8_t _addr = 0x38;
  int _rst = -1;
  uint8_t _id = 0;
  uint16_t _xMax = 410, _yMax = 502;
  bool _mirrorX = false, _mirrorY = false, _swapXY = false;

  void _writeReg(uint8_t reg, uint8_t val) {
    _wire->beginTransmission(_addr);
    _wire->write(reg);
    _wire->write(val);
    _wire->endTransmission();
  }

  uint8_t _readReg(uint8_t reg) {
    uint8_t v = 0;
    return _readBlock(reg, &v, 1) ? v : 0;
  }

  bool _readBlock(uint8_t reg, uint8_t *buf, uint8_t len) {
    _wire->beginTransmission(_addr);
    _wire->write(reg);
    if (_wire->endTransmission() != 0) return false;
    if (_wire->requestFrom(_addr, len) != len) return false;
    for (uint8_t i = 0; i < len; i++) buf[i] = _wire->read();
    return true;
  }
};
