// SPDX-License-Identifier: GPL-3.0-only
// What the PS5 platform (input_seats_ps5.cpp, input_kbm_ps5.cpp) decides for a paired device with its own console profiles,
// kept apart from the system calls so that the tests can run it: which profile a new controller may join, whether a profile
// the host signed in may be signed out, and which keyboard and mouse a key or button goes to. The platform asks the console
// and passes the answers in.
#pragma once

#include "control/device_profiles.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace prospero {

// The console's answer to a yes-or-no question. The system can fail to answer, and then it counts neither way: nothing is
// signed in or out on a guess.
enum class Answer { no, yes, unknown };

// --- Controllers at the console ---

// The console's controller table (profile_seat.h, ps_controller_table): every controller on the system bus with the
// profile it is given to, a DualSense in the room as much as the host's own pads and the tools' RemoteEye pad. A profile
// with a controller on it that isn't the host's is in use: a stream's controller bound to it beside that one may take it
// away (a DualSense was disconnected so before the host bound its pads, docs/status-archive.md), and in a game only one
// of them reaches the app. One signed in without a controller on it is free. Found by a contributor's probe
// (src/probes/pad_profile_census): measured on 10.20 (PS5 Pro, DualSense controllers) and on 13.00 (standard PS5, the
// tools' pad standing in for a DualSense).

// One controller as read: what the table said, and what the device said of its owner right after.
struct TableEntry {
    uint64_t device = 0;
    uint32_t type = 0;       // 1 for a controller
    uint32_t owner = 0;      // 0 or 0xffffffff for none
    uint32_t owner_now = 0;  // the device's own answer
    int owner_rc = 0;        // 0 when the device answered
};

// The table holds 16 at most: with 16 in it, more may not have fit.
constexpr int controller_table_size = 16;

// Why a read of the table can't be gone by (none: it can). Then every decision is made as before the table: a profile
// counts by whether it is signed in.
//   unread         the call failed, or the table is off (libSceMbus not up, or a firmware whose call didn't match)
//   full           16 or more controllers: some may be missing
//   bad_id         an id of 0 or all ones
//   twice          an id twice
//   other_type     a device that isn't a controller
//   owner_unknown  the device didn't say whose it is (gone in between, most likely)
//   owner_changed  it said another profile than the table: it was moving
enum class TableGap { none, unread, full, bad_id, twice, other_type, owner_unknown, owner_changed };

inline const char *table_gap_name(TableGap gap) {
    switch (gap) {
    case TableGap::none: return "none";
    case TableGap::unread: return "unread";
    case TableGap::full: return "full";
    case TableGap::bad_id: return "bad id";
    case TableGap::twice: return "id twice";
    case TableGap::other_type: return "other type";
    case TableGap::owner_unknown: return "owner unknown";
    case TableGap::owner_changed: return "owner changed";
    }
    return "unread";
}

// One read as a decision goes by: the controllers and the profile each is given to (0 for none).
struct ControllerTable {
    TableGap gap = TableGap::unread;
    std::vector<std::pair<uint64_t, uint32_t>> controllers;
    bool known() const { return gap == TableGap::none; }
};

// count: what the call returned (< 0: unread). entries: those it filled, count of them unless it gave more than fit.
inline ControllerTable controller_table(int count, const std::vector<TableEntry> &entries) {
    ControllerTable table;
    if (count < 0) return table;
    if (count >= controller_table_size || static_cast<std::size_t>(count) > entries.size()) {
        table.gap = TableGap::full;
        return table;
    }
    std::vector<std::pair<uint64_t, uint32_t>> found;
    for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
        const TableEntry &entry = entries[i];
        auto gap = TableGap::none;
        if (!entry.device || entry.device == UINT64_MAX)
            gap = TableGap::bad_id;
        else if (std::any_of(found.begin(), found.end(), [&](const auto &seen) { return seen.first == entry.device; }))
            gap = TableGap::twice;
        else if (entry.type != 1)
            gap = TableGap::other_type;
        else if (entry.owner_rc != 0)
            gap = TableGap::owner_unknown;
        else if (entry.owner_now != entry.owner)
            gap = TableGap::owner_changed;
        if (gap != TableGap::none) {
            table.gap = gap;
            return table;
        }
        found.emplace_back(entry.device, entry.owner == UINT32_MAX ? 0 : entry.owner);
    }
    table.gap = TableGap::none;
    table.controllers = std::move(found);
    return table;
}

// The controllers on the profile that aren't the host's own, -1 while the table can't be gone by. own: the bus ids of the
// host's controllers, of every device: who plays on those the host knows itself (ProfileUse::held_by_host), and a
// device's own don't keep it out (a quick reconnect keeps its pad).
inline int controllers_at_console(const ControllerTable &table, uint32_t user, const std::vector<uint64_t> &own) {
    if (!table.known()) return -1;
    if (!user) return 0;
    int count = 0;
    for (const auto &[device, owner] : table.controllers)
        if (owner == user && std::find(own.begin(), own.end(), device) == own.end()) ++count;
    return count;
}

inline Answer controller_at_console(const ControllerTable &table, uint32_t user, const std::vector<uint64_t> &own) {
    const int count = controllers_at_console(table, user, own);
    return count < 0 ? Answer::unknown : count ? Answer::yes : Answer::no;
}

// --- Joining a profile ---

// What the host knows of a profile when a controller of a device with its own profiles looks for one to join.
struct ProfileUse {
    bool held_by_host = false;           // one of the host's controllers sits in it, of this device or another
    Answer signed_in = Answer::unknown;  // on the console
    bool host_signed_in = false;         // the host signed it in itself, so it knows who plays as it
    bool for_other_device = false;       // ... for another device, which may come back to it (HostProfiles::for_other_device)
    Answer at_console = Answer::unknown;  // a controller that isn't the host's is on it (controller_at_console)
};

// A controller of the host's that the console seated, not the host (one added unbound while libSceMbus wasn't up,
// unbound_ok), holds the profile the bus says it plays as (ProfileUse::held_by_host): against any other controller, and
// against another device's keyboard and mouse. Not against its own device's keyboard and mouse, which play beside it as
// beside a controller the host seated: after a restart in the middle of a stream libSceMbus can come up a moment after
// such a controller was added, and its keys then go to its device's own keyboard, seated where it plays.
inline bool unseated_pad_holds(bool same_device, bool for_own_kbm) { return !(same_device && for_own_kbm); }

// Why a controller can't join a profile now; none when it can. at_console: a controller that isn't the host's is on it.
enum class JoinBlock { none, held, signed_in_elsewhere, at_console, unknown };

// A profile with a controller at the console on it is in use (controller_at_console): binding another controller to it
// may take it from that one. Where the console's controller table says so, that is all: one someone signed in at the
// console without a controller on it is free, and the host joins it as it is (it doesn't sign it in, and never signs it
// out: HostProfiles knows only those it signed in). Where the table can't be read, a profile someone else signed in may
// have a controller in the room, and counts as in use. While the console doesn't say whether it is signed in, nothing is
// risked. card: the controller's stream was started for this profile in Moonlight (JoinPlan::Kind::card), which any
// device that may play as it can do. A profile the host signed in and still holds for another device (in its
// sign_out_grace) is that device's to come back to: for a card it counts as signed in elsewhere. One the host kept because
// it was in front is held for no device: any device that may play as it joins it, from a card too, as a device with a list
// did before cards. A device with a list joins a held one as before (it was one of the profiles the owner gave that
// device).
inline JoinBlock join_block(const ProfileUse &use, bool card = false) {
    if (use.held_by_host) return JoinBlock::held;
    if (use.signed_in == Answer::unknown) return JoinBlock::unknown;
    if (use.at_console == Answer::yes) return JoinBlock::at_console;
    if (use.signed_in == Answer::yes && card && use.for_other_device) return JoinBlock::signed_in_elsewhere;
    if (use.signed_in == Answer::yes && !use.host_signed_in && use.at_console == Answer::unknown)
        return JoinBlock::signed_in_elsewhere;
    return JoinBlock::none;
}

// The device's profiles a new controller tries, in order: the one it last switched to (while the device still has it),
// then the device's list.
inline std::vector<uint32_t> join_order(const ProfileSet &set, uint32_t last) {
    std::vector<uint32_t> order;
    if (last && std::find(set.users.begin(), set.users.end(), last) != set.users.end()) order.push_back(last);
    for (const uint32_t user : set.users)
        if (user != last) order.push_back(user);
    return order;
}

// --- A profile picked in Moonlight ---

// A device's app list has a "PS5 Screen" card per profile it may play as, and a stream started from one carries that
// profile (`picked`; 0 for a stream started from a game of the list or from the plain "PS5 Screen"). No controller gets
// the console's own question, "Who's using this controller?": whoever answers it can pick a profile in use, and the
// console then takes it from the controller playing as it (the login manager disconnects that one, seen on 10.20).
//   card          the stream's first controller plays as the picked profile or not at all: while someone else has it,
//                 the stream only watches (join_block with card: held or signed_in_elsewhere), and while a controller at
//                 the console is on it (at_console) its controller watches until a press finds it free.
//   list          the next of the device's own profiles that is free (join_order): a stream started from a game, a
//                 further controller, a picked profile the device no longer has, or a controller whose player switched
//                 profile in this stream (it comes back where it switched to, as before cards).
//   console_user  a device that can choose freely or isn't set yet streams without a profile picked: the host's
//                 controller (pad_roles.hpp) plays as the console's user, as before cards.
//   watch         a controller of such a device that was asked "Who's using this controller?" before cards: a further
//                 one of the device, or one of another device while the host's role is taken. It only watches, and its
//                 player hears how to play: pick a profile's "PS5 Screen" in Moonlight, or give the device profiles.
//   none          the device has no profile.
struct JoinPlan {
    enum class Kind { card, list, console_user, watch, none } kind = Kind::none;
    std::vector<uint32_t> order;
};

// set: the device's profiles (nullopt while not set, which counts as a free choice). plays: another controller of the
// device is on the console already. last: the profile this controller of the device last switched to, kept across streams
// (DeviceSeats). switched: the one it switched to in this stream, 0 if it didn't (a controller taken off and added again
// goes back there, not to the card). host: the controller holds the host's role.
inline JoinPlan join_plan(const std::optional<ProfileSet> &set, uint32_t picked, bool plays, uint32_t last, uint32_t switched,
                          bool host) {
    const bool any = !set || set->free;
    if (!any && set->users.empty()) return {JoinPlan::Kind::none, {}};
    if (!any && switched && may_play_as(set, switched)) return {JoinPlan::Kind::list, join_order(*set, switched)};
    const bool card = may_play_as(set, picked);
    if (card && !plays) return {JoinPlan::Kind::card, {picked}};
    if (!any) return {JoinPlan::Kind::list, join_order(*set, last)};
    if (!picked && host) return {JoinPlan::Kind::console_user, {}};
    return {JoinPlan::Kind::watch, {}};
}

// --- Seating a device in its profile right after its add ---

// How long after its add returned a device's bind to its profile may answer and still count as in time. The login manager
// looks at a new device a few milliseconds after it is added and asks who uses one it finds without a profile; a bind
// after that look doesn't take the question back (10.20, 2026-12-02: a pad bound 5 ms after its add was asked about,
// those bound within a millisecond never were). The host can't see whether the console asks, so a device bound later
// than this goes off again at once and is added anew. That is in time: the question only comes up 60 to 95 ms after the
// add, for a pad gone 8 ms after its add it never did, and one that was up went 10 to 20 ms after its pad
// (pad_race_probe, 10.20). Not measured for a keyboard or a mouse, which the login manager asks about the same way.
constexpr auto seat_in_time = std::chrono::milliseconds(2);

// ok: seated in time. late: the bind answered, but only seat_in_time or more after the add; the device goes off again.
// failed: the bind failed; the device goes off again.
enum class SeatVerdict { ok, late, failed };

inline SeatVerdict seat_verdict(int bind_rc, std::chrono::steady_clock::duration since_add) {
    if (bind_rc != 0) return SeatVerdict::failed;
    return since_add < seat_in_time ? SeatVerdict::ok : SeatVerdict::late;
}

// A device whose bind came late is added once more at once: the bus has settled by then, and libSceMbus is loaded. Late
// twice, it stays off: a pad until its next press, a keyboard or mouse until its device's controller is seated again or
// late_retry_gap has passed (LateGuard). A failed bind isn't tried again in the same call.
inline bool seat_again(SeatVerdict first) { return first == SeatVerdict::late; }

constexpr std::chrono::seconds late_retry_gap{1};

// The off state of a device's own keyboard or mouse after it was late twice: each use would add it anew otherwise, and
// every add waits for the bus to settle (up to 250 ms) under the input's lock.
struct LateGuard {
    std::chrono::steady_clock::time_point off_since{};
    bool off = false;

    void late_twice(std::chrono::steady_clock::time_point now) {
        off = true;
        off_since = now;
    }
    // Its device's controller was seated again: the bus answers in time again, most likely.
    void seated_again() { off = false; }
    bool may_try(std::chrono::steady_clock::time_point now) const { return !off || now - off_since >= late_retry_gap; }
};

// --- Starting a game ---

// A game starts for the profile in front. With nobody in front it has no clear owner: with nobody signed in launchApp
// fails with 0x8094000A ("!isBigApp() || usercount > 0", seen on 10.20), and with someone signed in but not in front (a
// profile the host keeps for its grace, say) it starts for no profile of the device's. So while nobody is in front, a
// device with its own profiles starts the game for the first of its profiles it may join, signed in first if it isn't, as
// its first controller would be a moment later. Nothing changes for a device that can choose freely, isn't set or only
// watches (the console asks for its controller, as before), nor while someone is in front: the game starts for them.
// someone_in_front: unknown when the console didn't say.
enum class LaunchSignIn { no, yes, unknown };

inline LaunchSignIn launch_sign_in(const std::optional<ProfileSet> &set, Answer someone_in_front) {
    if (!set || set->free || set->users.empty()) return LaunchSignIn::no;
    if (someone_in_front == Answer::unknown) return LaunchSignIn::unknown;
    return someone_in_front == Answer::no ? LaunchSignIn::yes : LaunchSignIn::no;
}

// --- The console's welcome screen over that game ---

// A profile signed in that way is not put in front: while nobody is in front, the console's welcome screen ("Press the PS
// button", SceShellUI) keeps the screen and the game runs behind it. PS from the host's pad doesn't close it, but X does
// once a profile is signed in (LoginMgr: "entry=login&operatedByCec=true", then removeWelcomeScreen), and the game comes
// to the front (measured on 10.20, 2026-11-10). While SceShellUI has the screen an X goes to it, not to the game. The host
// presses X once on the device's pad, when that pad has sat in the profile for welcome_settle (the login manager has
// taken it), the game runs but doesn't have the screen, and nobody is in front. It gives up welcome_window after the pad
// sat in the profile.
constexpr std::chrono::seconds welcome_window{30};
constexpr std::chrono::milliseconds welcome_settle{1000};

struct WelcomeFacts {
    bool settled = false;                   // a pad of the device has sat in the profile for welcome_settle
    Answer game_running = Answer::unknown;  // a big app runs
    Answer game_focused = Answer::unknown;  // it has the screen
    Answer someone_in_front = Answer::unknown;
};

// wait: look again later. press: X on the device's pad. done: nothing to do any more.
enum class WelcomeStep { wait, press, done };

inline WelcomeStep welcome_step(const WelcomeFacts &facts) {
    // The game has the screen, or someone is in front: the console shows what they chose.
    if (facts.game_focused == Answer::yes || facts.someone_in_front == Answer::yes) return WelcomeStep::done;
    if (!facts.settled || facts.game_running != Answer::yes || facts.game_focused != Answer::no ||
        facts.someone_in_front != Answer::no)
        return WelcomeStep::wait;
    return WelcomeStep::press;
}

// A device with profiles of its own that starts streaming is greeted with "Welcome, <profile>! Press any button to
// start" when no other device streams and nobody is in front: the case where the welcome screen may cover the game and a
// client without a PS button (on-screen controls) only adds its controller at the first press. With a profile in front
// there is no welcome screen, or someone plays at the TV.
inline bool welcome_greeting(bool streams_alone, Answer someone_in_front) {
    return streams_alone && someone_in_front == Answer::no;
}

// --- Signing out ---

// How long a profile the host signed in stays signed in after its last controller left: a Moonlight client that
// reconnects within it finds the profile, and the game it was playing, as they were.
constexpr std::chrono::seconds sign_out_grace{45};

// What the host knows of a profile it may sign out.
struct SignOutFacts {
    bool host_signed_in = false;                 // the host signed it in; it never signs out anyone else's
    bool seated = false;                         // one of the host's controllers sits in it
    Answer in_front = Answer::unknown;           // it is the profile in front on the console
    Answer owns_unseated_pad = Answer::unknown;  // a controller of the host that the console asked about belongs to it
    Answer owns_open_game = Answer::no;          // a game the host started for it (launch_sign_in) is still open
};

// now: sign it out. later: ask again in a while. kept: it stays signed in, held for no device, and any device that may
// play as it may join it again (HostProfiles). never: there is nothing to sign out, it isn't the host's or a controller of it sits in it.
enum class SignOut { now, later, kept, never };

inline SignOut sign_out(const SignOutFacts &facts) {
    if (!facts.host_signed_in || facts.seated) return SignOut::never;
    // The profile in front stays: someone at the TV may play as it. Most often it is in front because the game its player
    // left is still open there, and that player wants to come back to it (GitHub issue 52).
    if (facts.in_front == Answer::yes) return SignOut::kept;
    // A controller that got the profile from the console's question still plays as it, or the console didn't say.
    if (facts.in_front == Answer::unknown || facts.owns_unseated_pad != Answer::no) return SignOut::later;
    // The game the host started for it is still open, as when a stream ends without Quit: signed out, the system would
    // suspend it, and a suspended game blocks starting any other (seen on 10.20, 2026-11-10). It waits until the game is
    // closed.
    if (facts.owns_open_game != Answer::no) return SignOut::later;
    return SignOut::now;
}

// The profiles the host signed in. signed_in: each is signed out again sign_out_grace after its last controller left
// (sign_out), or later while sign_out says so. kept: those that stayed signed in because they were in front then. The host
// doesn't sign those out, not even when it stops, but any device that may play as one joins it as a profile the host
// signed in, at any time; once a controller sits in it, it is the host's again. One that someone signs out on the console
// is forgotten (forget). device_of: the paired device (its certificate) one in signed_in was signed in for, or whose
// controller sat in it last; a card of another device counts it as in use (join_block), and the console's user of another
// device leaves it out (console_user). A kept one is held for no device: whoever sits at the TV in front of it may play
// as it, and a device that left it doesn't own it until someone signs it out (0.7.0 let any device's list join it).
struct HostProfiles {
    std::vector<uint32_t> signed_in, kept;

    bool knows(uint32_t user) const { return has(signed_in, user) || has(kept, user); }
    bool signed_in_by_host(uint32_t user) const { return has(signed_in, user); }
    // Empty for one the host doesn't hold, one it kept, or one held for no known device.
    std::string device_of(uint32_t user) const {
        for (const auto &[held, device] : devices)
            if (held == user) return device;
        return {};
    }
    // Whether the host holds it for another device than this one, which is only while it is signed_in (its grace): one
    // held for no known device counts as another's. A kept one is nobody's.
    bool for_other_device(uint32_t user, const std::string &device) const {
        return signed_in_by_host(user) && (device.empty() || device_of(user) != device);
    }

    // The host signed it in for a controller (or a game) of this device.
    void add(uint32_t user, const std::string &device) {
        std::erase(kept, user);
        if (!has(signed_in, user)) signed_in.push_back(user);
        set_device(user, device);
    }
    // Its time came while it was in front (SignOut::kept): it is held for no device from now on.
    void keep(uint32_t user) {
        if (!has(signed_in, user)) return;
        std::erase(signed_in, user);
        if (!has(kept, user)) kept.push_back(user);
        drop_device(user);
    }
    // A controller of the host sits in it, of this device: a kept one is the host's again, to be signed out once that one
    // leaves, and one the host holds is this device's now.
    void seat(uint32_t user, const std::string &device) {
        if (has(kept, user))
            add(user, device);
        else if (has(signed_in, user))
            set_device(user, device);
    }
    // It was signed out: by the host, or a kept one on the console.
    void forget(uint32_t user) {
        std::erase(signed_in, user);
        std::erase(kept, user);
        drop_device(user);
    }

private:
    std::vector<std::pair<uint32_t, std::string>> devices;

    void set_device(uint32_t user, const std::string &device) {
        for (auto &[held, owner] : devices)
            if (held == user) {
                owner = device;
                return;
            }
        devices.emplace_back(user, device);
    }
    void drop_device(uint32_t user) {
        std::erase_if(devices, [&](const auto &entry) { return entry.first == user; });
    }
    static bool has(const std::vector<uint32_t> &list, uint32_t user) {
        return std::find(list.begin(), list.end(), user) != list.end();
    }
};

// --- Keyboard and mouse ---

// Where a key or a mouse button goes: the console's shared keyboard and mouse, the device's own (seated in its profile),
// or nowhere.
enum class KbmRoute { shared, own, none };

// from_session: the input comes from a stream (patch 0022 says whose). Without one it is Sunshine letting go of what it
// held when a stream ended: that may only release, and only on the shared devices, as the device's own ones go with it.
// A stream's device uses its own, seated where its first controller plays or, without a controller seated, where it would
// (padless_kbm), and nothing while it has no such profile: the shared ones belong to no profile, and the console would
// ask who uses them and let anyone pick, as for a controller. shared_fallback: the device would play as the console's
// user, but libSceMbus isn't up to seat its own ones, and the console has one profile signed in (unbound_ok): the shared
// ones, as before cards.
inline KbmRoute kbm_route(bool from_session, bool release, bool seated, bool shared_fallback = false) {
    if (!from_session) return release ? KbmRoute::shared : KbmRoute::none;
    if (seated) return KbmRoute::own;
    return shared_fallback ? KbmRoute::shared : KbmRoute::none;
}

// The profile a device's own keyboard and mouse sit in while none of its controllers is on the console: with
// keyboard_mouse_pad = 0, a client without a gamepad has nothing else. What its first controller would get (join_plan):
// the card's profile, or the console's user for a device that can choose freely or isn't set yet and streams without one
// picked. A device with a list streaming a game has none, as before cards: which of its profiles isn't known until a
// controller joins.
enum class PadlessKbm { none, card, console_user };

inline PadlessKbm padless_kbm(const std::optional<ProfileSet> &set, uint32_t picked) {
    if (may_play_as(set, picked)) return PadlessKbm::card;
    if ((!set || set->free) && !picked) return PadlessKbm::console_user;
    return PadlessKbm::none;
}

// --- The console's user ---

// The profile a device that can choose freely or isn't set yet plays as when it streams without a profile picked (a game
// or the plain "PS5 Screen"). Before cards the console gave the host's controller the one profile signed in without
// asking, and asked whoever held it which one when more were. Nobody is asked now. The profiles the host holds for
// another device (in their grace, HostProfiles::for_other_device) are left out first: they are that device's to come back
// to, and the same device's card of one says "in use" (join_block). Of the others:
//   one       exactly one is signed in: that one.
//   first     none is signed in at all: the console's first profile (first, input.user), which the host signs in.
//   several   more are: none, the controller only watches until its player picks a profile's card.
//   held      every one signed in is held for another device (or the console's first is, with none signed in): none,
//             the controller only watches. Not the console's first in its place: that may be the held one.
//   unknown   the system didn't say which are signed in (count < 0): none.
// eligible: the profiles signed in that weren't left out, for the handover (handover_keeps).
enum class ConsoleUser { one, first, several, held, unknown };

struct ConsoleUserPick {
    ConsoleUser choice = ConsoleUser::unknown;
    uint32_t user = 0;  // 0 for none
    std::vector<uint32_t> eligible;
};

// listed: the profiles signed in as the system listed them, count of them (or < 0). device: the certificate of the
// device whose controller or keyboard asks.
inline ConsoleUserPick console_user(const std::vector<uint32_t> &listed, int count, const HostProfiles &host,
                                    const std::string &device, uint32_t first) {
    ConsoleUserPick pick;
    if (count < 0) return pick;
    for (std::size_t i = 0; i < listed.size() && i < static_cast<std::size_t>(count); ++i)
        if (!host.for_other_device(listed[i], device)) pick.eligible.push_back(listed[i]);
    if (count == 0) {
        // first is 0 on a console without a profile for virtual pads: none, as before.
        const bool held = first && host.for_other_device(first, device);
        pick.choice = held ? ConsoleUser::held : ConsoleUser::first;
        pick.user = held ? 0 : first;
        return pick;
    }
    if (pick.eligible.empty()) {
        pick.choice = ConsoleUser::held;
        return pick;
    }
    pick.choice = pick.eligible.size() == 1 ? ConsoleUser::one : ConsoleUser::several;
    pick.user = pick.choice == ConsoleUser::one ? pick.eligible.front() : 0;
    return pick;
}

// Whether a device's new stream keeps a controller its last one left on the console, in the profile it sits in (patch
// 0045's handover). It goes, and a press adds it anew, when the new stream was started for another profile than the last
// one and than the one it sits in. A device that can choose freely or isn't set yet that starts one without a profile
// picked keeps it in a profile it may still play as: the console's user, or one of several signed in that isn't held for
// another device (console.eligible), and also while the console didn't say: the stream names no other profile, and before
// cards nothing took a controller away at a reconnect. It goes only from a profile that is no longer signed in or is held
// for another device (seat 0 is a controller added without libSceMbus, which sits in no profile of the host's: it stays).
// A device with a list that starts a game keeps it in whichever of its profiles it sits in, as before cards.
inline bool handover_keeps(const std::optional<ProfileSet> &set, uint32_t picked, uint32_t last_picked, uint32_t seat,
                           const ConsoleUserPick &console) {
    if (picked) return picked == last_picked || seat == picked;
    if (!set || set->free) {
        if (!seat || seat == console.user || console.choice == ConsoleUser::unknown) return true;
        return std::find(console.eligible.begin(), console.eligible.end(), seat) != console.eligible.end();
    }
    return true;
}

// --- Without libSceMbus ---

// While libSceMbus isn't up, no device can be bound to a profile, and the console asks who uses a new one unless exactly one
// profile is signed in and has no controller (profile_seat.h, 10.20). Before cards, the host's controller of a device that
// can choose freely or isn't set yet was added that way, unbound: it still is, but only while the console says exactly one
// profile is signed in. The host can't see a controller in the room on it, so the question may still come then, as before.
inline bool unbound_ok(int profiles_signed_in) { return profiles_signed_in == 1; }

}  // namespace prospero
