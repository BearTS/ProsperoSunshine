// SPDX-License-Identifier: GPL-3.0-only
// Passing the controller between Moonlight devices on the PS5 (input/pass_control.hpp has the rules): who may ask and who
// holds the game's controller, the guest's states into the holder's virtual pad, what the console wants from that pad
// (motors, light bar, trigger effects, the haptic channel's rumble) to whoever drives it, the notices, and the web page's
// answers. Nothing on the console's bus changes: no device comes or goes, nothing is bound, nobody is signed in. A
// controller at the console holding the game (the console's controller table shows one on the profile in front and no pad
// of the host's sits in it) can't pass yet: the host can't read its buttons, and it never binds, unbinds or disconnects
// a device it didn't add.
#include "input/gamepad_map.hpp"
#include "input/pass_control.hpp"
#include "platform/ps5/pad.h"
#include "platform/ps5/profile_seat.h"
#include "sunshine/input_ps5_internal.hpp"
#include "sunshine/platform_ps5.hpp"
#include "src/config.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

using namespace std::literals;

namespace platf {

namespace {

// A device by its name for the notices.
std::string device_name(const std::string &cert) {
    const auto device = paired_device(cert);
    return device.name.empty() ? "A device"s : device.name;
}

// The holder by the profile its controller plays as, else by its device's name.
std::string holder_name(const input_raw_t &input, int h, const std::string &cert) {
    if (h >= 0 && h < MAX_GAMEPADS && input.pads[h] && input.seat[h]) return profile_name(input.seat[h]);
    return device_name(cert);
}

// The slot of the host's pad the game reads: the one seated in the profile in front, or else one the console gave that
// profile (added unbound, prospero::unbound_ok); -1 for none. front: that profile, 0 when the console didn't say.
int holder_slot(const input_raw_t &input, uint32_t &front) {
    front = 0;
    if (ps_profile_foreground(&front) != 0 || !front) {
        front = 0;
        return -1;
    }
    for (int m = 0; m < MAX_GAMEPADS; ++m)
        if (input.pads[m] && input.seat[m] == front) return m;
    for (int m = 0; m < MAX_GAMEPADS; ++m) {
        uint32_t owner = 0;
        if (input.pads[m] && !input.seat[m] && ps_profile_owner(ps_pad_device_id(input.pads[m]), &owner) == 0 && owner == front)
            return m;
    }
    return -1;
}

// A request as the host finds it once slot nr held the ask chord: may it ask (it only watches, its device has no controller
// on the console, it wasn't released from the web page since it last joined), and who holds the game's controller. The
// console is asked only for a slot that may ask.
prospero::PassAsk pass_ask(input_raw_t &input, int nr) {
    prospero::PassAsk asked;
    asked.slot = nr;
    asked.device = input.owner[nr];
    bool own_pad = false;
    for (int m = 0; m < MAX_GAMEPADS && !own_pad; ++m) own_pad = input.pads[m] && input.owner[m] == asked.device;
    asked.watches =
        prospero::may_ask(input.waiting[nr], input.spectating[nr], input.pass_barred[nr], own_pad, !asked.device.empty());
    if (!asked.watches) {
        BOOST_LOG(debug) << "PS5 virtual pad "sv << nr << ": Up+Triangle held, but it doesn't only watch; nothing asked"sv;
        return asked;
    }
    // No game in front (the home screen, the console's own screens): nothing to pass.
    if (!input.game_in_front) return asked;
    uint32_t front = 0;
    if (const int h = holder_slot(input, front); h >= 0) {
        asked.holder_kind = prospero::PassAsk::Holder::stream;
        asked.holder = h;
        asked.holder_device = input.owner[h];
    } else if (front && controller_at_console_on(input, front) == prospero::Answer::yes) {
        asked.holder_kind = prospero::PassAsk::Holder::console;
    }
    return asked;
}

// What happened, for the log (no names: it goes into the report people post).
std::string_view pass_word(prospero::PassNotice notice) {
    using prospero::PassNotice;
    switch (notice) {
    case PassNotice::asked: return "asks for the holder's controller"sv;
    case PassNotice::accepted: return "the holder passed the controller"sv;
    case PassNotice::declined: return "the holder declined"sv;
    case PassNotice::expired: return "the request expired"sv;
    case PassNotice::taken_back: return "the holder took the controller back"sv;
    case PassNotice::guest_left: return "the guest left"sv;
    case PassNotice::holder_gone: return "the holder's controller no longer plays"sv;
    case PassNotice::wait: return "asked again too soon"sv;
    case PassNotice::busy: return "asked while another request waits"sv;
    case PassNotice::passed: return "asked while the controller is passed"sv;
    case PassNotice::at_console: return "asked, but a controller at the console holds the game"sv;
    case PassNotice::nobody: return "asked, but no stream's controller plays as the profile in front"sv;
    }
    return "?"sv;
}

// Does what a step says: at a handover, the holder's controller lets go of everything (nothing either side held stays
// down in the game), the one who stops driving stops feeling it (motors still, trigger effects off), the one who drives
// next gets the light bar anew and the rest as the game sends it, and its input waits until its client lets go of what
// it holds then. Then the notice. Caller holds input.mutex.
void apply_pass(input_raw_t &input, const prospero::PassStep &step) {
    using Hand = prospero::PassStep::Hand;
    if (!step.notice && step.hand == Hand::none) return;
    const int g = step.guest, h = step.holder;
    const bool slots = g >= 0 && g < MAX_GAMEPADS && h >= 0 && h < MAX_GAMEPADS;
    // The holder's controller from neutral; its feedback as if nothing had been sent, so that the next read of what the
    // console wants goes out to whoever drives it now.
    const auto restart_holder = [&] {
        if (input.pads[h]) ps_pad_neutral(input.pads[h]);
        input.touch[h].clear();
        input.back[h] = input.ps_held[h] = false;
        input.combo[h] = {};
        input.switch_since[h] = {};
        input.switch_done[h] = false;
        input.motors[h] = {0, 0};
        input.triggers[h] = prospero::triggers_off;
        input.colors[h] = {};
    };
    // Whether a slot's client held something in its last state: then it has to let go first once it gets the controller.
    const auto holds = [&](int nr) {
        const gamepad_state_t &last = input.last_state[nr];
        return prospero::wakes_pad(last.buttonFlags, last.lt, last.rt, last.lsX, last.lsY, last.rsX, last.rsY);
    };
    if (slots && step.hand != Hand::none) {
        input.touch[g].clear();
        input.combo[g] = {};
        input.ps_held[g] = false;
        input.pass_waits = false;
        switch (step.hand) {
        case Hand::to_guest:
            feedback_off(input, h);
            restart_holder();
            input.pass_gate[h] = false;
            input.pass_gate[g] = holds(g);
            break;
        // ended: the holder's controller is about to go (or went); while it is still there it lets go as well, as the
        // console may refuse to remove it (release_pads).
        case Hand::to_holder:
        case Hand::ended:
            feedback_off(input, g);
            restart_holder();
            input.pass_gate[g] = false;
            input.pass_gate[h] = holds(h);
            break;
        case Hand::none: break;
        }
    }
    if (!step.notice) return;
    BOOST_LOG(info) << "PS5 pass: "sv << pass_word(*step.notice) << (g >= 0 ? " (guest pad "s + std::to_string(g) : ""s)
                    << (h >= 0   ? ", holder pad "s + std::to_string(h) + ')'
                        : g >= 0 ? ")"s
                                 : ""s);
    const std::string text =
        prospero::pass_notice_text(step, device_name(step.guest_device), holder_name(input, h, step.holder_device));
    if (!text.empty()) ps_notify(text.c_str());
}

// The guest's state into the holder's controller: never PS or Create (also not as a held Select, Windows+Esc or the
// keyboard pad's F1 and F2), never a profile switch (the holder's switch_since isn't touched), nothing while no game is in
// front, and nothing its client held at the handover until it lets go. Caller holds input.mutex.
void drive(input_raw_t &input, int g, const gamepad_state_t &state) {
    const int h = input.pass.holder();
    ps_pad *pad = h >= 0 ? input.pads[h] : nullptr;
    if (!pad) return;
    const auto now = std::chrono::steady_clock::now();
    const bool used = prospero::wakes_pad(state.buttonFlags, state.lt, state.rt, state.lsX, state.lsY, state.rsX, state.rsY);
    if (!input.game_in_front) {
        if (!input.pass_waits) {
            input.pass_waits = true;
            input.touch[g].clear();
            ps_pad_neutral(pad);
            BOOST_LOG(info) << "PS5 virtual pad "sv << g << ": no game in front, its input for another player's controller waits"sv;
        }
        if (used && now - input.pass_waits_told >= prospero::switch_cooldown) {
            input.pass_waits_told = now;
            ps_notify(prospero::pass_waits_text(device_name(input.pass.guest_device())).c_str());
        }
        return;
    }
    if (std::exchange(input.pass_waits, false))
        BOOST_LOG(info) << "PS5 virtual pad "sv << g
                        << ": a game is in front, its input for another player's controller goes through again"sv;
    if (!prospero::neutral_gate(input.pass_gate[g], used, input_from_client())) return;
    uint32_t pressed = state.buttonFlags;
    if (input.touch_combo[g]) {
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        pressed = input.combo[g].apply(pressed, now_ms, config::input.back_button_timeout.count());
    }
    const uint32_t passed = prospero::guest_buttons(pressed);
    if ((pressed & ~passed) && !input.ps_held[g])
        BOOST_LOG(info) << "PS5 virtual pad "sv << g << ": PS or Create ignored, it plays another player's controller"sv;
    input.ps_held[g] = pressed & ~passed;
    const auto mapped = prospero::map_gamepad(passed, state.lt, state.rt, state.lsX, state.lsY, state.rsX, state.rsY);
    const ps_pad_state out{mapped.buttons, mapped.lx, mapped.ly, mapped.rx, mapped.ry, mapped.l2, mapped.r2};
    ps_pad_send(pad, &out);
}

}  // namespace

bool pass_input(input_raw_t &input, int nr, const gamepad_state_t &state) {
    if (input_from_client()) apply_pass(input, input.pass.state(nr, state.buttonFlags, std::chrono::steady_clock::now()));
    if (input.pass.drives(nr)) {
        drive(input, nr, state);
        return true;
    }
    // The holder's input while the guest drives goes to its chords only (the take back); a guest whose request waits
    // doesn't try to join with its own controller meanwhile.
    if (input.pass.withheld(nr) || input.pass.waits(nr)) return true;
    // The holder took its controller back: what it held then stays out of the game until it lets go.
    if (input.pass_gate[nr]) {
        const bool used = prospero::wakes_pad(state.buttonFlags, state.lt, state.rt, state.lsX, state.lsY, state.rsX, state.rsY);
        if (!prospero::neutral_gate(input.pass_gate[nr], used, input_from_client())) return true;
    }
    return false;
}

bool pass_route(input_raw_t &input, int nr, ps_pad *&pad) {
    pad = nullptr;
    if (input.pass.withheld(nr) || input.pass.waits(nr)) return true;
    if (!input.pass.drives(nr)) return false;
    if (input.game_in_front && !input.pass_waits && !input.pass_gate[nr]) pad = input.pads[input.pass.holder()];
    return true;
}

void pass_tick(input_raw_t &input) {
    const auto now = std::chrono::steady_clock::now();
    apply_pass(input, input.pass.tick(now));
    for (const int nr : input.pass.asking(now)) apply_pass(input, input.pass.ask(pass_ask(input, nr), now));
    // Once a second while a request waits or a turn runs: the holder's controller is still there and still plays as the
    // profile in front. Its going is told where it goes (pass_pad_gone); this is the net under that.
    if (input.pass.current() == prospero::PassState::idle || now - input.pass_checked < 1s) return;
    input.pass_checked = now;
    const int h = input.pass.holder();
    uint32_t front = 0;
    if (!input.pads[h]) {
        pass_pad_gone(input, h);
    } else if (input.seat[h] && ps_profile_foreground(&front) == 0 && front && front != input.seat[h]) {
        BOOST_LOG(info) << "PS5 pass: another profile is in front than the holder's"sv;
        apply_pass(input, input.pass.pad_gone(h));  // its controller stays: the holder drives it again from neutral
    }
}

void pass_pad_gone(input_raw_t &input, int nr) {
    apply_pass(input, input.pass.pad_gone(nr));
    input.pass_gate[nr] = false;
}

void pass_slot_gone(input_raw_t &input, int nr) {
    apply_pass(input, input.pass.slot_gone(nr));
    input.pass_gate[nr] = input.pass_barred[nr] = false;
}

std::string pass_hint_for(input_raw_t &input, const std::string &cert) {
    if (cert.empty() || !input.game_in_front || input.pass.current() != prospero::PassState::idle) return {};
    uint32_t front = 0;
    const int h = holder_slot(input, front);
    if (h < 0 || input.owner[h] == cert) return {};
    return prospero::pass_hint(holder_name(input, h, input.owner[h]));
}

prospero::PassAnswer pass_command(prospero::PassAction action, const std::string &guest_cert) {
    auto result =
        action == prospero::PassAction::take_back ? prospero::PassAnswer::not_passed : prospero::PassAnswer::nothing_waits;
    std::lock_guard live(live_input_mutex);
    if (!live_input) return result;
    std::lock_guard lock(live_input->mutex);
    const auto step = live_input->pass.answer(action, guest_cert, result, std::chrono::steady_clock::now());
    if (result == prospero::PassAnswer::done) BOOST_LOG(info) << "PS5 pass: answered from the web page"sv;
    apply_pass(*live_input, step);
    return result;
}

}  // namespace platf
