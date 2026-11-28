// SPDX-License-Identifier: MPL-2.0
#include "game/mission.hpp"

#include <algorithm>
#include <cctype>

#include "sterrenvaarder/bytes.hpp"

namespace sterrenvaarder::game {

// Scripts write data paths with \\, / or // and in any case.
bool same_data_path(std::string_view a, std::string_view b) {
    auto norm = [](std::string_view p) {
        std::string out;
        for (char ch : p) {
            char c = ch == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (c == '/' && (out.empty() || out.back() == '/')) continue;
            out += c;
        }
        return out;
    };
    return norm(a) == norm(b);
}

MissionRunner::MissionRunner(const MissionScript& script) : script_(script), states_(script.triggers.size()) {
    for (std::size_t i = 0; i < script.triggers.size(); ++i) index_.emplace(to_lower(script.triggers[i].nickname), i);
    for (auto& s : script.ships)
        for (auto& l : s.labels) ship_labels_[to_lower(s.nickname)].push_back(to_lower(l));
    // Mission solars count in their labels too (M09: "Destroyed = generators' label, 4").
    for (auto& s : script.solars)
        for (auto& l : s.labels) ship_labels_[to_lower(s.nickname)].push_back(to_lower(l));
}

void MissionRunner::start() {
    for (auto& t : script_.triggers)
        if (t.initially_active) activate(t.nickname);
}

void MissionRunner::activate(std::string_view trigger) {
    auto it = index_.find(to_lower(trigger));
    if (it == index_.end()) return;
    auto& s = states_[it->second];
    s.active = true;
    s.since = clock_;
    s.events_from = event_count_;
    s.closest = -1;
    s.apart_since = -1;
    s.held_since = -1;
    s.last_pos.reset();
    s.armed = true;
}

MissionRunner::Progress MissionRunner::progress() const {
    Progress p;
    for (std::size_t i = 0; i < states_.size(); ++i) {
        auto& n = script_.triggers[i].nickname;
        if (states_[i].active) p.active.push_back(n);
        if (states_[i].fired) p.fired.emplace_back(n, states_[i].fired);
    }
    p.outcome = static_cast<int>(outcome_);
    return p;
}

void MissionRunner::restore(const Progress& p) {
    for (auto& s : states_) s = State{};
    events_.clear();
    event_count_ = 0;
    for (auto& [n, count] : p.fired)
        if (auto it = index_.find(to_lower(n)); it != index_.end()) states_[it->second].fired = count;
    for (auto& n : p.active) activate(n);
    outcome_ = static_cast<Outcome>(p.outcome);
}

bool MissionRunner::active(std::string_view trigger) const {
    auto it = index_.find(to_lower(trigger));
    return it != index_.end() && states_[it->second].active;
}

bool MissionRunner::fired(std::string_view trigger) const {
    auto it = index_.find(to_lower(trigger));
    return it != index_.end() && states_[it->second].fired > 0;
}

void MissionRunner::event(MissionEvent e) {
    if (e.type == MissionEvent::Type::SystemExit) exited_system_ = e.a;
    if (e.type == MissionEvent::Type::Destroyed) {
        // Counted as such, and by who made the kill (e.b, when known).
        std::string n = to_lower(e.a), by = e.b.empty() ? std::string() : "|by:" + to_lower(e.b);
        ++destroyed_[n];
        if (!by.empty()) ++destroyed_[n + by];
        if (auto it = ship_labels_.find(n); it != ship_labels_.end())
            for (auto& l : it->second) {
                ++destroyed_["label:" + l];
                if (!by.empty()) ++destroyed_["label:" + l + by];
            }
    }
    int type = static_cast<int>(e.type);
    events_[type].emplace_back(event_count_++, std::move(e));
}

template <class F> void MissionRunner::each_event(MissionEvent::Type type, std::size_t from, F&& f) const {
    auto it = events_.find(static_cast<int>(type));
    if (it == events_.end()) return;
    auto& v = it->second;
    auto first = std::lower_bound(v.begin(), v.end(), from, [](const auto& p, std::size_t n) { return p.first < n; });
    for (; first != v.end(); ++first)
        if (f(first->second)) return;
}

void MissionRunner::ship_spawned(std::string_view nickname) {
    if (auto it = ship_labels_.find(to_lower(nickname)); it != ship_labels_.end())
        for (auto& l : it->second) ++spawned_labels_[l];
}

void MissionRunner::ship_left(std::string_view nickname) {
    if (auto it = ship_labels_.find(to_lower(nickname)); it != ship_labels_.end())
        for (auto& l : it->second)
            if (auto c = spawned_labels_.find(l); c != spawned_labels_.end() && c->second > 0) --c->second;
}

int MissionRunner::label_size(std::string_view label) const {
    auto it = spawned_labels_.find(to_lower(label));
    return it == spawned_labels_.end() ? 0 : it->second;
}

int MissionRunner::destroyed_count(std::string_view name, std::string_view killer) const {
    std::string n = to_lower(name), by = killer.empty() ? std::string() : "|by:" + to_lower(killer);
    if (auto it = destroyed_.find(n + by); it != destroyed_.end()) return it->second;
    if (auto it = destroyed_.find("label:" + n + by); it != destroyed_.end()) return it->second;
    return 0;
}
int MissionRunner::destroyed_count(std::string_view name) const {
    std::string n = to_lower(name);
    if (auto it = destroyed_.find(n); it != destroyed_.end()) return it->second;
    if (auto it = destroyed_.find("label:" + n); it != destroyed_.end()) return it->second;
    return 0;
}

bool MissionRunner::waiting_for(std::string_view condition) const {
    for (std::size_t i = 0; i < states_.size(); ++i)
        if (states_[i].active)
            for (auto& c : script_.triggers[i].conditions)
                if (iequals(c.name, condition)) return true;
    return false;
}

std::vector<MsnCommand> MissionRunner::waiting_on(std::string_view condition) const {
    std::vector<MsnCommand> out;
    for (std::size_t i = 0; i < states_.size(); ++i)
        if (states_[i].active)
            for (auto& c : script_.triggers[i].conditions)
                if (iequals(c.name, condition)) out.push_back(c);
    return out;
}

bool MissionRunner::knows_condition(std::string_view n) {
    static const char* known[] = {"True",       "Timer",        "CommComplete", "Destroyed",    "WatchTrigger",
                                  "DistShip",   "DistVec",      "HealthDec",    "SpaceEnter",   "SpaceExit",
                                  "BaseEnter",  "BaseExit",     "SystemEnter",  "SystemExit",   "PlayerLaunch",
                                  "LaunchComplete", "TLEntered", "TLExited",    "LocEnter",     "LocExit",
                                  "MsnResponse", "ProjHit",     "InSpace",      "RTCDone",      "PopUpDialog",  "CharSelect",   "PlayerManeuver",
                                  "DistVecLbL",  "ProjHitShipToLbl", "InTradelane", "JumpInComplete", "DistCircle",
                                  "NPCSystemEnter", "TetherBroke", "LootAcquired", "HasMsn"};
    for (auto* k : known)
        if (iequals(n, k)) return true;
    return false;
}

bool MissionRunner::holds(const MsnTrigger&, const MsnCommand& c, const State& s, const MissionWorld& w) const {
    using T = MissionEvent::Type;
    auto any_event = [&](T type, auto&& match) {
        bool found = false;
        each_event(type, s.events_from, [&](const MissionEvent& e) { return found = match(e); });
        return found;
    };
    auto is = [](const std::string& a, const std::string& b) { return b.empty() || iequals(a, b) || iequals(b, "ANY"); };
    const std::string& n = c.name;
    if (iequals(n, "True")) return true;
    if (iequals(n, "Timer")) return clock_ - s.since >= c.num(0);
    if (iequals(n, "CommComplete"))
        return any_event(T::CommComplete, [&](const MissionEvent& e) { return iequals(e.a, c.arg(0)); });
    if (iequals(n, "Destroyed")) {
        // count > 0: that many destroyed; -1 (or none): every ship of the label (or the ship).
        // A fourth value names who must make the kills (M06: the platforms fail the race only
        // when the player shoots them, not when Hovis's men miss the player and hit them).
        int want = c.args.size() > 1 ? static_cast<int>(c.num(1)) : -1;
        int dead = c.args.size() > 3 && !c.arg(3).empty() ? destroyed_count(c.arg(0), c.arg(3)) : destroyed_count(c.arg(0));
        if (want > 0) return dead >= want;
        int size = label_size(c.arg(0));
        return dead > 0 && dead >= std::max(1, size);
    }
    if (iequals(n, "WatchTrigger")) {
        // trigger, ON / ACTIVE (switched on) | OFF (switched off) | COMPLETE (has fired, now off)
        bool on = active(c.arg(0));
        if (iequals(c.arg(1), "ON") || iequals(c.arg(1), "ACTIVE")) return on;
        if (iequals(c.arg(1), "COMPLETE")) return !on && fired(c.arg(0)) > 0;
        return !on;
    }
    if (iequals(n, "DistShip") || iequals(n, "DistVec")) {
        bool inside = iequals(c.arg(0), "inside");
        auto a = w.position(c.arg(1));
        if (!a) return false;
        DVec3 b;
        float r;
        if (iequals(n, "DistShip")) {
            auto p = w.position(c.arg(2));
            if (!p) return false;
            b = *p;
            r = c.num(3);
        } else {
            b = {c.num(2), c.num(3), c.num(4)};
            r = c.num(5);
        }
        double d = (*a - b).length();
        bool in = d <= r;
        // "outside ..., seconds, TICK_AWAY": outside and not coming closer (farther than the
        // nearest seen since the trigger was switched on) for that many seconds without a
        // break (our reading, like DistShip's seconds; M06 warns after 45 s, fails 20 s later).
        bool tick_away = false;
        for (auto& v : c.args) tick_away = tick_away || iequals(v.as_string(), "TICK_AWAY");
        if (tick_away && !inside) {
            double secs = iequals(n, "DistShip") ? c.num(4) : c.num(6);
            bool nearer = s.closest < 0 || d < s.closest - 1.0;
            if (s.closest < 0 || d < s.closest) s.closest = d;
            if (in || nearer) {
                s.held_since = -1;
                return false;
            }
            if (s.held_since < 0) s.held_since = clock_;
            return clock_ - s.held_since >= secs;
        }
        bool ok = inside ? in : !in;
        // "DistShip = outside, a, b, distance, seconds": it must hold that long without a
        // break (our reading; the chained 30 s tethers before a mission fails need it).
        if (iequals(n, "DistShip") && c.args.size() == 5 && c.num(4) > 0) {
            if (!ok) {
                s.held_since = -1;
                return false;
            }
            if (s.held_since < 0) s.held_since = clock_;
            return clock_ - s.held_since >= c.num(4);
        }
        return ok;
    }
    if (iequals(n, "HealthDec")) return w.position(c.arg(0)) && w.health(c.arg(0)) <= c.num(1);
    if (iequals(n, "SpaceEnter") || iequals(n, "InSpace")) return w.in_space();
    if (iequals(n, "BaseEnter")) return !w.in_space() && iequals(w.base(), c.arg(0));
    if (iequals(n, "SystemEnter")) {
        if (!w.in_space()) return false;
        if (c.args.empty()) return true;
        for (auto& v : c.args)
            if (iequals(v.as_string(), w.system()) || iequals(v.as_string(), "ANY")) return true;
        return false;
    }
    if (iequals(n, "SpaceExit")) return any_event(T::SpaceExit, [](const MissionEvent&) { return true; });
    if (iequals(n, "BaseExit")) return any_event(T::BaseExit, [&](const MissionEvent& e) { return is(e.a, c.arg(0)); });
    if (iequals(n, "SystemExit")) return any_event(T::SystemExit, [&](const MissionEvent& e) { return is(e.a, c.arg(0)); });
    if (iequals(n, "PlayerLaunch")) return any_event(T::PlayerLaunch, [](const MissionEvent&) { return true; });
    if (iequals(n, "LaunchComplete"))
        return any_event(T::LaunchComplete, [&](const MissionEvent& e) { return is(e.a, c.arg(0)); });
    if (iequals(n, "TLEntered"))
        return any_event(T::TLEntered, [&](const MissionEvent& e) { return is(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    if (iequals(n, "TLExited"))
        return any_event(T::TLExited, [&](const MissionEvent& e) { return is(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    if (iequals(n, "LocEnter")) {
        // Being in the room counts, as with BaseEnter: a trigger switched on while the
        // player already stands there fires too.
        if (!w.in_space() && is(w.room(), c.arg(0)) && is(w.base(), c.arg(1)) && !w.room().empty()) return true;
        return any_event(T::LocEnter, [&](const MissionEvent& e) { return is(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    }
    if (iequals(n, "LocExit"))
        return any_event(T::LocExit, [&](const MissionEvent& e) { return is(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    if (iequals(n, "RTCDone"))
        return any_event(T::RTCDone, [&](const MissionEvent& e) { return same_data_path(e.a, c.arg(0)); });
    if (iequals(n, "DistVecLbL")) {
        // inside | outside, ANY | ALL, label, x, y, z, radius
        auto ps = w.positions_of(c.arg(2));
        if (ps.empty()) return false;
        bool inside = iequals(c.arg(0), "inside"), all = iequals(c.arg(1), "ALL");
        DVec3 at{c.num(3), c.num(4), c.num(5)};
        int hits = 0;
        for (auto& p : ps) hits += ((p - at).length() <= c.num(6)) == inside;
        return all ? hits == static_cast<int>(ps.size()) : hits > 0;
    }
    if (iequals(n, "ProjHitShipToLbl")) {
        // label, hits needed, shooter: hits on any ship of the label
        int need = std::max(1, static_cast<int>(c.num(1, 1))), hits = 0;
        std::string label = to_lower(c.arg(0));
        each_event(T::ProjHit, s.events_from, [&](const MissionEvent& e) {
            if (c.args.size() > 2 && !iequals(e.b, c.arg(2))) return false;
            bool in = iequals(e.a, label);
            if (auto it = ship_labels_.find(to_lower(e.a)); it != ship_labels_.end())
                in = in || std::find(it->second.begin(), it->second.end(), label) != it->second.end();
            hits += in;
            return hits >= need;
        });
        return hits >= need;
    }
    if (iequals(n, "InTradelane")) return w.in_tradelane(c.arg(1)) == c.args[0].as_bool();
    if (iequals(n, "HasMsn")) return w.has_job() == (c.args.empty() || !iequals(c.arg(0), "no"));  // HasMsn = yes | no
    if (iequals(n, "LootAcquired"))
        return any_event(T::LootAcquired, [&](const MissionEvent& e) { return is(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    if (iequals(n, "JumpInComplete"))
        return any_event(T::JumpInComplete, [&](const MissionEvent& e) { return is(e.a, c.arg(0)); });
    if (iequals(n, "DistCircle")) {
        // ship, ring: flying through it, i.e. crossing the ring's plane within its opening
        // (our estimate of its size). Being near it is not enough: M06 lines the racers up
        // just behind the start ring, and passing it before the start fails the race.
        auto a = w.position(c.arg(0)), b = w.position(c.arg(1));
        if (!a || !b) return false;
        constexpr double opening = 150;
        auto ax = w.axis(c.arg(1));
        if (!ax) return (*a - *b).length() < opening;
        auto side = [&](DVec3 p) { DVec3 d = p - *b; return d.x * ax->x + d.y * ax->y + d.z * ax->z; };
        bool through = false;
        if (s.last_pos && (*a - *s.last_pos).length() < 2000) {  // a jump (scene, relocation) is no pass
            double d0 = side(*s.last_pos), d1 = side(*a);
            if ((d0 < 0) != (d1 < 0)) {
                DVec3 at = *s.last_pos + (*a - *s.last_pos) * (d0 / (d0 - d1));
                through = (at - *b).length() < opening;
            }
        }
        s.last_pos = *a;
        return through;
    }
    if (iequals(n, "NPCSystemEnter")) return w.position(c.arg(1)).has_value() && (is(w.system(), c.arg(0)));
    if (iequals(n, "TetherBroke")) {
        // ship, other, distance, seconds: they stayed farther apart than that for that long
        auto a = w.position(c.arg(0)), b = w.position(c.arg(1));
        if (!a || !b) return false;
        if ((*a - *b).length() <= c.num(2)) {
            s.apart_since = -1;
            return false;
        }
        if (s.apart_since < 0) s.apart_since = clock_;
        return clock_ - s.apart_since >= c.num(3);
    }
    if (iequals(n, "PlayerManeuver"))
        return any_event(T::PlayerManeuver, [&](const MissionEvent& e) { return iequals(e.a, c.arg(0)) && is(e.b, c.arg(1)); });
    if (iequals(n, "CharSelect"))
        return any_event(T::CharSelect, [&](const MissionEvent& e) {
            return iequals(e.a, c.arg(0)) && is(e.b, c.arg(1)) && is(e.c, c.arg(2));
        });
    if (iequals(n, "PopUpDialog"))
        return any_event(T::PopUpDialog, [&](const MissionEvent& e) { return iequals(e.a, c.arg(0)); });
    if (iequals(n, "MsnResponse"))
        return any_event(T::MsnResponse, [&](const MissionEvent& e) { return iequals(e.a, c.arg(0)); });
    if (iequals(n, "ProjHit")) {
        // ship, hits needed, optional shooter
        int need = std::max(1, static_cast<int>(c.num(1, 1))), hits = 0;
        each_event(T::ProjHit, s.events_from, [&](const MissionEvent& e) {
            if (iequals(e.a, c.arg(0)) && (c.args.size() < 3 || iequals(e.b, c.arg(2)))) ++hits;
            return hits >= need;
        });
        return hits >= need;
    }
    return false;  // not supported yet: waits
}

void MissionRunner::update(float dt, const MissionWorld& w, const ActionFn& act) {
    clock_ += dt;
    if (outcome_ != Outcome::Running) return;
    std::string sys = w.system();
    // Triggers activated by actions this frame are checked from the next frame on, as a
    // frame-by-frame script would; a fixed snapshot keeps the order independent of layout.
    std::vector<std::size_t> ready;
    for (std::size_t i = 0; i < states_.size(); ++i) {
        const auto& t = script_.triggers[i];
        const auto& s = states_[i];
        if (!s.active) continue;
        if (!t.system.empty() && !iequals(t.system, sys) && !iequals(t.system, "ANY") && !iequals(t.system, "ALL")) {
            // A trigger of the system just left still sees the player leave it (SystemExit).
            bool exit_cnd = !exited_system_.empty() && iequals(t.system, exited_system_);
            if (exit_cnd) {
                exit_cnd = false;
                for (auto& c : t.conditions) exit_cnd = exit_cnd || iequals(c.name, "SystemExit");
            }
            // "True" holds in every system: scripts switch such triggers on from elsewhere
            // (the set-up after a save, the next step of a chain), so the system is no bar.
            // Nor for SystemEnter / SystemExit and BaseEnter / LocEnter, which name their
            // system or base themselves (a script may enter one system under a trigger bound
            // to another; M10 ends on a base the player is moved to in another system), nor
            // for Destroyed of a mission solar placed in the player's system (M13's generators
            // lie in another system than their triggers name).
            auto solar_here = [&](const std::string& name) {
                for (auto& so : script_.solars)
                    if (iequals(so.nickname, name) && iequals(so.system, sys)) return true;
                return false;
            };
            bool always = !t.conditions.empty();
            for (auto& c : t.conditions)
                always = always && (iequals(c.name, "True") || iequals(c.name, "SystemEnter") || iequals(c.name, "SystemExit") ||
                                    iequals(c.name, "BaseEnter") || iequals(c.name, "LocEnter") ||
                                    (iequals(c.name, "Destroyed") && solar_here(c.arg(0))));
            if (!exit_cnd && !always) continue;
        }
        bool ok = !t.conditions.empty();
        for (auto& c : t.conditions) ok = ok && holds(t, c, s, w);
        // A repeatable trigger fires again only once its conditions have gone false in
        // between: "player is on the base" fires once per landing, not every frame.
        if (!ok) states_[i].armed = true;
        else if (s.armed) ready.push_back(i);
    }
    for (std::size_t i : ready) {
        auto& s = states_[i];
        if (!s.active || outcome_ != Outcome::Running) continue;  // switched off by an earlier one
        const auto& t = script_.triggers[i];
        ++s.fired;
        if (t.repeatable) {
            s.since = clock_;
            s.events_from = event_count_;
            s.armed = false;
        } else {
            s.active = false;
        }
        for (auto& a : t.actions) {
            if (iequals(a.name, "ActTrig")) activate(a.arg(0));
            else if (iequals(a.name, "DeactTrig")) {
                if (auto it = index_.find(to_lower(a.arg(0))); it != index_.end()) states_[it->second].active = false;
            } else if (iequals(a.name, "ChangeState")) {
                outcome_ = iequals(a.arg(0), "SUCCEED") ? Outcome::Succeeded : Outcome::Failed;
                outcome_ids_ = static_cast<int>(a.num(1));
                if (act) act(a, t);
            } else if (act) {
                act(a, t);
            }
        }
    }
    exited_system_.clear();
}

MissionStart mission_start(const MissionScript& script) {
    MissionStart out;
    std::vector<const MsnTrigger*> frontier;
    std::vector<std::string> seen;
    auto visit = [&](const MsnTrigger* t) {
        if (!t || std::find(seen.begin(), seen.end(), to_lower(t->nickname)) != seen.end()) return;
        seen.push_back(to_lower(t->nickname));
        frontier.push_back(t);
    };
    for (auto& t : script.triggers)
        if (t.initially_active) visit(&t);
    // Two steps past the starting triggers covers "start -> bar scene -> enter bar".
    for (int depth = 0; depth < 3 && !frontier.empty(); ++depth) {
        std::vector<const MsnTrigger*> now;
        now.swap(frontier);
        for (auto* t : now) {
            if (out.system.empty() && !t->system.empty() && !iequals(t->system, "ALL") && !iequals(t->system, "ANY"))
                out.system = t->system;
            for (auto& c : t->conditions) {
                bool loc = iequals(c.name, "LocEnter");
                std::string base = iequals(c.name, "BaseEnter") ? c.arg(0) : loc ? c.arg(1) : "";
                if (base.empty()) continue;
                std::string room = loc ? c.arg(0) : "";
                auto same = [&](const MissionStart::Place& p) { return iequals(p.base, base); };
                auto it = std::find_if(out.places.begin(), out.places.end(), same);
                if (it == out.places.end()) out.places.push_back({base, room});
                else if (it->room.empty()) it->room = room;
            }
        }
        for (auto* t : now)
            for (auto& a : t->actions)
                if (iequals(a.name, "ActTrig")) visit(script.trigger(a.arg(0)));
    }
    return out;
}

const std::vector<std::string>& story_missions() {
    static const std::vector<std::string> list{"M01a", "M01b", "M02", "M03", "M04", "M05", "M06",
                                               "M07",  "M08",  "M09", "M10", "M11", "M12", "M13"};
    return list;
}

std::string next_story_mission(std::string_view mission) {
    auto& l = story_missions();
    for (std::size_t i = 0; i + 1 < l.size(); ++i)
        if (iequals(l[i], mission)) return l[i + 1];
    return {};
}

}  // namespace sterrenvaarder::game
