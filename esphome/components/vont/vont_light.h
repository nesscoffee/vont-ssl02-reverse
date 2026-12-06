#pragma once

#include <array>
#include <cmath>
#include <string>
#include "esphome/components/light/light_output.h"
#include "esphome/components/uart/uart.h"

namespace esphome::vont {

class VontLightOutput : public light::LightOutput, public uart::UARTDevice {
 public:
  light::LightTraits get_traits() override {
    light::LightTraits traits;
    traits.set_supported_color_modes({light::ColorMode::RGB});
    return traits;
  }

  uint8_t get_mode() const { return mode_; }

  bool write_byte_property(int property, int value) {
    if (value < 0 || value > 255) return false;
    switch (property) {
      case 1:
      case 11:
        if (value > 1) return false;
        break;
      case 3:
        if (value > 100) return false;
        break;
      case 7:
        if (value < 1 || value > 100) return false;
        break;
      case 2:
        if (value > 4) return false;
        break;
      case 4:
        if (value < 1 || value > 16) return false;
        break;
      case 8:
        if (value > 1) return false;
        break;
      case 9:
        if (value < 1 || value > 2) return false;
        break;
      default:
        return false;
    }
    if (property == 2) mode_ = value;
    // Hardware comparison: writing microphone sensitivity selects mode 01.
    if (property == 3) mode_ = 1;
    std::array<uint8_t, 13> frame{
        0xAA, 0x55, 0, 13, 0, 0, 0x80, 0x83,
        0, uint8_t(property), uint8_t(property == 1 || property == 11 ? 9 : 1), uint8_t(value), 0};
    this->send_frame_(frame.data(), frame.size());
    return true;
  }

  bool write_scene(int scene) {
    if (scene < 1 || scene > 16) return false;
    std::array<uint8_t, 17> frame{
        0xAA, 0x55, 0, 17, 0, 0, 0x80, 0x83,
        0, 2, 1, 3, 0, 4, 1, uint8_t(scene), 0};
    this->send_frame_(frame.data(), frame.size());
    mode_ = 3;
    return true;
  }

  bool write_diy(int style, int speed, const std::string &colors) {
    if (style < 1 || style > 4 || speed < 2 || speed > 100 ||
        colors.empty() || colors.size() > 69 || (colors.size() + 1) % 7 != 0) return false;
    std::array<uint8_t, 140> frame{};
    frame[0] = 0xAA; frame[1] = 0x55; frame[3] = frame.size();
    frame[6] = 0x80; frame[7] = 0x83;
    frame[9] = 10; frame[10] = 8; frame[12] = 122;
    frame[13] = style; frame[14] = speed;
    // shortcut: ten contiguous nonblack colors; revisit after validating the full renderer.
    for (size_t i = 0; i < (colors.size() + 1) / 7; i++) {
      if (i != 0 && colors[i * 7 - 1] != ' ') return false;
      uint32_t rgb = 0;
      for (size_t j = 0; j < 6; j++) {
        const char c = colors[i * 7 + j];
        int digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else return false;
        rgb = (rgb << 4) | digit;
      }
      if (rgb == 0) return false;
      frame[16 + i * 4] = rgb >> 16;
      frame[17 + i * 4] = rgb >> 8;
      frame[18 + i * 4] = rgb;
    }
    frame[136] = 2; frame[137] = 1; frame[138] = 4;
    this->send_frame_(frame.data(), frame.size());
    mode_ = 4;
    return true;
  }

  void write_state(light::LightState *state) override {
    const auto &values = state->current_values;
    // Telink stores these independently; retain color and brightness when off.
    const auto channel = [state](float value) {
      return uint8_t(std::lround(state->gamma_correct_lut(value) * 255.0f));
    };
    const auto brightness = uint8_t(std::fmax(1.0f, std::lround(state->gamma_correct_lut(values.get_brightness()) * 100.0f)));
    std::array<uint8_t, 28> frame{
        0xAA, 0x55, 0, 28, uint8_t(sequence_ >> 8), uint8_t(sequence_), 0x80, 0x83,
        0, 1, 9, uint8_t(values.is_on()),
        0, 2, 1, mode_,
        0, 6, 5, 0, channel(values.get_red()), channel(values.get_green()), channel(values.get_blue()),
        0, 7, 1, brightness, 0};
    this->send_frame_(frame.data(), frame.size());
  }

 protected:
  void send_frame_(uint8_t *frame, size_t size) {
    frame[4] = uint8_t(sequence_ >> 8);
    frame[5] = uint8_t(sequence_);
    uint8_t sum = 0;
    for (size_t i = 0; i + 1 < size; i++) sum += frame[i];
    frame[size - 1] = sum ^ 0x33;
    this->write_array(frame, size);
    sequence_++;
  }

  // shortcut: last requested mode only; add RX synchronization for physical-button feedback.
  uint8_t mode_{0};
  uint16_t sequence_{0};
};

}  // namespace esphome::vont
