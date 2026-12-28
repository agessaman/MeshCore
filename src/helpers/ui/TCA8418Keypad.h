#pragma once

#include <Arduino.h>
#include <Wire.h>

// TCA8418 I2C keypad matrix scanner. Setup never blocks, and the chip is reset
// and set up again after any I2C error or if it loses its configuration.
class TCA8418Keypad {
public:
  struct Event {
    uint8_t row, col;
    bool pressed;
  };

  TCA8418Keypad(uint8_t rows, uint8_t cols, int8_t int_pin = -1, int8_t reset_pin = -1, uint8_t addr = 0x34)
      : _rows(rows), _cols(cols), _int_pin(int_pin), _reset_pin(reset_pin), _addr(addr) {}

  void begin(TwoWire& wire) {
    _wire = &wire;
    if (_int_pin >= 0) pinMode(_int_pin, INPUT_PULLUP);
    if (_reset_pin >= 0) pinMode(_reset_pin, OUTPUT);
    startReset();
  }

  bool isReady() const { return _state == State::Ready; }

  // Changes on every (re)start and event overflow, so callers can drop a held key whose release was lost.
  uint8_t generation() const { return _generation; }

  // Call every loop. Returns true when 'event' has been filled in.
  bool poll(Event& event) {
    if (!_wire) return false;
    const uint32_t now = millis();

    if (_state != State::Ready) {
      if (now - _state_at < stateMillis()) return false;
      if (_state == State::ResetLow) {
        if (_reset_pin >= 0) digitalWrite(_reset_pin, HIGH);
        enter(State::ResetWait);
      } else if (_state == State::ResetWait) {
        enter(configure() ? State::Ready : State::Failed);
        _checked_at = _polled_at = now;
      } else {
        startReset();
      }
      return false;
    }

    if (now - _checked_at >= CHECK_MILLIS) {
      _checked_at = now;
      uint8_t rows;
      if (!read(REG_KP_GPIO1, rows)) return fail();
      if (rows != rowMask()) {  // the chip lost power and is back at its defaults
        startReset();
        return false;
      }
    }

    // The interrupt only shortens the wait: a missed one must not stall the keypad.
    const bool was_draining = _draining;
    const bool signaled = _int_pin >= 0 && digitalRead(_int_pin) == LOW;
    if (!_draining && !signaled && now - _polled_at < POLL_MILLIS) return false;
    _polled_at = now;

    uint8_t code;
    if (!read(REG_KEY_EVENT_A, code)) return fail();
    _draining = code != 0;
    if (!_draining) {
      if (!was_draining && !signaled) return false;
      uint8_t status;
      if (!read(REG_INT_STAT, status) || !write(REG_INT_STAT, 0x1F)) return fail();
      if (status & INT_OVERFLOW) _generation++;  // events were dropped, maybe a release
      return false;
    }

    const uint8_t index = (code & 0x7F) - 1;
    event.row = index / 10;
    event.col = index % 10;
    event.pressed = code & 0x80;
    return event.row < _rows && event.col < _cols;
  }

private:
  enum class State : uint8_t { ResetLow, ResetWait, Ready, Failed };

  static constexpr uint8_t REG_CFG = 0x01;
  static constexpr uint8_t REG_INT_STAT = 0x02;
  static constexpr uint8_t INT_OVERFLOW = 0x08;
  static constexpr uint8_t REG_KEY_EVENT_A = 0x04;
  static constexpr uint8_t REG_KP_GPIO1 = 0x1D;  // rows 0-7
  static constexpr uint8_t REG_KP_GPIO2 = 0x1E;  // columns 0-7
  static constexpr uint32_t POLL_MILLIS = 25;
  static constexpr uint32_t CHECK_MILLIS = 2000;
  static constexpr uint32_t RETRY_MILLIS = 1000;

  uint8_t rowMask() const { return (1 << _rows) - 1; }

  uint32_t stateMillis() const {
    return _state == State::ResetLow ? 5 : _state == State::ResetWait ? 20 : RETRY_MILLIS;
  }

  void enter(State state) {
    _state = state;
    _state_at = millis();
  }

  void startReset() {
    if (_reset_pin >= 0) digitalWrite(_reset_pin, LOW);
    _draining = false;
    _generation++;
    enter(State::ResetLow);
  }

  bool fail() {
    _draining = false;
    _generation++;
    enter(State::Failed);
    return false;
  }

  bool configure() {
    return write(REG_CFG, 0) && write(REG_KP_GPIO1, rowMask()) && write(REG_KP_GPIO2, (1 << _cols) - 1) &&
           write(REG_INT_STAT, 0x1F) && write(REG_CFG, 0x01);  // key event interrupt
  }

  bool write(uint8_t reg, uint8_t value) {
    _wire->beginTransmission(_addr);
    _wire->write(reg);
    _wire->write(value);
    return _wire->endTransmission() == 0;
  }

  bool read(uint8_t reg, uint8_t& value) {
    _wire->beginTransmission(_addr);
    _wire->write(reg);
    if (_wire->endTransmission() != 0 || _wire->requestFrom(_addr, (uint8_t)1) != 1) return false;
    value = _wire->read();
    return true;
  }

  TwoWire* _wire = nullptr;
  uint8_t _rows, _cols;
  int8_t _int_pin, _reset_pin;
  uint8_t _addr;
  State _state = State::Failed;
  bool _draining = false;
  uint8_t _generation = 0;
  uint32_t _state_at = 0, _checked_at = 0, _polled_at = 0;
};
