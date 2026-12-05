// SPDX-License-Identifier: GPL-3.0-only
// Sunshine's keyboard and mouse on the PS5: the shared ones and a device's own, seated in its profile, added on first
// use and closed again; Windows+Esc as a controller's PS; text from a client's on-screen keyboard.
#include "sunshine/input_ps5_internal.hpp"
#include "control/device_profiles.hpp"
#include "control/menu_access.hpp"
#include "input/keyboard_map.hpp"
#include "input/profile_rules.hpp"
#include "input/text_typist.hpp"
#include "platform/ps5/kbm.h"
#include "platform/ps5/profile_seat.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using namespace std::literals;

namespace platf {

// Removes a keyboard and mouse (they release what they hold) and forgets their state. Caller holds input.mutex.
static void close_kbm(kbm_t &kbm) {
    const char *whose = kbm.owner.empty() ? "" : " of a device's profile";
    if (kbm.keyboard) {
        const int rc = ps_keyboard_close(kbm.keyboard);
        removed_device();
        BOOST_LOG(info) << "PS5 virtual keyboard"sv << whose << " detached ("sv << rc << ')';
    }
    if (kbm.mouse) {
        const int rc = ps_mouse_close(kbm.mouse);
        removed_device();
        BOOST_LOG(info) << "PS5 virtual mouse"sv << whose << " detached ("sv << rc << ')';
    }
    kbm.keyboard = nullptr;
    kbm.mouse = nullptr;
    kbm.keyboard_bus = kbm.mouse_bus = 0;
    kbm.keyboard_failed = kbm.mouse_failed = false;
    kbm.keyboard_late = kbm.mouse_late = {};
    kbm.keys.clear();
    kbm.text.clear();
    kbm.text_cut = false;
    kbm.mouse_buttons = 0;
    kbm.wheel.clear();
    kbm.tilt.clear();
    kbm.pointer.reset();
}

// A device's own keyboard and mouse go once its last controller leaves. Caller holds input.mutex.
void close_own_kbm(input_raw_t &input, const std::string &owner) {
    for (auto it = input.own.begin(); it != input.own.end();) {
        if ((*it)->owner == owner) {
            close_kbm(**it);
            it = input.own.erase(it);
        } else {
            ++it;
        }
    }
}

void close_keyboard_mouse(input_raw_t &input) {
    close_kbm(input.shared);
    for (auto &kbm : input.own) close_kbm(*kbm);
    input.own.clear();
}

// Each device is added on first use; one that fails is not tried again until the sessions end. The system drops what
// a device reports right after it was added (a key at 0 ms was lost, at 50 ms taken, kbm_probe on 13.00), so the
// first report waits a little, once per session.
constexpr auto device_settle = 150ms;

// A key or button let go within a few ms of going down is not seen: the first key after the settle wait above went
// down and up 1 ms apart and was lost. So a release waits until its press has been in effect this long.
constexpr auto min_hold = 30ms;

static void hold_from(std::chrono::steady_clock::time_point down) { std::this_thread::sleep_until(down + min_hold); }

namespace {
// Whose input this thread passes on (set_input_owner, patch 0022): the session's feedback queue, or null.
thread_local const feedback_queue_t *input_owner = nullptr;
}  // namespace

void set_input_owner(const feedback_queue_t *feedback_queue) { input_owner = feedback_queue; }

bool input_from_client() { return input_owner && *input_owner; }

// Where a device's keyboard and mouse go while none of its controllers sits in a profile (padless_kbm_seat), by device,
// looked at once a second at most; ones not looked at for a minute go. Under input.mutex.
namespace {
struct padless_t {
    uint32_t picked = 0, user = 0;
    bool shared = false, sign_in = false;
    std::chrono::steady_clock::time_point at{};
};
std::map<std::string, padless_t> padless;
bool guest_kbm_told = false;  // the log said once that a guest's keyboard and mouse stay out (until no request or turn)
}  // namespace

void forget_padless_route(const std::string &cert) { padless.erase(cert); }

// Which keyboard and mouse on the console the input this thread passes on gets: the one rule, asked only by the seven
// ways in below (they get null and drop the input).
// - A stream's device, whatever its profiles: its own, seated in the profile its first controller plays as. The console
//   doesn't ask "Who's using this keyboard?" (or mouse), so nobody picks another profile with them, and the player types
//   into text fields as that profile. While none of its controllers is seated (keyboard_mouse_pad = 0 and no gamepad, or
//   before the first press), the profile its first controller would get (padless_kbm_seat): the card's, or the console's
//   user's for a device that can choose freely or isn't set yet streaming a game or the plain "PS5 Screen" (whose keys
//   went to the shared ones before cards; while libSceMbus isn't up they still do, prospero::kbm_route). None for a
//   spectator, a card in use, or a device with a list streaming a game without a controller. Keyboard and mouse that play
//   as a controller of their own (keyboard_pad) are taken before they get here.
// - Input without a stream behind it (Sunshine releasing what a stream held; its nudge of the pointer at a stream's start)
//   may only release, on the shared ones: a device's own ones release everything when they go. Sunshine's key repeat and
//   its delayed left button run on its task pool but carry their stream (patch 0022).
// - The console's menus (control/menu_access.hpp), for a device's own ones whose profile doesn't reach them: a key that
//   opens them (`vk`, opens_console_menu: Print Screen the Create menu, Pause the control center) gets none, and while no
//   game is in front nothing does. They go then, which lets go of everything, and come back seated with the next use once
//   a game is in front; a press meanwhile tells the player why, as for a pad (hold_back).
// - Passing the controller (input/pass_control.hpp, kbm_withheld): while a guest drives the holder's controller, the
//   holder's device's keyboard and mouse where they go with that controller get none but releases. They let go of what
//   they held at the handover (let_go_kbm), so nothing stays down through the turn. The guest's device's own keyboard and
//   mouse get none but releases in the holder's profile, nor the shared ones, while its request waits or it drives
//   (guest_kbm_withheld): it has no controller of its own, so they go where it would sit without one, which can be the
//   holder's profile. They let go there when it asks and when it gets the controller (let_go_kbm), and where they went is
//   looked at anew then (forget_padless_route).
// prospero::kbm_route and prospero::kbm_menus decide. Its profiles, the menus and the profile without a controller are
// read at most once a second. nudge: Sunshine's nudge of the pointer, which alone adds nothing. Caller holds input.mutex.
static kbm_t *kbm_for_input(input_raw_t &input, bool release, uint16_t vk = 0, bool nudge = false) {
    const std::string cert = input_owner && *input_owner ? gamepad_owner(*input_owner) : std::string();
    thread_local std::string cached_cert;
    thread_local std::optional<prospero::ProfileSet> cached_set;
    thread_local std::optional<prospero::MenuProfiles> cached_menus;
    thread_local std::chrono::steady_clock::time_point cached_at{};
    const auto now = std::chrono::steady_clock::now();
    if (!cert.empty() && (cert != cached_cert || now - cached_at > 1s)) {
        cached_set = profiles_of(paired_device(cert).uuid);
        cached_menus = menu_profiles();
        cached_cert = cert;
        cached_at = now;
    }
    uint32_t user = 0;
    int first = -1;  // the device's first pad
    for (int nr = 0; !cert.empty() && nr < MAX_GAMEPADS && !user; ++nr)
        if (input.pads[nr] && input.owner[nr] == cert) {
            user = input.seat[nr];
            first = nr;
        }
    if (input.pass.kbm_withheld(cert, user ? first : -1, release)) return nullptr;
    // None of its controllers sits in a profile: where its first one would (padless_kbm_seat), looked at once a second at
    // most, for whichever thread passes its input on (under input.mutex). Nothing is signed in here: the first device
    // added signs it in (kbm_sign_in). A release, or the nudge without keyboard and mouse of its own yet, goes to those it
    // has.
    bool shared_fallback = false, sign_in = false;
    if (!cert.empty() && !user) {
        if (padless.size() > 16) std::erase_if(padless, [&](const auto &entry) { return now - entry.second.at > 60s; });
        const uint32_t picked = gamepad_picked(*input_owner);
        const auto own = std::find_if(input.own.begin(), input.own.end(), [&](const auto &kbm) { return kbm->owner == cert; });
        const auto found = padless.find(cert);
        const bool known = found != padless.end() && found->second.picked == picked;
        if (release || (nudge && own == input.own.end())) {
            user = own != input.own.end() ? (*own)->user : 0;
            shared_fallback = known && found->second.shared;
        } else {
            padless_t &entry = padless[cert];
            if (!known || now - entry.at > 1s) {
                entry.user = padless_kbm_seat(input, cert, picked, entry.shared, entry.sign_in);
                entry.picked = picked;
                entry.at = now;
            }
            user = entry.user;
            shared_fallback = entry.shared;
            sign_in = entry.sign_in;
        }
    }
    const auto route = prospero::kbm_route(!cert.empty(), release, user != 0, shared_fallback);
    if (input.pass.guest_kbm_withheld(cert, user, route == prospero::KbmRoute::shared, input.pass_as, release)) {
        if (!std::exchange(guest_kbm_told, true))
            BOOST_LOG(info)
                << "PS5 input: the keyboard and mouse of a device that asked for another player's controller don't act in that player's profile"sv;
        return nullptr;
    }
    guest_kbm_told = guest_kbm_told && input.pass.current() != prospero::PassState::idle;
    if (route == prospero::KbmRoute::shared) return &input.shared;
    if (cert.empty()) return nullptr;
    const auto menus = route == prospero::KbmRoute::own
                           ? prospero::kbm_menus(prospero::menu_access(cached_menus, cached_set, user), input.game_in_front,
                                                 release, prospero::opens_console_menu(prospero::vk_usage(vk)))
                           : prospero::KbmMenus::pass;
    const bool waits = menus == prospero::KbmMenus::wait;
    auto it = std::find_if(input.own.begin(), input.own.end(), [&](const auto &kbm) { return kbm->owner == cert; });
    // Its player switched profile, or it lost the one they were in, or it waits for a game: the next use adds them anew
    // where it plays then.
    if (it != input.own.end() && ((*it)->user != user || waits)) {
        if (waits) BOOST_LOG(info) << "PS5 input: no game in front, and the profile of a device's own keyboard and mouse doesn't reach the console's menus: they wait"sv;
        close_kbm(**it);
        input.own.erase(it);
        it = input.own.end();
    }
    if (route == prospero::KbmRoute::none) return nullptr;
    if (waits) {
        if (!release && first >= 0 && now - input.held_told[first] >= prospero::switch_cooldown) {
            input.held_told[first] = now;
            if (launched_open(input, user, false) != prospero::Answer::yes)
                ps_notify((profile_name(user) + " can't use the console's menus. Start a game from Moonlight").c_str());
        }
        return nullptr;
    }
    if (menus == prospero::KbmMenus::drop) {
        BOOST_LOG(info) << "PS5 input: Print Screen or Pause ignored, the keyboard's profile doesn't reach the console's menus"sv;
        return nullptr;
    }
    if (it == input.own.end()) {
        input.own.push_back(std::make_unique<kbm_t>());
        input.own.back()->owner = cert;
        input.own.back()->user = user;
        it = std::prev(input.own.end());
    }
    // Whether its profile still has to be signed in, as last looked at; not for a release, which adds nothing, and never
    // once one of them is on the console.
    if (!release && !(*it)->keyboard && !(*it)->mouse) (*it)->sign_in = sign_in;
    return it->get();
}

// Seats a keyboard or mouse of a device's own in its profile right after adding it, as add_pad does a pad. The bus
// knows them by the add handle with the device type above it, type << 48: 3 for a keyboard (0x3000000660100 in the login
// manager's log), 4 for a mouse (0x4000000670000), or by the bare handle. The form that bound last is tried first: on a
// firmware where only the other one binds, the first form's bind waits for the bus up to 30 ms (MBUS_NO_DEVICE) at every
// add, and that alone would make every bind late. The bind counts from the device's add (prospero::seat_verdict), as a
// pad's does: the login manager looks at the device once the bus announces it, whichever form the host binds it by.
// `bus` gets the id it was seated by.
enum class kbm_seat_t { ok, late, failed };

static kbm_seat_t seat_kbm_device(uint32_t handle, uint32_t user, const char *what, uint64_t type, uint64_t &bus) {
    using std::chrono::steady_clock;
    static bool bare_first[2] = {false, false};  // per type, keyboard and mouse; under input.mutex
    const auto added = steady_clock::now();
    bool &bare = bare_first[type == 4 ? 1 : 0];
    const uint64_t typed = handle | (type << 48);
    const uint64_t forms[] = {bare ? uint64_t{handle} : typed, bare ? typed : uint64_t{handle}};
    int rc = 0;
    bus = 0;
    for (const uint64_t device : forms) {
        int waits = 0;
        rc = ps_profile_bind_counted(device, user, &waits);
        if (rc != 0) continue;
        bare = device == handle;
        const auto took = steady_clock::now() - added;
        if (prospero::seat_verdict(rc, took) == prospero::SeatVerdict::late) {
            BOOST_LOG(warning) << "PS5 virtual "sv << what << " of a device's profile: its bind answered "sv
                               << std::chrono::duration_cast<std::chrono::microseconds>(took).count()
                               << " us after it was added ("sv << waits
                               << " bus waits), by when the console may ask who uses it; it was taken off again"sv;
            return kbm_seat_t::late;
        }
        char text[96];
        std::snprintf(text, sizeof text, "handle %#x, bound as %#llx, %d bus waits", handle,
                      static_cast<unsigned long long>(device), waits);
        BOOST_LOG(info) << "PS5 virtual "sv << what << " of a device's profile seated ("sv << text << ')';
        bus = device;
        return kbm_seat_t::ok;
    }
    BOOST_LOG(warning) << "PS5 virtual "sv << what << " of a device's profile not seated ("sv << rc << "), so it was removed"sv;
    return kbm_seat_t::failed;
}

// Adds a keyboard or a mouse of a kbm_t on first use: the shared ones for the console's user, unbound; a device's own
// ones seated in its profile. One whose bind came late goes off again and is added once more at once
// (prospero::seat_again); late twice, it stays off (prospero::LateGuard) until its device's controller is seated again or
// a second has passed, as every add waits for the bus to settle under the input's lock. One whose add or bind failed
// stays off until the sessions end or its profile changes.
template <typename Device, typename Open, typename Close, typename Id>
static Device *add_kbm_device(input_raw_t &input, kbm_t &kbm, Device *&device, uint64_t &bus, bool &failed,
                              prospero::LateGuard &late, const char *what, uint64_t type, Open open, Close close, Id id) {
    const auto now = std::chrono::steady_clock::now();
    if (device || failed || !late.may_try(now)) return device;
    // Its profile is signed in only now, when one of them is about to be added (kbm_sign_in); a sign-in that fails or has
    // to wait drops this use without marking the device failed.
    if (kbm.user && !kbm_sign_in(input, kbm)) return nullptr;
    for (int round = 0; round < 2; ++round) {
        if (kbm.user) settle_bus();
        // No read of the console's controller table between the add and the bind (seat_mutex).
        std::unique_lock seating(seat_mutex, std::defer_lock);
        if (kbm.user) seating.lock();
        if (const int rc = open(kbm.user ? kbm.user : input.user, &device); rc) {
            BOOST_LOG(error) << "PS5 virtual "sv << what << " failed: "sv << rc;
            device = nullptr;
            failed = true;
            return nullptr;
        }
        const auto seated = kbm.user ? seat_kbm_device(id(device), kbm.user, what, type, bus) : kbm_seat_t::ok;
        if (seating.owns_lock()) seating.unlock();
        if (seated == kbm_seat_t::ok) {
            BOOST_LOG(info) << "PS5 virtual "sv << what << " attached"sv << (kbm.user ? " in its device's profile"sv : ""sv);
            std::this_thread::sleep_for(device_settle);
            return device;
        }
        close(device);
        removed_device();
        device = nullptr;
        if (seated == kbm_seat_t::failed) {
            failed = true;
            return nullptr;
        }
        // Late: added once more at once (prospero::seat_again), the bus has settled by then.
    }
    late.late_twice(std::chrono::steady_clock::now());  // off for late_retry_gap from now, not from before the two tries
    BOOST_LOG(warning) << "PS5 virtual "sv << what
                       << " of a device's profile: its bind came late twice; it stays off until its device's controller is "
                          "seated again, or for a second"sv;
    return nullptr;
}

// The keyboard and the mouse of a kbm_t, added on first use. A release gets the one there is, never a new one.
static ps_keyboard *keyboard_of(input_raw_t &input, kbm_t &kbm, bool release) {
    if (release) return kbm.keyboard;
    return add_kbm_device(input, kbm, kbm.keyboard, kbm.keyboard_bus, kbm.keyboard_failed, kbm.keyboard_late, "keyboard", 3,
                          ps_keyboard_open, ps_keyboard_close, ps_keyboard_device_id);
}

// The keyboard's report: the keys its clients hold and, while a text is typed, that text's key. Caller holds input.mutex.
static void send_keys(kbm_t &kbm) {
    const auto &held = kbm.keys;
    const uint8_t typed = kbm.text.usage();
    if (!typed) {
        ps_keyboard_send(kbm.keyboard, held.modifiers(), held.usages(), held.count());
        return;
    }
    std::array<uint8_t, prospero::KeyboardState::max_keys> usages{};
    const auto count = std::min<uint8_t>(held.count(), prospero::KeyboardState::max_keys - 1);
    std::copy_n(held.usages(), count, usages.begin());
    usages[count] = typed;
    const uint8_t modifiers = held.modifiers() | (kbm.text.shift() ? 0x02 : 0);
    ps_keyboard_send(kbm.keyboard, modifiers, usages.data(), count + 1);
}

static ps_mouse *mouse_of(input_raw_t &input, kbm_t &kbm, bool release) {
    if (release) return kbm.mouse;
    return add_kbm_device(input, kbm, kbm.mouse, kbm.mouse_bus, kbm.mouse_failed, kbm.mouse_late, "mouse", 4, ps_mouse_open,
                          ps_mouse_close, ps_mouse_device_id);
}

static void send_mouse(kbm_t &kbm, ps_mouse *mouse, int dx, int dy, int8_t wheel = 0, int8_t tilt = 0) {
    // A large jump goes out in several reports rather than wrapping around.
    do {
        const auto x = static_cast<int16_t>(std::clamp(dx, -32767, 32767));
        const auto y = static_cast<int16_t>(std::clamp(dy, -32767, 32767));
        ps_mouse_send(mouse, x, y, kbm.mouse_buttons, wheel, tilt);
        dx -= x;
        dy -= y;
        wheel = tilt = 0;
    } while (dx || dy);
}

void let_go_kbm(input_raw_t &input, const std::string &owner, uint32_t user) {
    for (auto &kbm : input.own) {
        if (owner.empty() || kbm->owner != owner || (user && kbm->user != user)) continue;
        const bool keys = !kbm->keys.empty() || !kbm->text.idle();
        const bool buttons = kbm->mouse_buttons != 0;
        kbm->keys.clear();
        kbm->text.clear();
        kbm->text_cut = false;
        kbm->mouse_buttons = 0;
        kbm->wheel.clear();
        kbm->tilt.clear();
        kbm->pointer.reset();
        if (keys && kbm->keyboard) {
            hold_from(kbm->key_down_at);
            send_keys(*kbm);
        }
        if (buttons && kbm->mouse) {
            hold_from(kbm->button_down_at);
            send_mouse(*kbm, kbm->mouse, 0, 0);
        }
        if (keys || buttons) BOOST_LOG(info) << "PS5 input: a device's own keyboard and mouse let go of what they held"sv;
    }
}

void move_mouse(input_t &input, int deltaX, int deltaY) {
    std::lock_guard lock(input->mutex);
    // Sunshine nudges the pointer by a pixel and back at every stream start; that alone does not add a mouse.
    const bool nudge = std::abs(deltaX) <= 1 && std::abs(deltaY) <= 1;
    kbm_t *kbm = kbm_for_input(*input, false, 0, nudge);
    if (!kbm) return;
    if (!kbm->mouse && nudge) return;
    ps_mouse *mouse = mouse_of(*input, *kbm, false);
    if (!mouse) return;
    kbm->pointer.reset();
    send_mouse(*kbm, mouse, deltaX, deltaY);
}

void move_mouse(input_t &input, const touch_port_t &, int deltaX, int deltaY) { move_mouse(input, deltaX, deltaY); }

// The console's pointer is relative only, so a client in absolute mode moves it by the difference to its last position.
void abs_mouse(input_t &input, const touch_port_t &, float x, float y) {
    std::lock_guard lock(input->mutex);
    kbm_t *kbm = kbm_for_input(*input, false);
    if (!kbm) return;
    ps_mouse *mouse = mouse_of(*input, *kbm, false);
    if (!mouse) return;
    const auto last = std::exchange(kbm->pointer, std::pair{x, y});
    if (!last) return;
    send_mouse(*kbm, mouse, static_cast<int>(std::lround(x - last->first)), static_cast<int>(std::lround(y - last->second)));
}

void button_mouse(input_t &input, int button, bool release) {
    const uint8_t bit = prospero::mouse_button_bit(button);
    if (!bit) return;
    std::lock_guard lock(input->mutex);
    kbm_t *kbm = kbm_for_input(*input, release);
    if (!kbm) return;
    const uint8_t buttons = release ? kbm->mouse_buttons & ~bit : kbm->mouse_buttons | bit;
    if (buttons == kbm->mouse_buttons) return;
    ps_mouse *mouse = mouse_of(*input, *kbm, release);
    if (!mouse) return;
    kbm->mouse_buttons = buttons;
    if (release) hold_from(kbm->button_down_at);
    send_mouse(*kbm, mouse, 0, 0);
    if (!release) kbm->button_down_at = std::chrono::steady_clock::now();
}

void scroll(input_t &input, int distance) {
    std::lock_guard lock(input->mutex);
    kbm_t *kbm = kbm_for_input(*input, false);
    if (!kbm) return;
    ps_mouse *mouse = mouse_of(*input, *kbm, false);
    if (!mouse) return;
    if (const int8_t steps = kbm->wheel.add(distance)) send_mouse(*kbm, mouse, 0, 0, steps, 0);
}

void hscroll(input_t &input, int distance) {
    std::lock_guard lock(input->mutex);
    kbm_t *kbm = kbm_for_input(*input, false);
    if (!kbm) return;
    ps_mouse *mouse = mouse_of(*input, *kbm, false);
    if (!mouse) return;
    if (const int8_t steps = kbm->tilt.add(distance)) send_mouse(*kbm, mouse, 0, 0, 0, steps);
}

// Lets go of a keyboard's PS once its Esc came up and, for Windows+Shift+Esc, ps_long_hold is over. Every 10 ms from
// poll_pad_output, and at once when Esc comes up. Caller holds input.mutex.
void release_keyboard_ps(input_raw_t &input) {
    const auto now = std::chrono::steady_clock::now();
    for (int nr = 0; nr < MAX_GAMEPADS; ++nr) {
        if (!input.keyboard_ps[nr] || !input.keyboard_ps_up[nr] || now < input.keyboard_ps_until[nr]) continue;
        input.keyboard_ps[nr] = input.keyboard_ps_up[nr] = false;
        input.keyboard_ps_until[nr] = {};
        if (input.pads[nr]) apply_gamepad(&input, nr, input.last_state[nr], false);
    }
}

// Windows+Esc on the keys of a device that has a controller (the on-screen one of Moonlight for iPhone and iPad, say):
// PS on its first controller, held while Esc is (Windows+Shift+Esc: ps_long_hold at least), with that controller's rules
// for PS (its role, the console's menus), and Esc doesn't reach the keyboard. Without a controller of the device Esc goes
// on as Esc. Returns whether the key was the chord's. Caller holds input.mutex.
static bool keyboard_ps(input_t &input, uint16_t vk, bool release) {
    const std::string cert = input_owner && *input_owner ? gamepad_owner(*input_owner) : std::string();
    if (cert.empty()) return false;
    auto &[chord, nr] = input->ps_chords.try_emplace(cert, prospero::PsChord{}, -1).first->second;
    const auto action = chord.key(vk, release);
    switch (action) {
        case prospero::PsChord::Action::pass:
            return false;
        case prospero::PsChord::Action::swallow:
            return true;
        case prospero::PsChord::Action::press:
        case prospero::PsChord::Action::press_long: {
            const bool held = action == prospero::PsChord::Action::press_long;
            for (int m = 0; m < MAX_GAMEPADS && nr < 0; ++m)
                if (input->pads[m] && input->owner[m] == cert) nr = m;
            if (nr < 0) {
                chord.cancel();
                return false;
            }
            // The holder's controller while another device's player drives it (input/pass_control.hpp): its PS would
            // wait there for the take-back and reach the console with it. Swallowed, as its keys are meanwhile.
            if (input->pass.withheld(static_cast<std::size_t>(nr))) {
                BOOST_LOG(info) << "PS5 virtual pad "sv << nr << ": Windows+Esc ignored, another player drives this controller"sv;
                chord.cancel();
                nr = -1;
                return true;
            }
            BOOST_LOG(info) << "PS5 virtual pad "sv << nr << ": Windows+"sv << (held ? "Shift+"sv : ""sv)
                            << "Esc on its device's keyboard, PS"sv << (held ? " held"sv : ""sv);
            input->keyboard_ps[nr] = true;
            input->keyboard_ps_up[nr] = false;
            input->keyboard_ps_until[nr] = held ? std::chrono::steady_clock::now() + prospero::ps_long_hold
                                                : std::chrono::steady_clock::time_point{};
            apply_gamepad(&*input, nr, input->last_state[nr], false);
            return true;
        }
        case prospero::PsChord::Action::release:
            // The pad went meanwhile (free_gamepad let go of its PS), or another took its slot: nothing to let go. A held
            // PS whose time isn't over yet goes with release_keyboard_ps.
            if (nr >= 0 && input->keyboard_ps[nr] && input->owner[nr] == cert) {
                input->keyboard_ps_up[nr] = true;
                release_keyboard_ps(*input);
            }
            nr = -1;
            return true;
    }
    return false;
}

void keyboard_update(input_t &input, uint16_t modcode, bool release, uint8_t, bool) {
    std::lock_guard lock(input->mutex);
    if (keyboard_ps(input, modcode, release)) return;
    kbm_t *kbm = kbm_for_input(*input, release, modcode);
    if (!kbm) return;
    // Only a key that changes what is held asks for the keyboard (an unmapped key or a repeat adds none).
    auto keys = kbm->keys;
    if (!keys.update(modcode, release)) return;
    ps_keyboard *keyboard = keyboard_of(*input, *kbm, release);
    if (!keyboard) return;
    kbm->keys = keys;
    if (release) hold_from(kbm->key_down_at);
    send_keys(*kbm);
    if (!release) kbm->key_down_at = std::chrono::steady_clock::now();
}

// How long a keyboard that was just added gets before a text is typed on it. A single key is taken 50 ms after the
// keyboard was added (device_settle), but of a text typed from 150 ms on the console's text field lost the first 8 and
// 11 of 100 characters, 0.6 to 0.8 s' worth (13.00, 0.6.7 and this code before the wait, browser text field).
constexpr auto text_settle = 1s;

// Text from a client's on-screen keyboard: printable ASCII is typed key by key as on a US keyboard, and what the
// client holds stays held. Other characters have no key and are dropped. The text is only queued here: Sunshine passes
// every stream's input on from this one thread, and a text takes 60 ms and more per character (input/text_typist.hpp).
void unicode(input_t &input, const char *utf8, int size) {
    if (size <= 0) return;
    std::lock_guard lock(input->mutex);
    kbm_t *kbm = kbm_for_input(*input, false);
    if (!kbm) return;
    const bool added = !kbm->keyboard;
    if (!keyboard_of(*input, *kbm, false)) return;
    if (added) kbm->text.not_before(std::chrono::steady_clock::now() + text_settle);
    const auto pushed = kbm->text.push(std::string_view(utf8, static_cast<std::size_t>(size)));
    if (pushed.over) {
        // A client sends a long text in pieces: said once per text, each piece's count for the debug log.
        if (!kbm->text_cut)
            BOOST_LOG(info) << "PS5 virtual keyboard: a text is longer than the "sv << prospero::TextTypist::max_pending
                            << " characters that can wait to be typed; what comes until those are typed is dropped"sv;
        kbm->text_cut = true;
        BOOST_LOG(debug) << "PS5 virtual keyboard: "sv << pushed.over << " characters dropped"sv;
    }
    if (pushed.without_key) BOOST_LOG(debug) << "PS5 virtual keyboard: "sv << pushed.without_key << " characters without a key"sv;
}

// Types the queued texts: a step for each keyboard whose key has been down, or up, long enough. Every 10 ms from
// poll_pad_output. Caller holds input.mutex.
void type_texts(input_raw_t &input) {
    const auto now = std::chrono::steady_clock::now();
    const auto step = [now](kbm_t &kbm) {
        if (kbm.text.idle()) return;
        if (!kbm.keyboard) {
            kbm.text.clear();
            kbm.text_cut = false;
        } else if (kbm.text.tick(now)) {
            send_keys(kbm);
            const bool done = kbm.text.idle();
            if (done) {
                kbm.text_cut = false;
                BOOST_LOG(debug) << "PS5 virtual keyboard: the queued keys are typed"sv;
            }
        }
    };
    step(input.shared);
    for (auto &kbm : input.own) step(*kbm);
}
}
