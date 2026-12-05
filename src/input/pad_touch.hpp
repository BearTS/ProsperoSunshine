// SPDX-License-Identifier: GPL-3.0-only
// Moonlight touchpad and motion events → what the PS5 virtual DualSense takes.
// Portable so it can be unit-tested on the build host; docs/re/pad-input.md has the layouts.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace prospero {

// moonlight-common-c's Limelight.h.
namespace moonlight {
inline constexpr uint8_t touch_down = 0x01, touch_up = 0x02, touch_move = 0x03, touch_cancel = 0x04, touch_cancel_all = 0x07;
inline constexpr uint8_t motion_accel = 0x01, motion_gyro = 0x02;
}

inline constexpr uint16_t touch_max_x = 1919, touch_max_y = 1079;

// A client's 0..1 on the pad's scale. Written so that anything else off the network, NaN too, ends up in range.
constexpr uint16_t touch_axis(float value, uint16_t max) {
    if (!(value > 0)) return 0;
    if (value >= 1) return max;
    return static_cast<uint16_t>(value * max + 0.5f);
}

// Sunshine gives m/s² and deg/s; the pad takes g and rad/s.
constexpr float accel_to_g(float value) { return value / 9.80665f; }
constexpr float gyro_to_rad(float value) { return value * (3.14159265f / 180.0f); }

struct TouchPoint {
    uint8_t id;
    uint16_t x, y;
};

// The fingers on one pad. Clients name a finger with a 32-bit pointer; the pad wants 7 bits and at most two, and a lifted
// finger simply leaves the list. A finger can be kept out until it lifts (hold_out, drop): passing the controller hands
// the pad to another client with nothing down, and a finger that was down then mustn't come back as a new contact when it
// moves.
class PadTouch {
public:
    // True if the list changed. A third finger and events that aren't about contact (hover, button only) change nothing,
    // nor does a finger kept out, until it lifts (or goes down anew).
    bool update(uint8_t event, uint32_t pointer, float x, float y) {
        if (event == moonlight::touch_down) let_in(pointer);
        if (event != moonlight::touch_cancel_all && kept_out(pointer)) {
            if (event == moonlight::touch_up || event == moonlight::touch_cancel) let_in(pointer);
            return false;
        }
        switch (event) {
        case moonlight::touch_down:
        case moonlight::touch_move: {
            const TouchPoint scaled{0, touch_axis(x, touch_max_x), touch_axis(y, touch_max_y)};
            if (const int i = find(pointer); i >= 0) {
                points_[i].x = scaled.x;
                points_[i].y = scaled.y;
                return true;
            }
            if (count_ == points_.size()) return false;
            pointers_[count_] = pointer;
            points_[count_] = scaled;
            points_[count_].id = next_id_;
            next_id_ = (next_id_ + 1) & 0x7f;
            count_++;
            return true;
        }
        case moonlight::touch_up:
        case moonlight::touch_cancel: {
            const int i = find(pointer);
            if (i < 0) return false;
            remove(i);
            return true;
        }
        case moonlight::touch_cancel_all: {
            const bool had = count_;
            clear();
            return had;
        }
        default:
            return false;
        }
    }

    void clear() {
        count_ = 0;
        out_count_ = 0;
    }
    // The fingers down now leave the list and are kept out until they lift.
    void hold_out() {
        for (uint8_t i = 0; i < count_; ++i) keep_out(pointers_[i]);
        count_ = 0;
    }
    // An event whose finger reaches no pad (its input goes nowhere for now): a finger down or moving is kept out until it
    // lifts, a lifted one is forgotten.
    void drop(uint8_t event, uint32_t pointer) {
        switch (event) {
        case moonlight::touch_down:
        case moonlight::touch_move:
            if (const int i = find(pointer); i >= 0) remove(i);
            keep_out(pointer);
            break;
        case moonlight::touch_up:
        case moonlight::touch_cancel:
            if (const int i = find(pointer); i >= 0) remove(i);
            let_in(pointer);
            break;
        case moonlight::touch_cancel_all: clear(); break;
        default: break;
        }
    }
    uint8_t count() const { return count_; }
    const std::array<TouchPoint, 2> &points() const { return points_; }

private:
    void remove(int i) {
        if (i == 0 && count_ == 2) {
            pointers_[0] = pointers_[1];
            points_[0] = points_[1];
        }
        count_--;
    }
    bool kept_out(uint32_t pointer) const {
        for (uint8_t i = 0; i < out_count_; ++i)
            if (out_[i] == pointer) return true;
        return false;
    }
    // At most four: a client has a finger or two down; a fifth replaces the oldest.
    void keep_out(uint32_t pointer) {
        if (kept_out(pointer)) return;
        if (out_count_ == out_.size()) {
            for (std::size_t i = 1; i < out_.size(); ++i) out_[i - 1] = out_[i];
            --out_count_;
        }
        out_[out_count_++] = pointer;
    }
    void let_in(uint32_t pointer) {
        for (uint8_t i = 0; i < out_count_; ++i)
            if (out_[i] == pointer) {
                for (uint8_t j = i + 1; j < out_count_; ++j) out_[j - 1] = out_[j];
                --out_count_;
                return;
            }
    }

    int find(uint32_t pointer) const {
        for (int i = 0; i < count_; i++) {
            if (pointers_[i] == pointer) return i;
        }
        return -1;
    }

    std::array<TouchPoint, 2> points_{};
    std::array<uint32_t, 2> pointers_{};
    uint8_t count_ = 0;
    uint8_t next_id_ = 0;
    std::array<uint32_t, 4> out_{};  // fingers kept out until they lift
    uint8_t out_count_ = 0;
};

}
