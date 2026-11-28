// SPDX-License-Identifier: MPL-2.0
// Sterrenvaarder: fly your own ship through a star system of your own game data.
//
//   sterrenvaarder --data <Freelancer DATA dir> [--mod <dir>]... [--system Li01]
//                  [--ship li_elite] [--width 2560 --height 1080] [--scale 0.77] [--msaa 4]
//                  [--lod-scale 1] [--hud-aspect 1.778] [--hud-config hud.ini] [--postfx postfx.ini] [--postfx-preset vivid] [--fov 70] [--free]
//                  [--screenshot out.png [--sim 4 --throttle 1 --cursor 0.3,-0.1]]
//                  [--camera x,y,z --look x,y,z]   (spawn point / free camera)
//                  [--new-game] [--load save.ini] [--save-file save.ini] [--exe <EXE dir>]
//                  [--buy good,count]... [--tab 0-2]  (screenshot runs: trade after docking)
//                  [--credits n] [--rank n] [--rep group,value]  (testing)
//
// Flight controls: mouse = steer (Space toggles mouse flight), W/S = throttle,
//   Shift+W = cruise, A/D = strafe, Q/E = roll, Z = stop engines, T = next target,
//   F3 = autopilot to the target (dock, trade lane, jump gate) / launch when docked,
//   M = navigation map, F5 = quick save, F9 = quick load, F11 = fullscreen, Esc = quit.
// Docked: Up/Down = select, Right = buy, Left = sell (Shift = as many as possible).
// Free camera (--free): right mouse = look, WASD/QE = move, Shift = boost, wheel = speed.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <set>
#include <string>
#include <vector>

#include "game/ai.hpp"
#include "game/combat.hpp"
#include "game/flight.hpp"
#include "game/hud.hpp"
#include "game/mission.hpp"
#include "game/population.hpp"
#include "game/navigation.hpp"
#include "game/particles.hpp"
#include "game/trade.hpp"
#include "render/renderer.hpp"
#include "sterrenvaarder/economy.hpp"
#include "sterrenvaarder/effects.hpp"
#include "sterrenvaarder/mission.hpp"
#include "sterrenvaarder/factions.hpp"
#include "sterrenvaarder/pilots.hpp"
#include "sterrenvaarder/thn.hpp"
#include "game/skin.hpp"
#include "game/thn_player.hpp"
#include "game/vibes.hpp"
#include "game/mixer.hpp"
#include "game/music.hpp"
#include "game/radio.hpp"
#include "sterrenvaarder/audio.hpp"
#include "sterrenvaarder/sounds.hpp"
#include "sterrenvaarder/voices.hpp"
#include "sterrenvaarder/anm.hpp"
#include "sterrenvaarder/characters.hpp"
#include "sterrenvaarder/dfm.hpp"
#include "sterrenvaarder/mbases.hpp"
#include "sterrenvaarder/population.hpp"
#include "sterrenvaarder/resources.hpp"
#include "sterrenvaarder/ships.hpp"
#include "sterrenvaarder/png.hpp"

using namespace sterrenvaarder;
using namespace sterrenvaarder::render;
using sterrenvaarder::game::Quat;

namespace {

DVec3 parse_vec(const std::string& s) {
    DVec3 v;
    std::sscanf(s.c_str(), "%lf,%lf,%lf", &v.x, &v.y, &v.z);
    return v;
}

struct Args {
    std::vector<std::string> mounts;
    std::string system = "Li01";
    bool system_given = false;
    int width = 1920, height = 1080;
    RenderSettings settings;
    std::string screenshot;
    bool has_camera = false, has_look = false;
    DVec3 camera, look;
    bool free = false;
    std::string ship = "li_elite";
    float hud_aspect = -1;  // < 0: from the HUD config
    std::string hud_config;
    std::string postfx_config, postfx_preset;
    std::string hud_font;  // a font file, a family name, or "stroke"
    float fov = 0;
    int npcs = 0;
    std::string npc_ship = "pi_fighter";
    bool cruise = false;    // screenshot runs: hold cruise (it charges first)
    double npc_die = -1;    // screenshot runs: test NPCs are destroyed at this time (s)
    std::string mission;    // --mission M01a: run that story mission's script
    double win = -1;        // --win T: the mission succeeds at T seconds (tests the story flow)
    std::string thorn;      // --thorn scene.thn,object: play that space scene once in space
    std::string answer;     // screenshot runs: answer a mission offer (accept / reject)
    double launch = -1;     // screenshot runs: launch from the base at this sim time (s)
    bool no_traffic = false;  // no random traffic
    bool no_characters = false;  // rooms without their characters
    bool no_sound = false;        // no audio device
    bool unhurt = false;          // dev: the player's hull never drops below 1 (long autoplay runs)
    bool show_map = false;    // open the navigation map
    std::string npc_pilot;  // empty: the pilot npcships.ini gives this ship, else a default
    bool fire = false;
    bool autoplay = false;                            // test runs: fly and fight for the player (see FlightSession::autoplay)
    std::string dock;  // screenshot runs: autopilot to this object first
    bool ship_given = false;
    bool new_game = false;
    std::string load, save_file, exe, until_mission;
    std::vector<std::pair<std::string, float>> reps;  // testing: --rep group,value
    std::vector<std::pair<std::string, int>> buys;  // screenshot runs: trades once docked
    int tab = 0;                                      // screenshot runs: base screen tab (0-3)
    double tab_at = -1;                               // ... opened at this time (--tab N@T), else at the start
    std::vector<std::pair<int, double>> later_tabs;   // more steps: --tab 3@250,room@500 (room = back to the start room)
    long long credits = -1;                           // testing: override credits
    int rank = -1;                                    // testing: override level
    double sim = 0;
    float throttle = 1;
    float cursor_x = 0, cursor_y = 0;
};

Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + k);
            return argv[++i];
        };
        if (k == "--data" || k == "--mod") a.mounts.push_back(next());
        else if (k == "--system") { a.system = next(); a.system_given = true; }
        else if (k == "--width") a.width = std::stoi(next());
        else if (k == "--height") a.height = std::stoi(next());
        else if (k == "--scale") a.settings.render_scale = std::stof(next());
        else if (k == "--sharpness") a.settings.sharpness = std::stof(next());
        else if (k == "--msaa") a.settings.msaa = std::stoi(next());
        else if (k == "--exposure") a.settings.exposure = std::stof(next());
        else if (k == "--lod-scale") a.settings.lod_scale = std::stof(next());
        else if (k == "--normal-strength") a.settings.normal_strength = std::stof(next());
        else if (k == "--screenshot") a.screenshot = next();
        else if (k == "--camera") { a.camera = parse_vec(next()); a.has_camera = true; }
        else if (k == "--look") { a.look = parse_vec(next()); a.has_look = true; }
        else if (k == "--free") a.free = true;
        else if (k == "--ship") { a.ship = next(); a.ship_given = true; }
        else if (k == "--new-game") a.new_game = true;
        else if (k == "--autoplay") a.autoplay = true;
        else if (k == "--load") a.load = next();
        else if (k == "--save-file") a.save_file = next();
        else if (k == "--until-mission") a.until_mission = next();
        else if (k == "--exe") a.exe = next();
        else if (k == "--tab") {
            std::string v = next();
            // N, N@T, or a list of steps N@T,room@T (room: leave the dealer for the start room)
            bool first = true;
            for (std::size_t from = 0; from <= v.size();) {
                auto comma = v.find(',', from);
                std::string step = v.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
                from = comma == std::string::npos ? v.size() + 1 : comma + 1;
                auto at = step.find('@');
                std::string what = step.substr(0, at);
                int n = what == "room" ? -1 : std::stoi(what);
                double when = at == std::string::npos ? -1 : std::stod(step.substr(at + 1));
                if (first) a.tab = n, a.tab_at = when;
                else a.later_tabs.emplace_back(n, when);
                first = false;
            }
        }
        else if (k == "--credits") a.credits = std::stoll(next());
        else if (k == "--rank") a.rank = std::stoi(next());
        else if (k == "--rep") {
            auto v = next();
            auto comma = v.find(',');
            if (comma == std::string::npos) throw std::runtime_error("--rep wants group,value");
            a.reps.emplace_back(to_lower(v.substr(0, comma)), std::stof(v.substr(comma + 1)));
        }
        else if (k == "--buy") {
            auto v = next();
            auto comma = v.find(',');
            a.buys.emplace_back(v.substr(0, comma), comma == std::string::npos ? 1 : std::stoi(v.substr(comma + 1)));
        }
        else if (k == "--hud-aspect") a.hud_aspect = std::stof(next());
        else if (k == "--hud-config") a.hud_config = next();
        else if (k == "--postfx") a.postfx_config = next();
        else if (k == "--hud-font") a.hud_font = next();
        else if (k == "--postfx-preset") a.postfx_preset = next();
        else if (k == "--fov") a.fov = std::stof(next());
        else if (k == "--npcs") a.npcs = std::stoi(next());
        else if (k == "--npc-ship") a.npc_ship = next();
        else if (k == "--npc-pilot") a.npc_pilot = next();
        else if (k == "--mission") a.mission = next();
        else if (k == "--answer") a.answer = next();
        else if (k == "--win") a.win = std::stod(next());
        else if (k == "--thorn") a.thorn = next();
        else if (k == "--launch") a.launch = std::stod(next());
        else if (k == "--no-traffic") a.no_traffic = true;
        else if (k == "--no-characters") a.no_characters = true;
        else if (k == "--no-sound") a.no_sound = true;
        else if (k == "--unhurt") a.unhurt = true;
        else if (k == "--map") a.show_map = true;
        else if (k == "--npc-die") a.npc_die = std::stod(next());
        else if (k == "--fire") a.fire = true;
        else if (k == "--dock") a.dock = next();
        else if (k == "--sim") a.sim = std::stod(next());
        else if (k == "--throttle") a.throttle = std::stof(next());
        else if (k == "--cruise") a.cruise = true;
        else if (k == "--cursor") std::sscanf(next().c_str(), "%f,%f", &a.cursor_x, &a.cursor_y);
        else throw std::runtime_error("unknown option " + k);
    }
    if (a.mounts.empty()) throw std::runtime_error("usage: sterrenvaarder --data <Freelancer DATA dir> [--system Li01]");
    return a;
}

void place_default_camera(Camera& cam, const StarSystem& sys) {
    // Start near the first planet or station, looking at it.
    for (auto& o : sys.objects) {
        if (o.archetype.find("planet") == std::string::npos) continue;
        DVec3 p{o.pos.x, o.pos.y, o.pos.z};
        cam.pos = p + DVec3{0, 2500, 12000};
        cam.look_at(p);
        return;
    }
}

// World-space direction through a screen point (where the guns converge).
Vec3 aim_through(const Camera& cam, float px, float py, float w, float h) {
    float t = std::tan(cam.fov_y * 0.5f);
    float nx = (px / w * 2.f - 1.f) * t * (w / h), ny = (1.f - py / h * 2.f) * t;
    Vec3 f = cam.forward(), r = cam.right(), u = cam.up();
    return render::normalize(Vec3{f.x + r.x * nx + u.x * ny, f.y + r.y * nx + u.y * ny, f.z + r.z * nx + u.z * ny});
}

// Guns for a ship from its loadout, at the hardpoints of its model.
std::vector<game::Gun> guns_for(const ShipDatabase& db, const Vfs& vfs, const ShipArchetype& arch, const Loadout* lo) {
    std::vector<game::Gun> guns;
    if (!lo) return guns;
    std::vector<Hardpoint> hps;
    try {
        hps = Model::load(vfs.load_with_fallback(arch.model, [](std::vector<std::uint8_t> b) { return UtfFile::parse(std::move(b)); }))
                  .hardpoints_in_model_space();
    } catch (const std::exception&) {
    }
    for (auto& e : lo->equip) {
        const GunArchetype* g = db.gun(e.item);
        if (!g) continue;
        game::Gun gun;
        gun.arch = g;
        gun.munition = db.munition(g->projectile);
        for (auto& h : hps)
            if (iequals(h.name, e.hardpoint)) gun.offset = h.position;
        guns.push_back(gun);
    }
    return guns;
}

// An effect fixed to a point of a ship (engine flames at the HpEngine hardpoints).
struct AttachedFx {
    Vec3 offset;  // model space
    game::EffectInstance fx;
};

// The shield bubble: centre and half-extents a little beyond the box around the ship's
// hardpoints (leaving out the external camera point, which sits far behind the ship).
struct ShieldShape { Vec3 center{}, radii{4, 4, 4}; };
ShieldShape shield_shape_for(const std::vector<Hardpoint>& hps) {
    Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (auto& h : hps) {
        if (to_lower(h.name).find("cockpitex") != std::string::npos) continue;
        lo = {std::min(lo.x, h.position.x), std::min(lo.y, h.position.y), std::min(lo.z, h.position.z)};
        hi = {std::max(hi.x, h.position.x), std::max(hi.y, h.position.y), std::max(hi.z, h.position.z)};
    }
    ShieldShape s;
    if (lo.x > hi.x) return s;
    s.center = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f};
    auto r = [](float a, float b) { return std::max(2.5f, (b - a) * 0.5f * 1.2f + 1.f); };
    s.radii = {r(lo.x, hi.x), r(lo.y, hi.y), r(lo.z, hi.z)};
    return s;
}

std::vector<Hardpoint> model_hardpoints(const Vfs& vfs, const ShipArchetype& arch) {
    try {
        return Model::load(vfs.load_with_fallback(arch.model, [](std::vector<std::uint8_t> b) { return UtfFile::parse(std::move(b)); }))
            .hardpoints_in_model_space();
    } catch (const std::exception&) {
        return {};
    }
}

// The engine's flame effect at each engine hardpoint of the ship's model.
std::vector<AttachedFx> engine_fx_for(const EffectDb& fxdb, const Vfs& vfs, const ShipArchetype& arch,
                                      const EngineArchetype* engine, std::uint32_t seed, std::vector<std::string>& textures) {
    std::vector<AttachedFx> out;
    if (!engine || engine->flame_effect.empty()) return out;
    ResolvedEffect fx = fxdb.resolve(engine->flame_effect);
    if (!fx) return out;
    for (auto& t : fx.vis->textures) textures.push_back(t);
    for (auto& h : model_hardpoints(vfs, arch))
        if (to_lower(h.name).starts_with("hpengine")) out.push_back({h.position, game::EffectInstance(fx, seed++)});
    return out;
}

// The engine's cruise trail (charge glow, cruise fire, contrail) at each engine hardpoint;
// the player's own ship uses trail_effect_player when the engine has one.
std::vector<AttachedFx> trail_fx_for(const EffectDb& fxdb, const Vfs& vfs, const ShipArchetype& arch,
                                     const EngineArchetype* engine, bool player, std::uint32_t seed,
                                     std::vector<std::string>& textures) {
    std::vector<AttachedFx> out;
    if (!engine) return out;
    const std::string& name = player && !engine->trail_effect_player.empty() ? engine->trail_effect_player : engine->trail_effect;
    if (name.empty()) return out;
    ResolvedEffect fx = fxdb.resolve(name);
    if (!fx) return out;
    for (auto& t : fx.vis->textures) textures.push_back(t);
    for (auto& h : model_hardpoints(vfs, arch))
        if (to_lower(h.name).starts_with("hpengine")) out.push_back({h.position, game::EffectInstance(fx, seed++)});
    return out;
}

// Damage fuses: as the hull drops past each fuse's hit points, its effects (sparks, fire,
// smoke) start at one of the hardpoints it names and stay with the ship.
struct DamageFx {
    std::vector<Hardpoint> hardpoints;
    Vec3 shield_center{}, shield_radii{4, 4, 4};  // shield bubble in the ship's frame
    std::vector<bool> lit;
    std::vector<AttachedFx> fx;
};

// A computer-controlled ship: same flight model and weapons as the player.
struct NpcShip {
    std::string name;
    bool held_off = false;  // PlayerEnemyClamp: too many others are attacking the player
    const ShipArchetype* arch = nullptr;
    game::FlightModel model{game::FlightParams{}};
    game::ShipState ship;
    game::FlightInput input;
    game::Combatant body;
    std::vector<game::Gun> guns;
    Renderer::ModelHandle mesh;
    float burst = 0;  // > 0 firing, < 0 pausing (seconds left)
    std::optional<game::FighterAi> ai;  // from the original pilot data, when found
    std::vector<AttachedFx> engine_fx, trail_fx;
    const EngineArchetype* engine = nullptr;  // its engine (the hum heard nearby)
    DamageFx damage;
    std::vector<Vec3> part_offsets;  // where each model part sits, for breaking up into wreckage
    bool hostile = true;             // attacks the player (mission ships can be friends)
    std::string faction;             // its faction group (for fights between ships), when known
    std::vector<std::string> names;  // mission nickname and labels (for SetVibe), when a mission spawned it
    bool cloaked = false;            // mission Cloak: unseen and untargetable
    std::string mission_name;        // [MsnShip] nickname, when a mission spawned it
    // Mission orders ([ObjList] steps given by GiveObjList), worked through in order.
    std::vector<MsnCommand> orders;
    std::size_t order_step = 0;
    float order_time = 0;  // seconds in the current step
    int order_sub = 0;     // GotoSpline: the point on the curve it flies to now
    float order_fought = 0;  // seconds a fight has kept it from the current step
    bool docked_away = false;
    std::optional<game::LaneTrip> lane;  // riding a trade lane (Dock order on a ring)
    float lifetime = -1;  // mission SetLifeTime: seconds left before it leaves the scene (< 0: no limit)
    // Random traffic: the zone it belongs to (-1 = not traffic), its ship entry and job.
    int pop_zone = -1;
    const NpcShipArch* pop_arch = nullptr;
    std::string pop_behavior;
    bool pop_leader = false;
};

struct Explosion {
    DVec3 pos;
    float age = 0, size = 30;
};

// The original base room behind the base screen: the set, props and lights from the
// room's scene scripts, seen through the room's own camera.

// Who lives on the bases, what they wear and how they move: loaded once from the player's data.
struct CharacterData {
    std::vector<BaseCrowd> bases;
    CharacterParts parts;
    AnmLibrary anims;
    std::map<std::string, std::unique_ptr<DfmModel>> meshes;  // by normalised path
    bool loaded = false;

    void load(const Vfs& vfs) {
        if (loaded) return;
        loaded = true;
        try {
            if (vfs.exists("missions/mbases.ini")) bases = parse_mbases(parse_ini(vfs.read("missions/mbases.ini")));
            if (vfs.exists("characters/bodyparts.ini")) parts.add_body_parts(parse_ini(vfs.read("characters/bodyparts.ini")));
            if (vfs.exists("characters/costumes.ini")) parts.add_costumes(parse_ini(vfs.read("characters/costumes.ini")));
            for (auto& f : parts.animation_files()) {
                std::string path = normal_path(f);
                if (!vfs.exists(path)) continue;
                auto file = UtfFile::parse(vfs.read(path));
                anims.add(file->root());
            }
        } catch (const std::exception& e) {
            SDL_Log("characters: %s", e.what());
        }
        SDL_Log("characters: %zu bases, %zu parts, %zu animations", bases.size(), parts.part_count(), anims.scripts().size());
    }
    static std::string normal_path(std::string p) {
        p = to_lower(p);
        std::replace(p.begin(), p.end(), '\\', '/');
        return p;
    }
    const BaseCrowd* base(std::string_view nick) const {
        for (auto& b : bases)
            if (iequals(b.nickname, nick)) return &b;
        return nullptr;
    }
    // The mesh of a body part, read once.
    const DfmModel* mesh(const Vfs& vfs, const std::string& part, std::string* path_out = nullptr) {
        const BodyPart* p = parts.part(part);
        if (!p) return nullptr;
        std::string path = normal_path(p->mesh);
        if (path_out) *path_out = path;
        auto it = meshes.find(path);
        if (it == meshes.end()) {
            std::unique_ptr<DfmModel> m;
            try {
                if (vfs.exists(path)) m = std::make_unique<DfmModel>(DfmModel::load(UtfFile::parse(vfs.read(path))->root()));
            } catch (const std::exception& e) {
                SDL_Log("character mesh %s: %s", path.c_str(), e.what());
            }
            it = meshes.emplace(path, std::move(m)).first;
        }
        return it->second.get();
    }
};

struct RoomView {
    std::optional<BaseRooms> rooms;
    std::string base, current;
    struct Model { Renderer::ModelHandle mesh; DVec3 pos; Mat4 rot; };
    std::vector<Model> models;
    // Ship dealer: the pads ([ForSaleShipPlacement] markers) and the ships shown on them.
    struct Pad { std::string name; Vec3 pos; Mat3 orient; };
    std::vector<Pad> pads;  // in room-file order
    std::vector<Model> ships;
    std::vector<std::string> shown_ships;  // ship nicknames on the pads, for change detection
    RoomLighting lighting;
    Camera cam;
    // The room's fixed characters (bartender, dealers): body, head and hands on their spot,
    // playing their idle animation.
    struct Figure {
        struct Part { Renderer::ModelHandle mesh; const DfmModel* model = nullptr; std::string hardpoint; };
        Part body;
        std::vector<Part> parts;  // head and hands, hung on the body's hardpoints
        game::Xform spot;
        const AnmScript* anim = nullptr;
        float time = 0, time_scale = 1;
    };
    std::vector<Figure> figures;
    CharacterData* chars = nullptr;
    int figure_serial = 0;
    double last_time = -1;
    // A cutscene playing in this room: it takes over the camera until it ends.
    std::string pending_scene;
    std::unique_ptr<ThnScript> scene;
    std::unique_ptr<game::ThnPlayer> scene_player;
    std::vector<std::pair<std::string, Figure>> scene_figures;  // scene entity -> its character
    float scene_time = 0;
    // Scene sounds that started since the last look (played by the session's mixer).
    struct SoundCue { std::string sound; float attenuation = 0, duration = 0; bool loop = false; };
    std::vector<SoundCue> sound_cues;
    float sound_clock = -1;  // scene time up to which sounds have started
    Camera room_cam;  // the room's own camera, back when the scene ends
    int scenes_played = 0;
    Renderer* renderer_for_scene = nullptr;

    void start_scene(const Vfs& vfs) {
        std::string path = pending_scene;
        pending_scene.clear();
        if (path.empty() || !vfs.exists(path)) return;
        try {
            scene = std::make_unique<ThnScript>(ThnScript::parse(vfs.read(path)));
            scene_player = std::make_unique<game::ThnPlayer>(*scene);
            scene_time = 0;
            sound_clock = -1;
            room_cam = cam;
            scene_figures.clear();
            if (chars && renderer_for_scene) {
                chars->load(vfs);
                for (auto& e : scene->entities) {
                    if (e.type != "DEFORMABLE") continue;
                    const Costume* c = chars->parts.costume(e.template_name);
                    Figure f;
                    if (c && dress(vfs, *renderer_for_scene, f, c->body, c->head, c->left_hand, c->right_hand))
                        scene_figures.emplace_back(e.name, std::move(f));
                }
            }
            SDL_Log("room scene: %zu entities, %zu moves, %zu cuts, %zu characters, %.1f s", scene->entities.size(),
                    scene->moves.size(), scene->cuts.size(), scene_figures.size(), scene_player->duration());
        } catch (const std::exception& e) {
            SDL_Log("room scene %s: %s", path.c_str(), e.what());
        }
    }

    void update_scene(float dt) {
        if (!scene_player) return;
        scene_time += dt;
        if (scene_player->done(scene_time)) {
            scene_player.reset();
            scene.reset();
            scene_figures.clear();
            cam = room_cam;
            ++scenes_played;
            SDL_Log("room scene ended");
            return;
        }
        scene_player->seek(scene_time);
        for (std::size_t i : scene_player->sounds_between(sound_clock, scene_time)) {
            const ThnSound& so = scene->sounds[i];
            if (const ThnEntity* e = scene->entity(so.target); e && !e->template_name.empty())
                sound_cues.push_back({e->template_name, e->attenuation, so.duration, so.loop});
        }
        sound_clock = scene_time;
        // Characters: where the scene has them, playing the motion they last started.
        for (auto& [name, f] : scene_figures) {
            if (auto* st = scene_player->state(name)) {
                f.spot.r = st->orient;
                f.spot.t = st->pos;
            }
            const ThnMotion* now = nullptr;
            for (auto& m : scene->motions)
                if (iequals(m.target, name) && m.time <= scene_time && (!now || m.time >= now->time)) now = &m;
            f.anim = now ? chars->anims.script(now->animation) : nullptr;
            if (f.anim) {
                float t = now->start_time + (scene_time - now->time) * (now->time_scale > 0 ? now->time_scale : 1);
                float len = std::max(f.anim->length(), 1e-3f);
                f.time = now->loop ? std::fmod(t, len) : std::min(t, len);
            }
            if (renderer_for_scene) renderer_for_scene->pose_character(f.body.mesh, f.anim, f.time);
        }
        game::ThnPlayer::View v;
        if (!scene_player->view(v)) return;
        cam.pos = {v.pos.x, v.pos.y, v.pos.z};
        cam.set_basis(v.forward, v.up);
        cam.fov_y = v.fov_y;
        cam.near_plane = v.near_plane;
    }  // instance names for the renderer
    bool viewed = false;  // the room has its camera (a planetscape may show no models of its own)
    bool active() const { return viewed || !models.empty(); }

    void clear() {
        rooms.reset();
        base.clear();
        current.clear();
        viewed = false;
        models.clear();
        pads.clear();
        ships.clear();
        shown_ships.clear();
        figures.clear();
    }

    void load_base(const Vfs& vfs, const std::string& b) {
        clear();
        base = b;
        try {
            rooms = BaseRooms::load(vfs, base_file_of(vfs, b));
        } catch (const std::exception& e) {
            SDL_Log("base rooms of %s: %s", b.c_str(), e.what());
        }
    }

    // Shows a room (by nickname); falls back to the base's start room.
    void show(const Vfs& vfs, const PetalDb& petal, Renderer& r, std::string_view wanted) {
        if (!rooms) return;
        const RoomInfo* info = rooms->room(wanted);
        if (!info) info = rooms->room(rooms->start_room);
        if (!info || iequals(info->nickname, current)) return;
        current = info->nickname;
        models.clear();
        figures.clear();
        pads.clear();
        ships.clear();
        shown_ships.clear();
        lighting = {};
        std::vector<Pad> markers;
        std::vector<std::string> scripts{info->set_script};
        scripts.insert(scripts.end(), info->scenes.begin(), info->scenes.end());
        bool have_cam = false;
        Color3 light_amb{0, 0, 0};  // lights add their ambient term to the scene's
        for (auto& path : scripts) {
            if (path.empty() || !vfs.exists(path)) continue;
            ThnScript s;
            try {
                s = ThnScript::parse(vfs.read(path));
            } catch (const std::exception& e) {
                SDL_Log("%s: %s", path.c_str(), e.what());
                continue;
            }
            for (auto& e : s.entities) {
                if (e.type == "SCENE" && (lighting.ambient.r + lighting.ambient.g + lighting.ambient.b) == 0) lighting.ambient = e.ambient;
                if (e.type == "LIGHT" && e.light_on) {
                    SystemLight l;
                    l.nickname = e.name;
                    l.pos = e.pos;
                    l.color = e.diffuse;
                    l.range = e.range > 0 ? e.range : 50.f;
                    l.atten = e.atten;
                    l.directional = e.light_type == "L_DIRECT";
                    light_amb.r += e.light_ambient.r;
                    light_amb.g += e.light_ambient.g;
                    light_amb.b += e.light_ambient.b;
                    lighting.lights.push_back(l);
                }
                if (e.type == "CAMERA" && !have_cam && iequals(e.name, info->camera)) {
                    have_cam = true;
                    cam = Camera{};
                    cam.pos = {e.pos.x, e.pos.y, e.pos.z};
                    cam.set_basis(e.forward(), e.up());
                    float aspect = e.hvaspect > 0 ? e.hvaspect : 4.f / 3.f;
                    cam.fov_y = 2.f * std::atan(std::tan(e.fovh * 3.14159265f / 360.f) / aspect);
                    cam.near_plane = e.near_plane > 0 ? e.near_plane : 0.2f;
                }
                if (e.type == "MARKER") markers.push_back({e.name, e.pos, e.orient});
                if ((e.type == "COMPOUND" || e.type == "PROP") && e.flags.find("HIDDEN") == std::string::npos) {
                    const std::string* file = petal.model(e.template_name);
                    if (!file) continue;
                    try {
                        auto h = r.load_model(*file, {});
                        if (h) models.push_back({h, {e.pos.x, e.pos.y, e.pos.z}, Mat4::from_rows3(e.orient)});
                    } catch (const std::exception& ex) {
                        SDL_Log("room model %s: %s", file->c_str(), ex.what());
                    }
                }
            }
        }
        lighting.ambient.r += light_amb.r;
        lighting.ambient.g += light_amb.g;
        lighting.ambient.b += light_amb.b;
        SDL_Log("room %s/%s: %zu models, %zu lights, camera %s", base.c_str(), current.c_str(), models.size(),
                lighting.lights.size(), have_cam ? info->camera.c_str() : "(none)");
        if (!have_cam) models.clear();  // nothing sensible to show
        viewed = have_cam;
        for (auto& want : info->ship_placements)
            for (auto& m : markers)
                if (iequals(m.name, want)) { pads.push_back(m); break; }
        // The pad the room camera looks at most directly comes first: it shows the
        // selected ship.
        auto facing = [&](const Pad& p) {
            Vec3 d{p.pos.x - static_cast<float>(cam.pos.x), p.pos.y - static_cast<float>(cam.pos.y),
                   p.pos.z - static_cast<float>(cam.pos.z)};
            float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            Vec3 f = cam.forward();
            return len > 0 ? (d.x * f.x + d.y * f.y + d.z * f.z) / len : -1.f;
        };
        std::stable_sort(pads.begin(), pads.end(), [&](const Pad& a, const Pad& b) { return facing(a) > facing(b); });
        if (chars && have_cam) place_fixtures(vfs, r, markers);
    }

    // Gives a figure its body, head and hands (body part nicknames); false without a body.
    bool dress(const Vfs& vfs, Renderer& r, Figure& f, const std::string& body, const std::string& head,
               const std::string& left, const std::string& right) {
        auto part = [&](const std::string& nick, const char* hardpoint) {
            Figure::Part p;
            std::string path;
            p.model = nick.empty() ? nullptr : chars->mesh(vfs, nick, &path);
            if (!p.model) return p;
            try {
                p.mesh = r.load_character(path, {}, "fig" + std::to_string(++figure_serial));
            } catch (const std::exception& e) {
                SDL_Log("character %s: %s", path.c_str(), e.what());
            }
            p.hardpoint = hardpoint;
            return p;
        };
        f.body = part(body, "");
        if (!f.body.mesh) return false;
        for (auto [nick, hp] : {std::pair{&head, "hp_neck"}, std::pair{&left, "hp_left b"}, std::pair{&right, "hp_right b"}})
            if (auto p = part(*nick, hp); p.mesh) f.parts.push_back(std::move(p));
        return true;
    }

    // The fixed characters of this room, each on its marker with its idle animation.
    void place_fixtures(const Vfs& vfs, Renderer& r, const std::vector<Pad>& markers) {
        chars->load(vfs);
        const BaseCrowd* crowd = chars->base(base);
        const BaseRoomCrowd* here = crowd ? crowd->room(current) : nullptr;
        if (!here) return;
        for (auto& fx : here->fixtures) {
            const Pad* spot = nullptr;
            for (auto& m : markers)
                if (iequals(m.name, fx.spot)) spot = &m;
            const BaseNpc* npc = crowd->npc(fx.npc);
            if (!spot || !npc) continue;
            Figure f;
            f.spot.r = spot->orient;
            f.spot.t = spot->pos;
            if (!dress(vfs, r, f, npc->body, npc->head, npc->left_hand, npc->right_hand)) continue;
            // The idle script's looping motion, else its first.
            if (!fx.fidget.empty() && vfs.exists(fx.fidget)) {
                try {
                    ThnScript s = ThnScript::parse(vfs.read(fx.fidget));
                    const ThnMotion* pick = nullptr;
                    for (auto& m : s.motions)
                        if (!pick || (m.loop && !pick->loop)) pick = &m;
                    if (pick) {
                        f.anim = chars->anims.script(pick->animation);
                        f.time_scale = pick->time_scale > 0 ? pick->time_scale : 1;
                    }
                } catch (const std::exception& e) {
                    SDL_Log("%s: %s", fx.fidget.c_str(), e.what());
                }
            }
            {
                // Feet relative to the spot (y up), at the start of the idle animation.
                auto pts = game::skin_points(*f.body.model, f.body.model->levels.front(), game::pose_bones(*f.body.model, f.anim, 0));
                float lo = 1e9f, hi = -1e9f;
                for (auto& q : pts) {
                    lo = std::min(lo, q.y);
                    hi = std::max(hi, q.y);
                }
                SDL_Log("character on %s: %zu parts, idle %s (root height %.2f), feet %.2f, top %.2f", fx.role.c_str(),
                        f.parts.size(), f.anim ? "found" : "none", f.anim ? f.anim->root_height : 0.f, lo, hi);
            }
            figures.push_back(std::move(f));
        }
        SDL_Log("room %s/%s: %zu characters", base.c_str(), current.c_str(), figures.size());
    }

    void update_figures(Renderer& r, float dt) {
        for (auto& f : figures) {
            if (f.anim) {
                float len = std::max(f.anim->length(), 1e-3f);
                f.time = std::fmod(f.time + dt * f.time_scale, len);
            }
            r.pose_character(f.body.mesh, f.anim, f.time);
        }
    }

    // Puts these ships (archetype nicknames, selected first) on the dealer's pads.
    void set_ships(const ShipDatabase& db, Renderer& r, const std::vector<std::string>& wanted) {
        if (wanted == shown_ships) return;
        shown_ships = wanted;
        ships.clear();
        for (std::size_t i = 0; i < wanted.size() && i < pads.size(); ++i) {
            const ShipArchetype* a = db.ship(wanted[i]);
            if (!a) continue;
            try {
                if (auto h = r.load_model(a->model, a->material_libraries))
                    ships.push_back({h, {pads[i].pos.x, pads[i].pos.y, pads[i].pos.z}, Mat4::from_rows3(pads[i].orient)});
            } catch (const std::exception& ex) {
                SDL_Log("dealer ship %s: %s", a->model.c_str(), ex.what());
            }
        }
    }

    void draw(Renderer& r) const {
        auto put = [&](Renderer::ModelHandle h, const game::Xform& x) {
            r.draw_model(h, {x.t.x, x.t.y, x.t.z}, Mat4::from_rows3(x.r), {});
        };
        std::vector<const Figure*> all;
        for (auto& f : figures) all.push_back(&f);
        for (auto& [n, f] : scene_figures) all.push_back(&f);
        for (const Figure* fp : all) {
            const Figure& f = *fp;
            // The idle animation says how high the root rides above the spot on the floor.
            game::Xform lift;
            lift.t = {0, f.anim ? f.anim->root_height : 0.f, 0};
            game::Xform place = f.spot * lift;
            put(f.body.mesh, place);
            auto pose = game::pose_bones(*f.body.model, f.anim, f.time);
            for (auto& p : f.parts) {
                game::Xform at;
                if (game::attach_part(*f.body.model, pose, *p.model, game::pose_bones(*p.model), p.hardpoint, at))
                    put(p.mesh, place * at);
            }
        }
        for (auto& m : models) r.draw_model(m.mesh, m.pos, m.rot, {});
        for (auto& m : ships) r.draw_model(m.mesh, m.pos, m.rot, {});
    }
};

// The player's ship, its flight model, the chase camera and the HUD state.
struct FlightSession {
    const ShipArchetype* arch = nullptr;
    game::FlightModel model{game::FlightParams{}};
    game::ShipState ship;
    game::FlightInput input;
    Renderer::ModelHandle mesh;
    Quat cam_orient;
    bool mouse_flight = true;
    int target = -1;  // index into contacts
    std::vector<game::HudContact> contacts;
    float win_fovx = 54.432f;  // cameras.ini [WinCamera]: the original interface view
    std::unordered_map<std::string, Renderer::ModelHandle> hud_models;
    bool hud_meshes_loaded = false;

    // Combat
    game::Combatant body;
    std::vector<game::Gun> guns;
    std::vector<NpcShip> npcs;
    game::CombatWorld world;
    int next_body_id = 1;  // combatant ids: 0 is the player
    std::mt19937 traffic_rng{99};

    // Story mission: its script, the runner, and what the HUD shows from it.
    struct Mission {
        MissionScript script;
        std::vector<NpcShipArch> archs;
        std::vector<FormationShape> shapes;
        std::optional<game::MissionRunner> runner;
        std::string objective;  // current objective text
        struct Comm { std::string speaker, line; float left; std::string voice; bool started = false; };
        // Nags (NagDistLeaving / NagDistTowards = name, speaker, line, x, y, z, text ids, distance):
        // while the player is farther than the distance from the point, the speaker reminds them
        // with the line and the text, every kNagInterval seconds, until NagOff. Our reading.
        struct Nag { std::string name, speaker, line; DVec3 pos; std::uint32_t ids = 0; double dist = 0; float wait = 0; };
        std::vector<Nag> nags;
        std::vector<Comm> comms;  // radio calls: one plays at a time
        std::string result;       // shown when the mission ends
        std::vector<std::string> unhandled;  // action names logged once
        std::string title, offer;            // the offer (SetTitle, SetOffer), shown in the bar
        std::vector<std::string> history;    // NNIds HISTORY: the mission log
        struct Waypoint { std::string system, object, label; std::optional<DVec3> pos; };
        std::optional<Waypoint> waypoint;    // where the objective leads (NNPath, navmarker)
        struct Rtc { std::string path; MsnRtc def; bool repeatable = false, played = false; };
        std::vector<Rtc> rtcs;               // queued room cutscenes (AddRTC), played in rooms
        bool random_pop = true;              // RandomPop: random traffic on or off
        struct PopBlock { DVec3 c; double r; };
        std::vector<PopBlock> pop_blocks;    // RandomPopSphere ..., off: no new traffic there
        std::string name;                    // e.g. "M02"
        std::vector<MsnCommand> state_log;   // state actions so far, replayed when loading
        std::string checkpoint;              // the [Mission] save section at the last launch
        std::string checkpoint_base;         // ... and the base it was taken at
        // What the player did last frame, to report changes as events.
        bool was_docked = false;
        std::string last_room, last_system, last_base;
        bool seen = false;
        float launch_done = 0;  // seconds until LaunchComplete after an undock
        std::optional<std::pair<std::string, float>> jump_in;  // JumpInComplete due: system, seconds left
        int playing_rtc = -1;   // the cutscene playing now (index in rtcs)
        float next_in = -1;     // after success: seconds until the next story mission
        std::set<std::string> maneuver_off;  // EnableManeuver = name, false: maneuvers switched off (lower case)
        bool maneuvers_locked = false;       // LockManeuvers = true: until switched off, or the player docks
        // A message box the mission put up (title and text ids, its buttons), until closed.
        struct Popup { std::uint32_t title = 0, text = 0; std::vector<std::string> buttons; };
        std::optional<Popup> popup;
    };
    // Handled by the main loop: the next story mission to start, and a base (and room)
    // to move the player to, in another system if need be.
    std::string pending_next_mission;
    struct Relocation { std::string base, room, solar; };
    std::optional<Relocation> pending_relocation;
    std::unique_ptr<Mission> mission;
    // PlayerEnemyClamp = min, max: at most `max` enemies attack the player at once; the
    // rest keep their distance. RpopAttClamp = true counts random traffic in. Our reading.
    int enemy_clamp = -1;
    bool rpop_clamp = false;
    // CallThorn = scene.thn, object: a cutscene in space. Its camera takes over until it
    // ends (Enter skips). The scene's "main object" marker is pinned to the object, so
    // what is attached to it follows; without one the scene is in system coordinates.
    // Ships the scene places itself are drawn while it plays; one riding on the main object
    // stands in for that object, which is already there.
    struct SpaceScene {
        std::unique_ptr<ThnScript> script;
        std::unique_ptr<game::ThnPlayer> player;
        float time = 0;
        std::string anchor, marker;
        struct Prop { std::string entity; Renderer::ModelHandle mesh; const ShipArchetype* arch = nullptr; };
        std::vector<Prop> props;
    };
    std::optional<SpaceScene> space_scene;
    std::string pending_save;  // Save = name, title ids: an autosave (handled by the main loop)
    static constexpr float kNextMissionDelay = 6.f;  // the result stays on screen this long
    // Random traffic from the system's population zones.
    struct Traffic {
        bool loaded = false;
        std::vector<NpcShipArch> archs;
        FactionShips factions;
        ShipClasses classes;
        std::unordered_map<std::string, std::optional<EncounterDef>> encounters;  // lower-case name
        std::optional<game::Population> pop;
        std::string system;
        int serial = 0;
    };
    Traffic traffic;
    bool traffic_on = true;  // --no-traffic turns it off
    bool characters_on = true;  // --no-characters turns them off
    // Objects a mission puts into space ([MsnSolar] via SpawnSolar).
    std::unordered_map<int, std::string> last_hit_by;  // body id -> mission name of the last shooter
    std::string killer(int id) const {
        auto it = last_hit_by.find(id);
        return it == last_hit_by.end() ? std::string() : it->second;
    }
    struct MissionSolar {
        std::string nickname, name;
        Renderer::ModelHandle mesh;
        const SolarArchetype* arch = nullptr;
        DVec3 pos;
        Quat orient;
        SystemObject obj;  // to target and dock at it like a station (its base, if any)
        std::string system;  // empty: wherever the player is
        // Destructible ones (weapon platforms): a hull to shoot at, guns of their own.
        bool destructible = false;
        game::Combatant body;
        std::vector<game::Gun> guns;
        std::string faction;
        std::vector<std::string> names;  // nickname and labels (for SetVibe)
        float burst = 0;
        std::optional<float> vibe;  // SetVibe toward the player, over its faction's standing
        bool alive() const { return !destructible || body.alive(); }
    };
    bool solar_here(const MissionSolar& m) const {
        return m.system.empty() || !rend || iequals(m.system, rend->system().nickname);
    }
    std::vector<MissionSolar> msn_solars;
    // Loot floating in space (mission SpawnLoot): the tractor beam takes it in (Shift+B the
    // target, B all in range).
    struct Loot {
        std::string nickname, archetype, name;
        DVec3 pos, vel;
        Renderer::ModelHandle mesh;
        bool pulled = false;
    };
    std::vector<Loot> loots;
    static constexpr double kLootPullSpeed = 120;  // m/s toward the ship (our estimate)
    float tractor_range() const {
        float r = 0;
        if (db)
            if (auto* lo = db->loadout(player.loadout)) r = db->tractor_range_of(*lo);
        return r > 0 ? r : 1500.f;  // every ship in the data carries one; 1500 m is the first's
    }
    // Shift+B: the targeted loot; B: all loot in range.
    void tractor(bool all) {
        double range = tractor_range();
        for (auto& l : loots) {
            bool chosen = all || (target >= 0 && target < static_cast<int>(contacts.size()) && contacts[target].name == l.nickname);
            if (chosen && (l.pos - ship.pos).length() <= range) l.pulled = true;
        }
    }
    void update_loot(double dt) {
        for (auto& l : loots) {
            if (l.pulled) {
                DVec3 to = ship.pos - l.pos;
                double d = to.length();
                l.vel = ship.vel + (d > 1e-6 ? to * (kLootPullSpeed / d) : DVec3{});
            }
            l.pos = l.pos + l.vel * dt;
        }
        std::erase_if(loots, [&](const Loot& l) {
            if (!l.pulled || (l.pos - ship.pos).length() > 30) return false;
            notice = l.name + " taken aboard";
            notice_time = 3.f;
            if (mission && mission->runner) mission->runner->event({game::MissionEvent::Type::LootAcquired, l.nickname, "Player", ""});
            return true;
        });
    }
    void spawn_loot(const std::string& name) {
        if (!mission) return;
        const MsnLootDef* d = mission->script.loot(name);
        if (!d) return;
        Loot l;
        l.nickname = d->nickname;
        l.archetype = d->archetype;
        l.name = strings && d->string_id ? strings->name(static_cast<std::uint32_t>(d->string_id), d->nickname) : d->nickname;
        l.pos = DVec3{d->position[0], d->position[1], d->position[2]};
        if (!d->rel_obj.empty()) {
            std::optional<DVec3> at = where(d->rel_obj);
            for (auto& n : npcs)  // a ship that has just blown up still marks the spot
                if (!at && iequals(n.mission_name, d->rel_obj)) at = n.ship.pos;
            if (at) l.pos = *at + DVec3{d->offset[0], d->offset[1], d->offset[2]};
        }
        l.vel = DVec3{d->velocity[0], d->velocity[1], d->velocity[2]};
        if (db && rend)
            if (auto* look = db->loot_look(d->archetype)) try {
                    l.mesh = rend->load_model(look->model, look->material_libraries);
                } catch (const std::exception& e) {
                    SDL_Log("loot %s: %s", look->model.c_str(), e.what());
                }
        loots.push_back(std::move(l));
    }
    bool solar_hostile(const MissionSolar& ms) const {
        if (ms.vibe) return attitude_of(*ms.vibe) == Attitude::Hostile;
        return !ms.faction.empty() && attitude_of(player.rep_with(ms.faction)) == Attitude::Hostile;
    }
    // A system object, or a solar the mission has put into space.
    const SystemObject* object_named(const StarSystem& sys, std::string_view n) const {
        if (auto* o = game::find_object(sys, n)) return o;
        for (auto& m : msn_solars)
            if (solar_here(m) && iequals(m.obj.nickname, n)) return &m.obj;
        return nullptr;
    }
    const ShipDatabase* db = nullptr;
    // (vfs is set with the economy, below)
    Renderer* rend = nullptr;
    std::vector<Explosion> explosions;
    struct Flash { DVec3 pos; float age = 0; bool shield = false; };
    std::vector<Flash> flashes;
    bool firing = false;
    Vec3 aim_dir{0, 0, -1};

    // Navigation: autopilot approach, trade lanes, docking and jumps.
    enum class Nav { Free, Approach, Lane, Docked, Formation };
    int formation_leader = -1;  // Nav::Formation: body id of the ship the player flies beside
    Vec3 formation_slot{40, 0, 60};  // where beside the leader (a mission's Follow names its own)
    bool formation_ordered = false;  // the mission put the player there (GiveObjList = Player, Follow)
    int lane_rejoin = -1;       // riding a lane with the formation: the leader to fly beside again after it
    Nav nav = Nav::Free;
    std::string nav_target;            // object nickname
    std::optional<game::LaneTrip> lane;
    std::string pending_jump_system, pending_jump_object;  // handled by the main loop
    const Universe* universe = nullptr;

    // Player, economy and text
    const Economy* econ = nullptr;
    const GameStrings* strings = nullptr;
    const Factions* factions = nullptr;
    game::PlayerState player;
    RoomView room;
    CharacterData chars;
    game::Mixer* mixer = nullptr;  // sound output (music, voices, effects)
    const EngineArchetype* engine = nullptr;  // the player's engine (its sounds)
    // Music: the system's space track, looping, switched when the system changes.
    struct Music {
        bool loaded = false;
        SoundDb db;
        std::string system;
        SystemMusic tracks;
        std::map<std::string, std::shared_ptr<Sound>> decoded;  // tracks and ambience of this system, by nickname
        std::string playing;                                     // nickname of the track now on
        game::Mixer::Handle handle = 0;
        // Sounds of the cutscene now playing; loops end with the scene (or after their duration).
        struct SceneSound { game::Mixer::Handle handle; float left; bool loop; };
        std::vector<SceneSound> scene_sounds;
        const ThnScript* scene = nullptr;
        std::string ambient;                 // nickname of the room ambience now looping
        game::Mixer::Handle ambient_handle = 0;
        game::MusicMood mood = game::MusicMood::Space;
        game::MissionMusic mission;  // PlayMusic from the running mission
        float since_combat = 1e9f;
    } music;
    const Vfs* vfs = nullptr;
    const PetalDb* petal = nullptr;
    const ShipDatabase* shipdb = nullptr;
    const PilotDb* pilots = nullptr;
    const EffectDb* fxdb = nullptr;

    // Effects from the original data: engine flames, muzzle flashes, impacts.
    std::vector<AttachedFx> engine_fx, trail_fx;
    DamageFx damage;
    int shield_hits = 0;  // shield hit effects played (reported by screenshot runs)
    // Shield bubbles flashing after a hit: which ship (combatant id), where (direction in
    // the ship's frame) and how long ago.
    struct ShieldFlash { int id; Vec3 local; float age; };
    std::vector<ShieldFlash> shield_flashes;
    static constexpr float kShieldFlashTime = 0.35f;
    struct LooseFx {
        DVec3 pos, vel;
        Quat orient;
        game::EffectInstance fx;
        float age = 0;
    };
    std::vector<LooseFx> loose_fx;
    // Wreckage: a dead ship breaks into its model parts, which tumble away trailing their
    // debris type's smoke and end in its small explosion ([explosion] debris_type, [Debris]).
    struct Wreck {
        Renderer::ModelHandle mesh;
        int part = 0;
        const std::vector<float>* lod_ranges = nullptr;
        DVec3 pos, vel;
        Quat orient;
        Vec3 spin_axis{0, 1, 0};
        float spin = 0, age = 0, life = 2;
        std::optional<game::EffectInstance> trail;
        std::string end_fx;
    };
    std::vector<Wreck> wrecks;
    float rnd() { return static_cast<float>((fx_seed++ * 2654435761u >> 8) & 0xffff) / 65535.f; }

    void break_up(const NpcShip& d) {
        const ExplosionArch* ex = fxdb && d.arch ? fxdb->explosion(d.arch->explosion_arch) : nullptr;
        int parts = static_cast<int>(d.part_offsets.size());
        // A single-part model stays whole: the explosion hides it.
        if (!ex || ex->debris_types.empty() || parts < 2) return;
        float total = 0;
        for (auto& [n, w] : ex->debris_types) total += w;
        // debris_impulse is a push on the whole ship: its speed is the push over the ship's mass.
        float impulse = ex->debris_impulse > 0 ? std::clamp(ex->debris_impulse / std::max(1.f, d.arch->mass), 5.f, 80.f) : 20.f;
        for (int i = 0; i < parts && wrecks.size() < 200; ++i) {
            Wreck w;
            w.mesh = d.mesh;
            w.part = i;
            w.lod_ranges = &d.arch->lod_ranges;
            Vec3 off = d.ship.orient.rotate(d.part_offsets[i]);
            w.pos = d.ship.pos + game::to_d(off);
            float len = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z);
            Vec3 dir = len > 0.1f ? Vec3{off.x / len, off.y / len, off.z / len}
                                  : render::normalize(Vec3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f});
            float speed = impulse * (0.5f + rnd());
            w.vel = d.ship.vel + game::to_d(Vec3{dir.x * speed, dir.y * speed, dir.z * speed});
            w.orient = d.ship.orient;
            w.spin_axis = render::normalize(Vec3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f + 0.01f});
            w.spin = 0.5f + rnd() * 2.f;
            float pick = rnd() * total;
            const DebrisType* type = nullptr;
            for (auto& [n, wt] : ex->debris_types) {
                type = fxdb->debris(n);
                if ((pick -= wt) <= 0) break;
            }
            if (type) {
                w.life = type->lifetime_min + rnd() * std::max(0.f, type->lifetime_max - type->lifetime_min);
                if (ResolvedEffect fx = fxdb->resolve(type->trail)) {
                    for (auto& t : fx.vis->textures) pending_textures.push_back(t);
                    w.trail.emplace(fx, fx_seed++);
                }
                w.end_fx = type->explosion;
            }
            wrecks.push_back(std::move(w));
        }
    }
    std::vector<std::string> pending_textures;  // effect texture libraries the renderer still needs
    std::uint32_t fx_seed = 1;
    std::vector<game::Sprite> sprite_buf;

    // Starts a one-off effect (flash, impact) at a point.
    void spawn_fx(const std::string& name, DVec3 pos, DVec3 vel, const Quat& orient) {
        if (!fxdb || name.empty()) return;
        ResolvedEffect fx = fxdb->resolve(name);
        if (!fx) return;
        for (auto& t : fx.vis->textures) pending_textures.push_back(t);
        if (loose_fx.size() > 400) return;  // keep heavy fights bounded
        loose_fx.push_back({pos, vel, orient, game::EffectInstance(fx, fx_seed++)});
    }

    // Fires the guns and starts their muzzle flashes.
    void fire_guns(std::vector<game::Gun>& g, int owner, const game::ShipState& s, Vec3 aim) {
        std::size_t before = world.projectiles().size();
        world.fire(g, owner, s.pos, s.orient, s.vel, aim);
        auto& ps = world.projectiles();
        const MunitionArchetype* sounded[4] = {};  // one shot sound per munition kind and volley
        int n_sounded = 0;
        for (std::size_t i = before; i < ps.size(); ++i) {
            if (ps[i].gun) spawn_fx(ps[i].gun->flash_effect, ps[i].pos, s.vel, Quat::look(aim));
            const MunitionArchetype* m = ps[i].munition;
            if (!m || m->fire_sound.empty() || std::find(sounded, sounded + n_sounded, m) != sounded + n_sounded) continue;
            if (n_sounded < 4) sounded[n_sounded++] = m;
            play_at(m->fire_sound, s.pos);
        }
    }

    void update_damage(DamageFx& d, const ShipArchetype* arch, const game::Combatant& b, const game::ShipState& s, double dt) {
        if (arch && fxdb) {
            d.lit.resize(arch->fuses.size(), false);
            for (std::size_t i = 0; i < arch->fuses.size(); ++i) {
                const auto& ref = arch->fuses[i];
                if (d.lit[i] || !b.alive() || b.hull > ref.hit_pts) continue;
                d.lit[i] = true;
                light_fuse(d, ref.name, false);
            }
        }
        for (auto& e : d.fx) e.fx.update(dt, s.pos + game::to_d(s.orient.rotate(e.offset)), s.orient, s.vel, 0, b.alive());
    }

    // Starts a fuse's effects at its hardpoints (damage fuses, or a mission's LightFuse).
    void light_fuse(DamageFx& d, const std::string& name, bool include_death) {
        if (!fxdb) return;
        const Fuse* fu = fxdb->fuse(name);
        if (!fu || (fu->death_fuse && !include_death)) return;
        for (auto& st : fu->starts) {
            ResolvedEffect fx = fxdb->resolve(st.effect);
            if (!fx) continue;
            for (auto& t : fx.vis->textures) pending_textures.push_back(t);
            std::vector<const Hardpoint*> cands;
            for (auto& hp : st.hardpoints)
                for (auto& h : d.hardpoints)
                    if (iequals(h.name, hp)) cands.push_back(&h);
            Vec3 at{};
            if (!cands.empty()) at = cands[(fx_seed++ * 2654435761u >> 8) % cands.size()]->position;
            d.fx.push_back({at, game::EffectInstance(fx, fx_seed++)});
        }
    }

    // The cruise trail runs while cruise charges (spark = charge so far) and while cruising.
    static void update_trail_fx(std::vector<AttachedFx>& fx, const game::ShipState& s, const game::FlightParams& p,
                                double dt, bool alive) {
        float charge = p.cruise_charge_time > 0 ? std::clamp(s.cruise_charge / p.cruise_charge_time, 0.f, 1.f) : 0.f;
        float spark = s.cruising ? 1.f : charge;
        bool on = alive && (s.cruising || s.cruise_charge > 0);
        for (auto& e : fx) e.fx.update(dt, s.pos + game::to_d(s.orient.rotate(e.offset)), s.orient, s.vel, spark, on);
    }

    static void update_engine_fx(std::vector<AttachedFx>& fx, const game::ShipState& s, const game::FlightInput& in,
                                 double dt, bool alive) {
        float spark = s.cruising ? 1.f : std::clamp(in.throttle, 0.f, 1.f);
        for (auto& e : fx) e.fx.update(dt, s.pos + game::to_d(s.orient.rotate(e.offset)), s.orient, s.vel, spark, alive);
    }

    void update_effects(double dt) {
        update_engine_fx(engine_fx, ship, input, dt, body.alive());
        for (auto& n : npcs) update_engine_fx(n.engine_fx, n.ship, n.input, dt, n.body.alive());
        update_trail_fx(trail_fx, ship, model.params(), dt, body.alive());
        for (auto& n : npcs) update_trail_fx(n.trail_fx, n.ship, n.model.params(), dt, n.body.alive());
        update_damage(damage, arch, body, ship, dt);
        for (auto& n : npcs) update_damage(n.damage, n.arch, n.body, n.ship, dt);
        for (auto& f : loose_fx) {
            f.age += static_cast<float>(dt);
            f.pos = f.pos + f.vel * dt;
            f.fx.update(dt, f.pos, f.orient, f.vel, 0, true);
        }
        std::erase_if(loose_fx, [](const LooseFx& f) { return f.fx.finished() || f.age > 8.f; });
        for (auto& w : wrecks) {
            w.age += static_cast<float>(dt);
            w.pos = w.pos + w.vel * dt;
            w.orient = (Quat::axis_angle(w.spin_axis, w.spin * static_cast<float>(dt)) * w.orient).normalized();
            if (w.trail) w.trail->update(dt, w.pos, w.orient, w.vel, 0, w.age < w.life);
            if (w.age >= w.life && !w.end_fx.empty()) {
                spawn_fx(w.end_fx, w.pos, w.vel, w.orient);
                w.end_fx.clear();
            }
        }
        // A part is gone at its end explosion; its smoke trail is left to fade out.
        std::erase_if(wrecks, [](const Wreck& w) { return w.age >= w.life && (!w.trail || w.trail->finished() || w.age > w.life + 6); });
    }

    void draw_effects(Renderer& r) {
        for (auto& t : pending_textures) r.add_effect_textures(t);
        pending_textures.clear();
        sprite_buf.clear();
        for (auto& e : engine_fx) e.fx.sprites(sprite_buf);
        for (auto& n : npcs)
            for (auto& e : n.engine_fx) e.fx.sprites(sprite_buf);
        for (auto& e : damage.fx) e.fx.sprites(sprite_buf);
        for (auto& e : trail_fx) e.fx.sprites(sprite_buf);
        for (auto& n : npcs)
            for (auto& e : n.trail_fx) e.fx.sprites(sprite_buf);
        for (auto& n : npcs)
            for (auto& e : n.damage.fx) e.fx.sprites(sprite_buf);
        for (auto& f : loose_fx) f.fx.sprites(sprite_buf);
        for (auto& w : wrecks)
            if (w.trail) w.trail->sprites(sprite_buf);
        for (auto& s : sprite_buf)
            if (s.texture) {
                if (s.flat) r.draw_flat_sprite(s.pos, s.size, s.axis_u, s.axis_v, s.color, s.alpha, *s.texture, s.additive, s.frame);
                else r.draw_sprite(s.pos, s.size, s.rotation, s.color, s.alpha, *s.texture, s.additive, s.frame);
            }
    }

    // A bolt drawn the way its munition's beam entry describes: a bright head and a
    // fading tail along its flight path.
    bool draw_beam(Renderer& r, const game::Projectile& p) {
        if (!fxdb || !p.munition) return false;
        const BeamSpear* b = fxdb->beam(p.munition->const_effect);
        if (!b || b->head_texture.empty()) return false;
        double speed = p.vel.length();
        if (speed <= 0) return false;
        DVec3 back = p.vel * (-1.0 / speed);
        // Widths in the data are full widths; the sprites take half-widths. The original shows
        // a bright round head and a thin tail with a white-hot core inside the outer colour.
        Color3 head{b->core_color.r * b->head_brightness, b->core_color.g * b->head_brightness, b->core_color.b * b->head_brightness};
        r.draw_sprite(p.pos, b->head_width * 0.5f, 0, head, 1, b->head_texture, true);
        r.draw_sprite(p.pos, b->head_width * 1.2f, 0, b->outer_color, 0.7f, b->head_texture, true);
        const std::string& tex = b->trail_texture.empty() ? b->head_texture : b->trail_texture;
        DVec3 end = p.pos + back * b->tail_length;
        float w = b->core_width * 0.5f;
        r.draw_streak(p.pos, end, w, w * 0.3f, b->outer_color, b->trail_brightness, b->tail_color, 0.f, tex, true);
        r.draw_streak(p.pos, p.pos + back * (b->tail_length * 0.6), w * 0.35f, w * 0.1f, b->core_color,
                      b->trail_brightness, b->outer_color, 0.f, tex, true);
        return true;
    }
    // The room that goes with the open dealer tab (the base's own room names).
    std::string room_for_tab() const {
        switch (trade_tab) {
            case Tab::Commodities: return "Trader";
            case Tab::Equipment: return "Equipment";
            case Tab::Ships: return "ShipDealer";
            case Tab::Bar: return "Bar";
        }
        return {};
    }
    std::string notice;  // short message on the status line (e.g. docking refused)
    float notice_time = 0;
    int trade_sel = 0;
    std::string trade_msg;
    std::string docked_label;

    bool docked() const { return nav == Nav::Docked; }

    std::string label_of(const SystemObject& o) const {
        return strings ? strings->name(static_cast<std::uint32_t>(o.ids_name), o.nickname) : o.nickname;
    }
    std::string base_label(const std::string& base) const {
        const BaseInfo* b = econ ? econ->base(base) : nullptr;
        return b && strings ? strings->name(b->ids_name, base) : base;
    }

    void on_docked(const SystemObject& o) {
        // A lock on the maneuvers (LockManeuvers, set as the player asks to dock) ends with
        // the docking (our reading: M09 never switches the one before its base off).
        if (mission && mission->maneuvers_locked) {
            mission->maneuvers_locked = false;
            for (const char* k : {"dock", "formation"}) mission->maneuver_off.erase(k);
        }
        nav = Nav::Docked;
        nav_target = o.nickname;
        ship.vel = {};
        input.cruise = false;
        player.base = !o.base.empty() ? o.base : o.dock_with;
        player.base_faction = o.reputation;
        docked_label = player.base.empty() ? label_of(o) : base_label(player.base);
        trade_tab = Tab::Commodities;
        at_dealer = false;
        base_room.clear();
        trade_sel = 0;
        trade_msg.clear();
    }

    // Base screen tabs: commodity trader, equipment dealer, ship dealer.
    enum class Tab { Commodities, Equipment, Ships, Bar };
    Tab trade_tab = Tab::Commodities;
    // Landing puts the player in the base's start room (cityscape, deck, ...); a dealer
    // tab moves them to that dealer's room. A mission may name another room to stand in.
    bool at_dealer = false;
    std::string base_room;  // empty: the base's start_room
    bool refit_needed = false;  // ship or guns changed: the main loop rebuilds them
    // A ship and loadout a mission gives the player (SetShipAndLoadout), fitted by the main loop.
    std::optional<std::pair<std::string, std::string>> pending_ship;

    std::string good_name(std::string_view good) const {
        return strings && econ ? strings->name(econ->name_id(good), good) : std::string(good);
    }
    std::string money(std::int64_t v) const { return game::format_money(v); }
    // "HpWeapon03" -> "WEAPON 3", "HpCM01" -> "CM 1".
    static std::string hardpoint_label(const std::string& hp) {
        std::string s = hp.size() > 2 && iequals(hp.substr(0, 2), "hp") ? hp.substr(2) : hp;
        std::size_t d = s.find_first_of("0123456789");
        if (d == std::string::npos) return s;
        std::size_t nz = s.find_first_not_of('0', d);
        return s.substr(0, d) + " " + (nz == std::string::npos ? "0" : s.substr(nz));
    }
    std::int64_t price_here(std::string_view good) const {
        return static_cast<std::int64_t>(std::lround(econ->price(player.base, good)));
    }

    // One line on the base screen and what Right (buy) / Left (sell) do with it.
    struct TradeRow {
        enum Kind { Heading, Commodity, BuyEquipment, MountedEquipment, Ship } kind = Heading;
        std::string good;
        std::size_t index = 0;  // MountedEquipment: index into player.equipment
        game::BaseScreenRow row;
    };

    std::vector<TradeRow> trade_rows() const {
        std::vector<TradeRow> out;
        if (!econ || player.base.empty() || !at_dealer) return out;
        auto heading = [&](std::string t) {
            TradeRow r;
            r.row.name = std::move(t);
            r.row.heading = true;
            out.push_back(std::move(r));
        };
        if (trade_tab == Tab::Commodities) {
            // The market's commodities, plus anything in the hold the base will buy.
            for (auto& m : econ->market(player.base)) {
                const Good* g = econ->good(m.good);
                if (!g || g->category != GoodCategory::Commodity) continue;
                int owned = player.units(m.good);
                bool sold = game::offered(m, player);
                if (!sold && !owned) continue;
                TradeRow r;
                r.kind = TradeRow::Commodity;
                r.good = to_lower(m.good);
                r.row.name = good_name(m.good);
                r.row.price = money(price_here(m.good));
                r.row.col3 = owned ? std::to_string(owned) : "-";
                r.row.col4 = sold ? std::to_string(game::max_buy(*econ, player, m.good)) : "SELL ONLY";
                out.push_back(std::move(r));
            }
        } else if (trade_tab == Tab::Equipment) {
            for (auto& m : econ->market(player.base)) {
                const Good* g = econ->good(m.good);
                if (!g || g->category != GoodCategory::Equipment || !game::offered(m, player)) continue;
                std::string item = g->equipment.empty() ? g->nickname : g->equipment;
                if (econ->hardpoints_for(player.ship, item).empty()) continue;  // does not fit this ship
                TradeRow r;
                r.kind = TradeRow::BuyEquipment;
                r.good = to_lower(m.good);
                r.row.name = good_name(m.good);
                r.row.price = money(price_here(m.good));
                std::string hp = game::free_hardpoint(*econ, player, item);
                r.row.col3 = hp.empty() ? "-" : hardpoint_label(hp);
                r.row.col4 = hp.empty() ? "NO ROOM" : "BUY";
                r.row.dim = hp.empty();
                out.push_back(std::move(r));
            }
            heading("ON YOUR SHIP");
            for (std::size_t i = 0; i < player.equipment.size(); ++i) {
                auto& e = player.equipment[i];
                const EquipmentItem* it = econ->equipment(e.item);
                if (e.hardpoint.empty() || !it || it->hp_class.empty() || !econ->good(e.item)) continue;
                TradeRow r;
                r.kind = TradeRow::MountedEquipment;
                r.good = to_lower(e.item);
                r.index = i;
                r.row.name = good_name(e.item);
                r.row.price = money(price_here(e.item));
                r.row.col3 = hardpoint_label(e.hardpoint);
                r.row.col4 = "SELL";
                out.push_back(std::move(r));
            }
        } else {
            std::int64_t trade_in = game::trade_in_value(*econ, player);
            heading("YOUR SHIP: " + (strings ? strings->name(econ->ship_name_id(player.ship), player.ship) : player.ship) +
                    "   TRADE-IN " + money(trade_in));
            for (auto& m : econ->market(player.base)) {
                const Good* g = econ->good(m.good);
                if (!g || g->category != GoodCategory::Ship || !game::offered(m, player)) continue;
                const Good* hull = econ->good(g->hull);
                const ShipInfo* info = hull ? econ->ship(hull->ship) : nullptr;
                if (!info) continue;
                TradeRow r;
                r.kind = TradeRow::Ship;
                r.good = to_lower(m.good);
                r.row.name = strings ? strings->name(info->ids_name, info->nickname) : info->nickname;
                std::int64_t price = game::ship_price(*econ, player, m.good);
                r.row.price = money(price);
                r.row.col3 = std::to_string(static_cast<int>(info->hold_size));
                std::int64_t net = price - trade_in;
                r.row.col4 = net >= 0 ? "PAY " + money(net) : "GET " + money(-net);
                r.row.dim = price - trade_in > player.credits;
                out.push_back(std::move(r));
            }
        }
        return out;
    }

    // Ship dealer: the ships to put on the pads, the selected one first, then the rest
    // of the offer in market order. Empty on the other dealer tabs.
    std::vector<std::string> dealer_ships() const {
        std::vector<std::string> out;
        if (trade_tab != Tab::Ships || !econ) return out;
        auto rows = trade_rows();
        auto ship_of = [&](const TradeRow& r) -> std::string {
            const Good* g = econ->good(r.good);
            const Good* hull = g ? econ->good(g->hull) : nullptr;
            return hull ? to_lower(hull->ship) : std::string();
        };
        if (trade_sel >= 0 && trade_sel < static_cast<int>(rows.size()) && rows[trade_sel].kind == TradeRow::Ship)
            out.push_back(ship_of(rows[trade_sel]));
        for (int i = 0; i < static_cast<int>(rows.size()); ++i)
            if (i != trade_sel && rows[i].kind == TradeRow::Ship) out.push_back(ship_of(rows[i]));
        return out;
    }

    void select_row(int step) {
        auto rows = trade_rows();
        int n = static_cast<int>(rows.size());
        if (!n) return;
        int i = std::clamp(trade_sel, 0, n - 1);
        for (int k = 0; k < n; ++k) {
            i = (i + step + n) % n;
            if (!rows[i].row.heading) break;
        }
        trade_sel = i;
    }

    void set_tab(Tab t) {
        trade_tab = t;
        at_dealer = true;
        trade_sel = -1;
        select_row(1);
        trade_msg.clear();
    }

    // dir > 0 buys, dir < 0 sells; `all` trades as many units as possible (commodities).
    void trade(int dir, bool all) {
        auto rows = trade_rows();
        if (rows.empty()) return;
        trade_sel = std::clamp(trade_sel, 0, static_cast<int>(rows.size()) - 1);
        auto& r = rows[trade_sel];
        game::TradeResult res = game::TradeResult::NotSold;
        std::string done;
        switch (r.kind) {
            case TradeRow::Heading: return;
            case TradeRow::Commodity: {
                int n = 1;
                if (all) n = dir > 0 ? game::max_buy(*econ, player, r.good) : player.units(r.good);
                if (n <= 0) n = 1;  // reports why nothing can be traded
                res = dir > 0 ? game::buy(*econ, player, r.good, n) : game::sell(*econ, player, r.good, n);
                done = std::string(dir > 0 ? "BOUGHT " : "SOLD ") + std::to_string(n) + " " + r.row.name;
                break;
            }
            case TradeRow::BuyEquipment:
                if (dir < 0) return;
                res = game::buy_equipment(*econ, player, r.good);
                done = "MOUNTED " + r.row.name;
                break;
            case TradeRow::MountedEquipment:
                if (dir > 0) return;
                res = game::sell_equipment(*econ, player, r.index);
                done = "SOLD " + r.row.name;
                break;
            case TradeRow::Ship:
                if (dir < 0) return;
                res = game::buy_ship(*econ, player, r.good);
                done = "NEW SHIP: " + r.row.name;
                break;
        }
        bool ok = res == game::TradeResult::Ok;
        trade_msg = ok ? done : game::trade_message(res);
        if (ok && r.kind != TradeRow::Commodity) refit_needed = true;
        if (ok) select_row(0);
    }

    game::BaseScreen base_screen(const StarSystem& sys) const {
        game::BaseScreen b;
        b.title = docked_label;
        b.system = sys.nickname;
        b.credits = player.credits;
        b.hold_used = econ ? game::cargo_used(*econ, player) : 0;
        b.hold_size = player.hold_size;
        b.tabs = {"COMMODITIES", "EQUIPMENT", "SHIPS", "BAR"};
        b.tab = at_dealer ? static_cast<int>(trade_tab) : -1;
        static const char* cols[5][4] = {{"COMMODITY", "PRICE", "IN HOLD", "CAN BUY"},
                                         {"EQUIPMENT", "PRICE", "HARDPOINT", ""},
                                         {"SHIP", "PRICE", "CARGO", "WITH TRADE-IN"},
                                         {"", "", "", ""},
                                         {"", "", "", ""}};
        for (int i = 0; i < 4; ++i) b.columns[i] = cols[b.tab < 0 ? 4 : b.tab][i];
        for (auto& r : trade_rows()) b.rows.push_back(r.row);
        b.selected = std::clamp(trade_sel, 0, std::max(0, static_cast<int>(b.rows.size()) - 1));
        b.message = trade_msg;
        b.help = !at_dealer || trade_tab == Tab::Bar ? "1-3 DEALER   4 BAR   F3 LAUNCH   F5 SAVE"
               : trade_tab == Tab::Commodities ? "0 BASE   1-3 DEALER   UP/DOWN SELECT   RIGHT BUY   LEFT SELL   SHIFT = ALL   F3 LAUNCH"
                                               : "0 BASE   1-3 DEALER   UP/DOWN SELECT   RIGHT BUY   LEFT SELL   F3 LAUNCH   F5 SAVE";
        return b;
    }

    // Puts the ship docked at a base of this system (new games and loaded saves).
    SystemObject bare_base;  // stands in for a base with no object in space
    bool dock_at_base(const StarSystem& sys, const std::string& base) {
        // Planets are left through their dock ring (the planet itself names the base too);
        // stations through themselves.
        const SystemObject* best = nullptr;
        for (auto& o : sys.objects)
            if (iequals(o.dock_with, base) && game::dock_kind(o.archetype) == game::DockKind::Ring) { best = &o; break; }
        if (!best)
            for (auto& o : sys.objects)
                if (iequals(o.base, base)) { best = &o; break; }
        if (!best)
            for (auto& o : sys.objects)
                if (iequals(o.dock_with, base)) { best = &o; break; }
        if (!best)
            for (auto& m : msn_solars)
                if (solar_here(m) && iequals(m.obj.base, base)) { best = &m.obj; break; }
        // A base with nothing in space to dock with (M13 ends by landing the player on one in
        // St03b): put them there all the same, where they are.
        if (!best && econ && econ->base(base) && iequals(econ->base(base)->system, sys.nickname)) {
            bare_base = {};
            bare_base.nickname = std::string(base);
            bare_base.base = std::string(base);
            bare_base.pos = {static_cast<float>(ship.pos.x), static_cast<float>(ship.pos.y), static_cast<float>(ship.pos.z)};
            on_docked(bare_base);
            return true;
        }
        if (!best) return false;
        auto sp = game::launch_point(*best, approach_distance(*best) + 100.f);
        ship.pos = sp.pos;
        ship.orient = sp.orient;
        cam_orient = sp.orient;
        on_docked(*best);
        return true;
    }

    float approach_distance(const SystemObject& o) const {
        if (o.is_tradelane()) return 120.f;
        if (o.is_jump()) return 250.f;
        const SolarArchetype* a = universe ? universe->solar(o.archetype) : nullptr;
        return (a && a->solar_radius > 0 ? a->solar_radius : 200.f) + 250.f;
    }

    // F3 on the selected target: lanes, gates and bases. Pressing it again cancels.
    // A base's radio: its own voice, or that of its dock ring (planets answer through it).
    static std::string radio_voice(const StarSystem& sys, const SystemObject& o) {
        if (!o.voice.empty()) return o.voice;
        std::string base = o.base.empty() ? o.dock_with : o.base;
        for (auto& x : sys.objects)
            if (!x.voice.empty() && !base.empty() && (iequals(x.base, base) || iequals(x.dock_with, base))) return x.voice;
        return {};
    }
    std::vector<std::string> marked;  // MarkObj: mission ships, labels or objects marked on the HUD
    bool is_marked(const std::string& a, const std::string& b = {}) const {
        return std::any_of(marked.begin(), marked.end(), [&](const std::string& m) { return iequals(m, a) || (!b.empty() && iequals(m, b)); });
    }
    // Mission limits on docking and trade lanes (PlayerCanDock, PlayerCanTradelane, LockDock).
    struct DockRules {
        bool can_dock = true, can_lane = true;
        std::vector<std::string> dock_except, lane_except;  // allowed anyway (object or base nicknames)
        std::vector<std::string> locked;                    // objects the player may not dock at
    } dock_rules;
    static bool listed(const std::vector<std::string>& l, const SystemObject& o) {
        std::string base = o.base.empty() ? o.dock_with : o.base;
        return std::any_of(l.begin(), l.end(), [&](const std::string& x) { return iequals(x, o.nickname) || (!base.empty() && iequals(x, base)); });
    }
    bool may_use(const SystemObject& o) const {
        if (o.is_tradelane()) return dock_rules.can_lane || listed(dock_rules.lane_except, o);
        if (listed(dock_rules.locked, o)) return false;
        return dock_rules.can_dock || listed(dock_rules.dock_except, o);
    }
    void dock_request(const StarSystem& sys) {
        if (nav == Nav::Docked) {  // launch
            if (auto* o = object_named(sys, nav_target)) {
                radio_call(radio_voice(sys, *o), game::launch_clear_lines(game::dock_kind(o->archetype)));
                float d = approach_distance(*o) + 100.f;
                auto sp = game::launch_point(*o, d);
                ship.pos = sp.pos;
                ship.orient = sp.orient;
                ship.vel = game::to_d(sp.orient.forward()) * 40.0;
                cam_orient = ship.orient;
            }
            nav = Nav::Free;
            player.base.clear();
            trade_msg.clear();
            input.throttle = 0.5f;
            return;
        }
        if (nav != Nav::Free) { nav = Nav::Free; lane.reset(); return; }
        if (target < 0 || target >= static_cast<int>(contacts.size())) return;
        const SystemObject* o = object_named(sys, contacts[target].name);
        if (!o || !(o->is_tradelane() || o->is_jump() || o->dockable())) return;
        // A mission can switch the dock maneuver off (EnableManeuver = Dock, false). Asking to
        // dock is a maneuver missions watch for (PlayerManeuver = Dock, object), allowed or not.
        if (mission && mission->maneuver_off.count("dock")) {
            notice = "NOT AVAILABLE NOW";
            notice_time = 3.f;
            return;
        }
        if (mission && mission->runner) mission->runner->event({game::MissionEvent::Type::PlayerManeuver, "Dock", o->nickname, ""});
        if (!may_use(*o)) {
            notice = o->is_tradelane() ? "TRADE LANE NOT AVAILABLE" : "DOCKING NOT PERMITTED: " + label_of(*o);
            notice_time = 4.f;
            return;
        }
        bool base = o->dockable() && !o->is_tradelane() && !o->is_jump();
        std::string base_nick = o->base.empty() ? o->dock_with : o->base, voice = radio_voice(sys, *o);
        // A mission's SetVibe toward the player (M07: the outcast base takes the player in)
        // goes before the faction's standing.
        std::optional<float> vibe = vibes.between({o->nickname}, {"Player"});
        if (vibe ? attitude_of(*vibe) == Attitude::Hostile
                 : !o->reputation.empty() && attitude_of(player.rep_with(o->reputation)) == Attitude::Hostile) {
            // The mission may answer the request by making the base friendly (M09: the
            // Tekagi base after its shields are down): ask again once it has had its turn.
            if (mission && mission->runner && pending_dock_time <= 0) {
                pending_dock = o->nickname;
                pending_dock_time = 1.f;
                return;
            }
            pending_dock.clear();
            notice = "DOCKING REFUSED: " + label_of(*o) + " IS HOSTILE";
            notice_time = 4.f;
            if (base) radio_call(voice, game::dock_reply_lines(base_nick, false));
            return;
        }
        pending_dock.clear();
        pending_dock_time = 0;
        nav_target = o->nickname;
        nav = Nav::Approach;
        if (base) radio_call(voice, game::dock_reply_lines(base_nick, true));
    }

    std::string nav_status() const {
        if (notice_time > 0) return notice;
        switch (nav) {
            case Nav::Approach: return "AUTOPILOT: " + nav_target;
            case Nav::Lane: return "TRADE LANE";
            case Nav::Formation: return "FORMATION";
            case Nav::Docked: return "DOCKED: " + docked_label + "  (F3 = LAUNCH)";
            default: return {};
        }
    }

    // Autoplay on a base: goes to the rooms the mission waits for (each once per visit), and
    // launches once nothing here is left to do while the mission waits for something in space.
    float autoplay_wait = 0;
    std::string autoplay_base;
    std::set<std::string> autoplay_rooms;
    void autoplay_docked(const StarSystem& sys, float dt) {
        if (!docked() || !mission || !mission->runner) return;
        if (mission->next_in > 0) return;  // won: the next mission begins here (M12 aboard the Osiris)
        if (!iequals(autoplay_base, player.base)) {
            autoplay_base = player.base;
            autoplay_rooms.clear();
        }
        autoplay_rooms.insert(to_lower(mission_room()));
        if (room.scene || !room.pending_scene.empty() || offer_open() || popup_open() || !talk_partners().empty()) {
            autoplay_wait = 3;  // let the room have its say first
            return;
        }
        if ((autoplay_wait -= dt) > 0) return;
        autoplay_wait = 3;
        auto go_to = [&](const std::string& r) {
            if (iequals(r, "Bar")) set_tab(Tab::Bar);
            else if (iequals(r, "Equipment")) set_tab(Tab::Equipment);
            else if (iequals(r, "ShipDealer")) set_tab(Tab::Ships);
            else if (iequals(r, "Trader")) set_tab(Tab::Commodities);
            else {
                leave_dealer();
                base_room = r;
            }
            autoplay_doing = "goes to the " + r;
        };
        // Rooms the mission waits for the player to enter or leave, or has a cutscene
        // queued in: each once per visit.
        std::vector<std::string> wanted;
        for (auto& c : mission->runner->waiting_on("LocEnter"))
            if (iequals(c.arg(1), player.base)) wanted.push_back(c.arg(0));
        for (auto& r : mission->rtcs)
            if (!r.played && !r.def.is_offer() && iequals(r.def.base, player.base)) wanted.push_back(r.def.room);
        std::vector<std::string> leave;
        for (auto& c : mission->runner->waiting_on("LocExit"))
            if (iequals(c.arg(1), player.base)) {
                wanted.push_back(c.arg(0));
                leave.push_back(c.arg(0));
            }
        for (auto& r : wanted)
            if (!r.empty() && !iequals(r, mission_room()) && !autoplay_rooms.count(to_lower(r))) {
                go_to(r);
                return;
            }
        // In a room the mission waits for the player to leave: step back out to the start room,
        // or, in the start room itself (M09 ends on leaving the Cityscape), launch.
        for (auto& r : leave)
            if (iequals(r, mission_room()) && room.rooms) {
                if (!iequals(room.rooms->start_room, r)) {
                    go_to(room.rooms->start_room);
                } else {
                    dock_request(sys);
                    autoplay_doing = "launches";
                }
                return;
            }
        if (!leave.empty()) return;  // the mission is not done with this base yet
        for (const char* k : {"SpaceEnter", "InSpace", "PlayerLaunch", "LaunchComplete", "BaseExit", "SystemEnter"})
            if (mission->runner->waiting_for(k)) {
                dock_request(sys);
                autoplay_doing = "launches";
                return;
            }
    }

    // Formation (F4): fly beside the targeted ship, or leave formation. Missions watch it
    // (PlayerManeuver = formation, ship; leaving reports "inverse") and can switch it off.
    void formation_request() {
        auto report = [&](const std::string& who) {
            if (mission && mission->runner) mission->runner->event({game::MissionEvent::Type::PlayerManeuver, "formation", who, ""});
        };
        if (nav == Nav::Formation) {
            nav = Nav::Free;
            formation_leader = -1;
            formation_ordered = false;
            report("inverse");
            return;
        }
        if (nav != Nav::Free || target < 0 || target >= static_cast<int>(contacts.size())) return;
        const NpcShip* lead = nullptr;
        for (auto& n : npcs)
            if (n.body.alive() && n.name == contacts[target].name) lead = &n;
        if (!lead) return;
        if (mission && mission->maneuver_off.count("formation")) {
            notice = "NOT AVAILABLE NOW";
            notice_time = 3.f;
            return;
        }
        if (lead->hostile) {
            notice = "CANNOT FORM UP WITH A HOSTILE SHIP";
            notice_time = 3.f;
            return;
        }
        report(lead->mission_name.empty() ? lead->name : lead->mission_name);
        nav = Nav::Formation;
        formation_leader = lead->body.id;
        formation_slot = {40, 0, 60};
    }

    // GiveObjList = Player, list: a list's Follow = ship, distance, x, y, z flies the player
    // beside that ship, as formation does, until a BreakFormation or Idle list (or
    // PObjIdle) lets go. The player may still break off by hand.
    void player_orders(const std::vector<MsnCommand>& steps) {
        for (auto& step : steps) {
            if (iequals(step.name, "Follow") && !iequals(step.arg(0), "Player")) {
                for (auto& n : npcs)
                    if (n.body.alive() && iequals(n.mission_name, step.arg(0)) && (nav == Nav::Free || nav == Nav::Formation)) {
                        nav = Nav::Formation;
                        formation_leader = n.body.id;
                        formation_slot = step.args.size() >= 5 ? Vec3{step.num(2), step.num(3), step.num(4)} : Vec3{40, 0, 60};
                        formation_ordered = true;
                    }
                return;
            }
            if (iequals(step.name, "BreakFormation") || iequals(step.name, "Idle")) {
                player_idle();
                return;
            }
        }
    }
    void player_idle() {
        if (nav == Nav::Formation && formation_ordered) {
            nav = Nav::Free;
            formation_leader = -1;
        }
        formation_ordered = false;
    }

    // Returns true while navigation owns the controls.
    // Test runs (--autoplay): plays the player's part in space so a mission can be followed
    // without hands. Fights the nearest hostile ship close by, else flies to the objective.
    std::string autoplay_doing;
    int autoplay_reform = -1;  // the formation leader left for a fight, to rejoin after it
    float autoplay_leader_still = 0;  // seconds the formation leader has not moved
    // A mission solar or big ship whose hit sphere lies on the line from `a` to `b` (but not
    // the one with id `skip`): shots that way would hit it first.
    const game::Combatant* line_blocker(DVec3 a, DVec3 b, int skip) const {
        DVec3 ab = b - a;
        double len = ab.length();
        if (len < 1) return nullptr;
        auto in_way = [&](const game::Combatant& c) {
            if (!c.alive() || c.id == skip) return false;
            DVec3 ac = c.pos - a;
            double t = (ac.x * ab.x + ac.y * ab.y + ac.z * ab.z) / (len * len);
            if (t <= 0 || t >= 1) return false;
            return (a + ab * t - c.pos).length() < c.radius;
        };
        for (auto& ms : msn_solars)
            if (ms.destructible && solar_here(ms) && in_way(ms.body)) return &ms.body;
        for (auto& n : npcs)
            if (is_big_ship(n) && in_way(n.body)) return &n.body;
        return nullptr;
    }
    // Whether firing this trigger fails the mission within `depth` steps of ActTrig.
    bool leads_to_fail(const MsnTrigger& t, int depth) const {
        for (auto& a : t.actions) {
            if (iequals(a.name, "ChangeState") && iequals(a.arg(0), "FAIL")) return true;
            // Only through countdowns (a Timer or the end of a nag, then the next): a leash fails
            // the mission after a few nags, while a step on (M04: leaving the jump gate's sphere sends in bounty
            // hunters, who might kill Juni) is no leash.
            if (depth > 0 && iequals(a.name, "ActTrig"))
                if (auto* next = mission->script.trigger(a.arg(0))) {
                    bool countdown = !next->conditions.empty();
                    for (auto& c : next->conditions) countdown = countdown && (iequals(c.name, "Timer") || iequals(c.name, "CommComplete"));
                    if (countdown && leads_to_fail(*next, depth - 1)) return true;
                }
        }
        return false;
    }
    std::string arrived_gate;  // the gate the player came out of, for a while (see autoplay)
    float arrived_for = 0;
    bool autoplay_leaving = false;  // the objective is a way out: fight only what comes close
    void autoplay(const StarSystem& sys) {
        input.steer = {};
        firing = false;
        autoplay_doing.clear();
        if (docked() || space_scene) return;
        // The gate just come out of is not the way on for a minute, or until 2.5 km off (M12's
        // core is left by its other gate; M11 takes the same one back after a fight).
        arrived_for += 1.f / 60;
        if (!arrived_gate.empty())
            if (auto* g = object_named(sys, arrived_gate); !g || arrived_for > 60.f || (DVec3{g->pos.x, g->pos.y, g->pos.z} - ship.pos).length() > 2500)
                arrived_gate.clear();
        // Leashes (DistShip / DistVec = outside, Player, ...: the mission fails out there):
        // past three quarters of the way, turn back before anything else.
        if (mission && mission->runner && nav == Nav::Free) {
            auto back_to = [&](DVec3 anchor, double r) {
                DVec3 to = anchor - ship.pos;
                if (to.length() < r * 0.75) return false;
                Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                input.steer = game::steer_towards(ship.orient, dir, 1.f);
                input.throttle = 1.f;
                input.cruise = false;
                autoplay_doing = "turns back (leash)";
                return true;
            };
            for (auto& t : mission->script.triggers) {
                if (!mission->runner->active(t.nickname)) continue;
                // Only a leash that fails the mission, at once or after a few nags (M09: away from
                // Ozu, then 30 s, 30 s more, and the mission fails).
                if (!leads_to_fail(t, 3)) continue;
                for (auto& c : t.conditions) {
                    if (!iequals(c.arg(0), "outside")) continue;
                    if (iequals(c.name, "DistShip")) {
                        std::string other = iequals(c.arg(1), "Player") ? c.arg(2) : iequals(c.arg(2), "Player") ? c.arg(1) : std::string();
                        if (auto p = other.empty() ? std::nullopt : where(other); p && back_to(*p, c.num(3))) return;
                    } else if (iequals(c.name, "DistVec") && iequals(c.arg(1), "Player") && back_to({c.num(2), c.num(3), c.num(4)}, c.num(5))) {
                        return;
                    }
                }
            }
        }
        // The objective is a trade lane or jump gate the mission holds the player to (a leash
        // on it fails the mission): that comes before any fight, as the escape it is.
        if (mission && mission->runner && mission->waypoint && !mission->waypoint->object.empty() && nav == Nav::Free)
            if (auto* o = object_named(sys, mission->waypoint->object); o && (o->is_tradelane() || o->is_jump())) {
                bool held = false;
                for (auto& t : mission->script.triggers) {
                    if (held || !mission->runner->active(t.nickname)) continue;
                    bool fails = false;
                    for (auto& a : t.actions) fails = fails || (iequals(a.name, "ChangeState") && iequals(a.arg(0), "FAIL"));
                    for (auto& c : t.conditions)
                        held = held || (fails && iequals(c.name, "DistShip") && iequals(c.arg(0), "outside") &&
                                        (iequals(c.arg(1), o->nickname) || iequals(c.arg(2), o->nickname)));
                }
                if (held && !iequals(o->nickname, arrived_gate)) {
                    DVec3 to = DVec3{o->pos.x, o->pos.y, o->pos.z} - ship.pos;
                    if (to.length() < 1200) {
                        contacts.push_back({o->nickname, {}, 0, true});
                        target = static_cast<int>(contacts.size() - 1);
                        dock_request(sys);
                        autoplay_doing = "takes " + o->nickname;
                        return;
                    }
                    Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                    input.steer = game::steer_towards(ship.orient, dir, 1.f);
                    input.throttle = 1.f;
                    input.cruise = false;
                    autoplay_doing = "heads for " + o->nickname;
                    return;
                }
            }
        // The mission waits for the player to fly through a ring (a race): fly through its middle.
        // Not one that would stop a countdown going on: that is jumping the gun. The one the
        // objective points at; without an objective object the nearest one ahead (others watch
        // who leads farther on; the one just passed is behind). An objective elsewhere (the
        // race is over) comes first.
        if (mission && mission->runner && nav == Nav::Free) {
            std::optional<DVec3> ring;
            std::string ring_name;
            double best = 1e300;
            for (auto& t : mission->script.triggers) {
                if (!mission->runner->active(t.nickname)) continue;
                bool early = false;
                auto restarts = [&](const std::string& n) {  // a gate's timer, switched off and on again
                    for (auto& b : t.actions)
                        if (iequals(b.name, "ActTrig") && iequals(b.arg(0), n)) return true;
                    return false;
                };
                for (auto& a : t.actions)
                    if (iequals(a.name, "DeactTrig") && mission->runner->active(a.arg(0)) && !restarts(a.arg(0)))
                        if (auto* d = mission->script.trigger(a.arg(0)))
                            for (auto& dc : d->conditions) early = early || iequals(dc.name, "Timer");
                if (early) continue;
                for (auto& c : t.conditions) {
                    if (!iequals(c.name, "DistCircle") || !iequals(c.arg(0), "Player")) continue;
                    auto p = where(c.arg(1));
                    if (!p) continue;
                    const std::string* wp = mission->waypoint && !mission->waypoint->object.empty() ? &mission->waypoint->object : nullptr;
                    if (wp && !iequals(*wp, c.arg(1))) continue;
                    DVec3 to = *p - ship.pos;
                    double dist = to.length();
                    if (dist > 6000) continue;
                    Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                    double score = dist + (game::dot(ship.orient.forward(), dir) < 0 ? 10000 : 0);
                    if (score < best) best = score, ring = *p, ring_name = c.arg(1);
                }
            }
            if (ring) {
                DVec3 to = *ring - ship.pos;
                double dist = to.length();
                Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                input.steer = game::steer_towards(ship.orient, dir, 1.f);
                input.throttle = 1.f;
                input.cruise = game::dot(ship.orient.forward(), dir) > 0.95f && dist > 3000;
                autoplay_doing = "flies through " + ring_name;
                return;
            }
        }
        // The mission waits for the player to dock somewhere close by: leave any formation and dock.
        if (mission && mission->runner && (nav == Nav::Free || nav == Nav::Formation))
            for (auto& c : mission->runner->waiting_on("PlayerManeuver"))
                if (iequals(c.arg(0), "Dock") && !mission->maneuver_off.count("dock")) {
                    // No target named: docking anywhere will do; the objective's object it is
                    // (M09: dock with the base once its shield generators are down).
                    std::string at = c.arg(1);
                    bool any = at.empty() && mission->waypoint && !mission->waypoint->object.empty();
                    if (any) at = mission->waypoint->object;
                    auto* o = object_named(sys, at);
                    if (!o) continue;
                    DVec3 to = DVec3{o->pos.x, o->pos.y, o->pos.z} - ship.pos;
                    if (to.length() >= 3000) {
                        if (!any || nav != Nav::Free) continue;
                        Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                        input.steer = game::steer_towards(ship.orient, dir, 1.f);
                        input.throttle = 1.f;
                        input.cruise = game::dot(ship.orient.forward(), dir) > 0.95f;
                        autoplay_doing = "heads to dock at " + o->nickname;
                        return;
                    }
                    {
                        if (nav == Nav::Formation) formation_request();
                        contacts.push_back({o->nickname, {}, 0, true});
                        target = static_cast<int>(contacts.size() - 1);
                        dock_request(sys);
                        autoplay_doing = "docks at " + o->nickname;
                        return;
                    }
                }
        // A leader that has stopped for a while has nowhere to take us: go our own way.
        if (nav == Nav::Formation) {
            for (auto& n : npcs)
                if (n.body.id == formation_leader) autoplay_leader_still = n.ship.vel.length() < 5 ? autoplay_leader_still + 1.f / 60 : 0;
            if (autoplay_leader_still > 10) {
                autoplay_leader_still = 0;
                formation_request();
                autoplay_doing = "leaves the formation";
                return;
            }
        }
        if (nav == Nav::Formation && formation_ordered) {  // the mission flies us: let it
            autoplay_doing = "follows the mission's lead";
            return;
        }
        if (nav == Nav::Formation)  // a fight close by: leave the formation for it, and come back after
            for (auto& n : npcs)
                if (n.body.alive() && n.hostile && (n.body.pos - ship.pos).length() < 2000) {
                    autoplay_reform = formation_leader;
                    formation_request();
                    break;
                }
        if (nav != Nav::Free) return;
        if (autoplay_reform >= 0) {
            bool fight = false, lead_alive = false;
            for (auto& n : npcs) {
                fight = fight || (n.body.alive() && n.hostile && (n.body.pos - ship.pos).length() < 3000);
                if (n.body.id == autoplay_reform && n.body.alive()) lead_alive = true;
            }
            if (!lead_alive) autoplay_reform = -1;
            else if (!fight)
                for (auto& n : npcs)
                    if (n.body.id == autoplay_reform) {
                        DVec3 to = n.ship.pos - ship.pos;
                        if (to.length() < 2500) {
                            contacts.push_back({n.name, {}, 0, false});
                            target = static_cast<int>(contacts.size() - 1);
                            formation_request();
                            autoplay_reform = -1;
                            autoplay_doing = "forms up again with " + n.name;
                            return;
                        }
                        Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                        input.steer = game::steer_towards(ship.orient, dir, 1.f);
                        input.throttle = 1.f;
                        input.cruise = to.length() > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                        autoplay_doing = "flies back to " + n.name;
                        return;
                    }
        }
        // Foes: those the mission waits to see destroyed first, then fighters, then big ships
        // (a fighter's guns barely scratch a cruiser, and the fight is usually with its escort).
        const NpcShip* foe = nullptr;
        double best = 3000;
        int foe_rank = 4;
        {
            decltype(mission->runner->waiting_on("")) waited;
            if (mission && mission->runner) waited = mission->runner->waiting_on("Destroyed");
            // Ships of the mission on the player's side (an escort, a convoy) that are under attack.
            std::vector<int> friends;
            for (auto& n : npcs)
                if (n.body.alive() && !n.hostile && !n.mission_name.empty()) friends.push_back(n.body.id);
            auto rank = [&](const NpcShip& n) {
                // Marked on the HUD: what the mission points the player at (M10: the fleet's
                // escort, while it counts the cruisers only to send in reserves).
                for (auto& nm : n.names)
                    if (is_marked(nm)) return -1;
                for (auto& c : waited)
                    for (auto& nm : n.names)
                        if (iequals(nm, c.arg(0))) return 0;
                if (!is_big_ship(n))
                    if (auto f = npc_foe(n); f && f->id != body.id && std::find(friends.begin(), friends.end(), f->id) != friends.end())
                        return 1;  // it goes for those we fly with: stop it first
                return is_big_ship(n) ? 3 : 2;
            };
            // The objective is a way out (a jump gate or hole: "break off and fly to ..."): leave
            // the big ships, and only fight what comes close.
            bool& leaving = autoplay_leaving;
            leaving = false;
            if (mission && mission->waypoint && !mission->waypoint->object.empty())
                if (auto* o = object_named(sys, mission->waypoint->object)) leaving = o->is_jump();
            // Or the mission waits for the player to get out of a place (DistVec = outside,
            // Player, ...) and that is a step on, not a leash (M10: out of the ship yard).
            if (mission && mission->runner && mission->waypoint)
                for (auto& t : mission->script.triggers)
                    if (mission->runner->active(t.nickname))
                        for (auto& c : t.conditions)
                            if (iequals(c.name, "DistVec") && iequals(c.arg(0), "outside") && iequals(c.arg(1), "Player") && !leads_to_fail(t, 3))
                                leaving = true;
            // A countdown runs that fails the mission (M12: the jump hole closes in ten
            // minutes): no time for fights the mission doesn't ask for.
            bool hurry = false;
            if (mission && mission->runner)
                for (auto& t : mission->script.triggers)
                    if (!hurry && mission->runner->active(t.nickname))
                        for (auto& c : t.conditions)
                            if (iequals(c.name, "Timer") && leads_to_fail(t, 12)) hurry = true;
            leaving = leaving || hurry;
            // The way out is close: make for it, past what doesn't have to die (M11: Nomads
            // that keep coming at the gate to New York).
            if (leaving && mission && mission->waypoint && !mission->waypoint->object.empty())
                if (auto* o = object_named(sys, mission->waypoint->object);
                    o && o->is_jump() && (DVec3{o->pos.x, o->pos.y, o->pos.z} - ship.pos).length() < 5000)
                    hurry = true;
            int best_rank = 4;
            for (auto& n : npcs)
                if (n.body.alive() && n.hostile && !n.cloaked)
                    if (double d = (n.body.pos - ship.pos).length(); d < 25000) {
                        // Worn down as far as the player's guns go (Invulnerable): nothing left to do.
                        if (n.body.player_floor > 0 && n.body.hull <= n.body.player_floor + 1.f) continue;
                        int r = rank(n);
                        if (hurry && r >= 0) continue;  // only marked ones
                        if (leaving && (is_big_ship(n) || d >= 1500)) continue;
                        if (r > 0 && d >= 3000) continue;  // only ships the mission waits on are worth a chase
                        // A capital ship isn't worth a fighter's time while the objective lies elsewhere.
                        if (r == 3 && mission && mission->waypoint) continue;
                        if (r < best_rank || (r == best_rank && d < best)) best_rank = foe_rank = r, best = d, foe = &n;
                    }
        }
        // Solars: those the mission wants destroyed (by nickname or label), else any hostile one.
        // Not one whose end fails the mission (M06: shooting the race's platforms).
        auto wanted = [&](const MissionSolar& ms) {
            if (!mission || !mission->runner) return false;
            for (auto& t : mission->script.triggers) {
                if (!mission->runner->active(t.nickname)) continue;
                bool fails = false;
                for (auto& a : t.actions) fails = fails || (iequals(a.name, "ChangeState") && iequals(a.arg(0), "FAIL"));
                if (fails) continue;
                for (auto& c : t.conditions)
                    if (iequals(c.name, "Destroyed"))
                        for (auto& nm : ms.names)
                            if (iequals(nm, c.arg(0))) return true;
            }
            return false;
        };
        bool any_wanted = false;
        for (auto& ms : msn_solars) any_wanted = any_wanted || (ms.destructible && ms.body.alive() && solar_here(ms) && wanted(ms));
        // A solar the mission waits on goes before fighters it doesn't, and one marked on the HUD
        // before unmarked fighters (M09: waves the mission counts keep coming until the marked
        // generators are down).
        bool marked_wanted = false, foe_marked = false;
        for (auto& ms : msn_solars)
            if (ms.destructible && ms.body.alive() && solar_here(ms) && wanted(ms))
                for (auto& nm : ms.names) marked_wanted = marked_wanted || is_marked(nm);
        if (foe)
            for (auto& nm : foe->names) foe_marked = foe_marked || is_marked(nm);
        if (!foe || (any_wanted && (foe_rank > 0 || (marked_wanted && !foe_marked))))
        {
            // Of those in reach, one with a clear line of fire first (M09: the battleship by the
            // generators takes the shots); else fly round to the far side of the nearest.
            const MissionSolar* pick = nullptr;
            const game::Combatant* blocker = nullptr;
            double pick_d = 0;
            bool pick_clear = false;
            for (auto& ms : msn_solars)
                if (!autoplay_leaving && ms.destructible && ms.body.alive() && solar_here(ms) && (any_wanted ? wanted(ms) : solar_hostile(ms))) {
                    double d = (ms.pos - ship.pos).length();
                    // Far off only with no objective to fly to (M13: the generators across the city).
                    if (d > (!any_wanted ? 4000 : mission && mission->waypoint ? 8000 : 30000)) continue;
                    const game::Combatant* in_way = line_blocker(ship.pos, ms.pos, ms.body.id);
                    bool clear = !in_way;
                    if (!pick || (clear && !pick_clear) || (clear == pick_clear && d < pick_d))
                        pick = &ms, pick_d = d, pick_clear = clear, blocker = in_way;
                }
            if (pick) {
                DVec3 goal = pick->pos;
                if (blocker) {  // round the blocker, to the target's far side from it
                    DVec3 away = pick->pos - blocker->pos;
                    double l = std::max(1.0, away.length());
                    goal = pick->pos + away * (600.0 / l);
                }
                DVec3 to = (blocker ? goal : pick->pos) - ship.pos;
                double d = to.length();
                Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                input.steer = game::steer_towards(ship.orient, dir, 1.f);
                input.cruise = false;
                // Close in to well within the guns' reach (about 600 m for most) before firing.
                input.throttle = blocker ? 1.f : d > 400 ? 1.f : 0.f;
                aim_dir = dir;
                firing = !blocker && game::dot(ship.orient.forward(), dir) > 0.97f && d < 650;
                autoplay_doing = (blocker ? "goes round to " : "attacks ") + pick->nickname;
                return;
            }
        }
        if (foe) {
            DVec3 to = foe->body.pos - ship.pos;
            Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
            input.steer = game::steer_towards(ship.orient, dir, 1.f);
            input.throttle = best > 600 ? 1.f : 0.5f;
            input.cruise = best > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
            aim_dir = dir;
            firing = game::dot(ship.orient.forward(), dir) > 0.97f && best < 1200;
            autoplay_doing = "fights " + foe->name;
            return;
        }
        // The mission waits for the player to form up with a ship: do so.
        if (mission && mission->runner)
            for (auto& c : mission->runner->waiting_on("PlayerManeuver"))
                if (iequals(c.arg(0), "formation") && !iequals(c.arg(1), "inverse"))
                    for (auto& n : npcs)
                        if (n.body.alive() && !n.mission_name.empty() && iequals(n.mission_name, c.arg(1)) && !mission->maneuver_off.count("formation")) {
                            DVec3 to = n.ship.pos - ship.pos;
                            if (to.length() < 2500) {
                                contacts.push_back({n.name, {}, 0, false});
                                target = static_cast<int>(contacts.size() - 1);
                                formation_request();
                                autoplay_doing = "forms up with " + n.name;
                                return;
                            }
                            Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                            input.steer = game::steer_towards(ship.orient, dir, 1.f);
                            input.throttle = 1.f;
                            input.cruise = to.length() > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                            autoplay_doing = "flies to " + n.name;
                            return;
                        }
        // The mission waits for loot to be taken in: fly within tractor range and pull it in.
        if (mission && mission->runner)
            for (auto& c : mission->runner->waiting_on("LootAcquired"))
                for (auto& l : loots) {
                    if (!iequals(l.nickname, c.arg(0))) continue;
                    DVec3 to = l.pos - ship.pos;
                    double d = to.length();
                    if (d < tractor_range() * 0.8) {
                        input.throttle = 0;
                        input.cruise = false;
                        if (!l.pulled) {
                            contacts.push_back({l.nickname, {}, 0, false});
                            target = static_cast<int>(contacts.size() - 1);
                            tractor(false);
                        }
                        autoplay_doing = "tractors in " + l.name;
                        return;
                    }
                    Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                    input.steer = game::steer_towards(ship.orient, dir, 1.f);
                    input.throttle = 1.f;
                    input.cruise = d > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                    autoplay_doing = "flies to " + l.name;
                    return;
                }
        // The mission waits for the player to come close to a ship (DistShip = inside, Player,
        // ship, range) that is near: fly up to it.
        if (mission && mission->runner)
            for (auto& c : mission->runner->waiting_on("DistShip")) {
                if (!iequals(c.arg(0), "inside")) continue;
                std::string other = iequals(c.arg(1), "Player") ? c.arg(2) : iequals(c.arg(2), "Player") ? c.arg(1) : std::string();
                if (other.empty()) continue;
                for (auto& n : npcs) {
                    if (!n.body.alive() || n.mission_name.empty() || !iequals(n.mission_name, other)) continue;
                    DVec3 to = n.ship.pos - ship.pos;
                    double d = to.length();
                    if (d > 5000 || d < c.num(3) * 0.6) continue;
                    Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                    input.steer = game::steer_towards(ship.orient, dir, 1.f);
                    input.throttle = d > 400 ? 1.f : 0.4f;
                    input.cruise = d > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                    autoplay_doing = "flies up to " + n.name;
                    return;
                }
            }
        // ... or to a spot close by (DistVec = inside, Player, x, y, z, range), as a ship the
        // player is meant to follow would lead them.
        if (mission && mission->runner)
            for (auto& c : mission->runner->waiting_on("DistVec")) {
                if (!iequals(c.arg(0), "inside") || !iequals(c.arg(1), "Player")) continue;
                DVec3 to = DVec3{c.num(2), c.num(3), c.num(4)} - ship.pos;
                double d = to.length();
                if (d > 8000) continue;
                Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                input.steer = game::steer_towards(ship.orient, dir, 1.f);
                input.throttle = 1.f;
                input.cruise = d > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                autoplay_doing = "flies to the meeting point";
                return;
            }
        // No waypoint, but the mission waits for the player in a system next door
        // (SystemEnter = system): head for the jump gate (or hole) that goes there.
        // The same for a waypoint in another system, a few jumps away if need be.
        std::vector<std::string> goals;
        if (mission && mission->runner && !(mission->waypoint && iequals(mission->waypoint->system, sys.nickname))) {
            for (auto& c : mission->runner->waiting_on("SystemEnter"))
                if (!c.args.empty() && !iequals(c.arg(0), "ANY")) goals.push_back(c.arg(0));
            // A waypoint in another system (NNPath to a base there): go there.
            // (Not when it is the gate the player just came through: the objective moves on soon.)
            if (mission->waypoint && !mission->waypoint->system.empty() && !leads_here(*mission->waypoint, sys.nickname))
                goals.push_back(mission->waypoint->system);
        }
        const SystemObject* came_by = arrived_gate.empty() ? nullptr : object_named(sys, arrived_gate);
        for (auto& goal : goals) {
                if (iequals(goal, sys.nickname)) continue;
                if (came_by && iequals(came_by->goto_system, goal)) continue;  // just came from there
                std::string hop = next_system_toward(sys.nickname, goal);
                if (hop.empty()) continue;
                const SystemObject* gate = nullptr;
                for (auto& o : sys.objects)
                    if (o.is_jump() && iequals(o.goto_system, hop) && !iequals(o.nickname, arrived_gate) &&
                        (!gate || (DVec3{o.pos.x, o.pos.y, o.pos.z} - ship.pos).length() < (DVec3{gate->pos.x, gate->pos.y, gate->pos.z} - ship.pos).length()))
                        gate = &o;
                if (!gate) continue;
                DVec3 to = DVec3{gate->pos.x, gate->pos.y, gate->pos.z} - ship.pos;
                double d = to.length();
                if (d < 1200) {
                    contacts.push_back({gate->nickname, {}, 0, true});
                    target = static_cast<int>(contacts.size() - 1);
                    dock_request(sys);
                    autoplay_doing = "takes " + gate->nickname;
                    return;
                }
                Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
                input.steer = game::steer_towards(ship.orient, dir, 1.f);
                input.throttle = 1.f;
                input.cruise = d > 3000 && game::dot(ship.orient.forward(), dir) > 0.95f;
                autoplay_doing = "flies to " + gate->nickname;
                return;
            }
        auto m = nav_map(sys);
        if (!m.has_waypoint) {
            input.throttle = 0;
            input.cruise = false;
            return;
        }
        DVec3 to = m.waypoint - ship.pos;
        double dist = to.length();
        // A waypoint on a trade lane ring or a jump gate: take it, as a player would; not the
        // one just come through before flying off from it (M12: the lair's airlock).
        if (mission && mission->waypoint && !mission->waypoint->object.empty() && dist < 1200)
            if (auto* o = object_named(sys, mission->waypoint->object);
                o && (o->is_tradelane() || o->is_jump()) && !iequals(o->nickname, arrived_gate)) {
                contacts.push_back({o->nickname, {}, 0, true});
                target = static_cast<int>(contacts.size() - 1);
                dock_request(sys);
                autoplay_doing = "takes " + o->nickname;
                return;
            }
        if (dist < 400) {
            input.throttle = 0;
            input.cruise = false;
            // At the objective, and the mission waits for the player on a base close by
            // (BaseEnter, LocEnter = room, base): land there, as a player would.
            bool space_work = false;  // the mission still waits for something out here
            if (mission && mission->runner)
                for (const char* k : {"DistShip", "DistVec", "DistVecLbL", "DistCircle", "TLEntered", "InTradelane", "PlayerManeuver", "JumpInComplete"})
                    for (auto& c : mission->runner->waiting_on(k)) {
                        // "outside" is a leash, not a goal; and it must be about the player.
                        bool player = iequals(k, "PlayerManeuver") || iequals(k, "JumpInComplete");
                        for (auto& v : c.args) player = player || iequals(v.as_string(), "Player");
                        // About an object that isn't here (left behind in another system).
                        if (iequals(k, "DistShip") || iequals(k, "DistCircle")) {
                            std::string other = iequals(c.arg(iequals(k, "DistShip") ? 1 : 0), "Player") ? c.arg(iequals(k, "DistShip") ? 2 : 1)
                                                                                                         : c.arg(iequals(k, "DistShip") ? 1 : 0);
                            if (!where(other)) continue;
                        }
                        // A race's rings while the objective is elsewhere: the race is over.
                        if (iequals(k, "DistCircle") && mission->waypoint && !mission->waypoint->object.empty() &&
                            !iequals(mission->waypoint->object, c.arg(1)))
                            continue;
                        space_work = space_work || (player && !iequals(c.arg(0), "outside"));
                    }
            // The base the objective names comes first (another base close by may only hold a
            // repeatable scene).
            std::string goal_base;
            if (mission && mission->waypoint && !mission->waypoint->object.empty())
                if (auto* wo = object_named(sys, mission->waypoint->object)) goal_base = !wo->dock_with.empty() ? wo->dock_with : wo->base;
            const SystemObject* chosen = nullptr;
            if (mission && mission->runner && !space_work && !mission->maneuver_off.count("dock"))
                for (const char* cnd : {"BaseEnter", "LocEnter"})
                    for (auto& c : mission->runner->waiting_on(cnd)) {
                        // The base's docking point (a planet's ring, a station's fixture) when it
                        // has one, else the object that is the base.
                        const SystemObject* best = nullptr;
                        std::vector<const SystemObject*> cands;
                        for (auto& o : sys.objects) cands.push_back(&o);
                        for (auto& ms : msn_solars)  // and mission stations
                            if (solar_here(ms) && ms.alive() && !ms.obj.base.empty()) cands.push_back(&ms.obj);
                        for (const SystemObject* op : cands) {
                            const SystemObject& o = *op;
                            const std::string& b = !o.dock_with.empty() ? o.dock_with : o.base;
                            if (b.empty() || !(iequals(b, c.arg(0)) || iequals(b, c.arg(1)))) continue;
                            if ((DVec3{o.pos.x, o.pos.y, o.pos.z} - ship.pos).length() > (ring_like(o) ? 20000 : 6000)) continue;  // a planet's ring may lie farther out
                            if (!best || (!ring_like(*best) && ring_like(o))) best = &o;
                        }
                        if (!best) continue;
                        const std::string& bb = !best->dock_with.empty() ? best->dock_with : best->base;
                        if (!chosen || (!goal_base.empty() && iequals(bb, goal_base))) chosen = best;
                    }
            // Docking anywhere will do (SpaceExit): the objective's object, when it takes ships.
            if (!chosen && mission && mission->runner && !space_work && !mission->maneuver_off.count("dock") &&
                !mission->runner->waiting_on("SpaceExit").empty() && mission->waypoint && !mission->waypoint->object.empty())
                if (auto* wo = object_named(sys, mission->waypoint->object); wo && (!wo->base.empty() || !wo->dock_with.empty()))
                    chosen = wo;
            if (chosen) {
                contacts.push_back({chosen->nickname, {}, 0, true});
                target = static_cast<int>(contacts.size() - 1);
                dock_request(sys);
                autoplay_doing = "lands at " + chosen->nickname;
                return;
            }
            autoplay_doing = "waits at the objective";
            return;
        }
        Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
        input.steer = game::steer_towards(ship.orient, dir, 1.f);
        bool facing = game::dot(ship.orient.forward(), dir) > 0.95f;
        input.throttle = 1.f;
        input.cruise = facing && dist > 3000;
        autoplay_doing = "flies to the objective";
    }

    std::string pending_dock;      // a dock request refused as hostile, asked again shortly
    float pending_dock_time = 0;
    // Asks once more for docking the mission may have just allowed (see dock_request).
    void retry_dock(const StarSystem& sys, float dt) {
        if (pending_dock.empty()) return;
        pending_dock_time -= dt;
        if (pending_dock_time > 0.5f) return;  // let the mission update first
        const SystemObject* o = object_named(sys, pending_dock);
        if (!o || nav != Nav::Free) { pending_dock.clear(); pending_dock_time = 0; return; }
        std::optional<float> vibe = vibes.between({o->nickname}, {"Player"});
        bool hostile = vibe ? attitude_of(*vibe) == Attitude::Hostile
                            : !o->reputation.empty() && attitude_of(player.rep_with(o->reputation)) == Attitude::Hostile;
        bool base = o->dockable() && !o->is_tradelane() && !o->is_jump();
        std::string base_nick = o->base.empty() ? o->dock_with : o->base, voice = radio_voice(sys, *o);
        if (hostile) {
            notice = "DOCKING REFUSED: " + label_of(*o) + " IS HOSTILE";
            notice_time = 4.f;
            if (base) radio_call(voice, game::dock_reply_lines(base_nick, false));
        } else if (may_use(*o)) {
            nav_target = o->nickname;
            nav = Nav::Approach;
            if (base) radio_call(voice, game::dock_reply_lines(base_nick, true));
        }
        pending_dock.clear();
        pending_dock_time = 0;
    }

    bool update_nav(const StarSystem& sys, double dt) {
        notice_time = std::max(0.f, notice_time - static_cast<float>(dt));
        retry_dock(sys, static_cast<float>(dt));
        if (nav == Nav::Free) return false;
        if (nav == Nav::Docked) { ship.vel = {}; return true; }
        if (nav == Nav::Formation) {
            const NpcShip* lead = nullptr;
            for (auto& n : npcs)
                if (n.body.id == formation_leader && n.body.alive()) lead = &n;
            if (!lead) {
                nav = Nav::Free;
                formation_leader = -1;
                return false;
            }
            // Our slot: behind and to the right of the leader (our estimate of the original's).
            DVec3 spot = lead->ship.pos + game::to_d(lead->ship.orient.rotate(formation_slot));
            DVec3 to = spot - ship.pos;
            double dist = to.length();
            if (dist < 200) {
                // In the slot: keep station, moving and turning with the leader.
                double k = std::min(1.0, dt * 2.0);
                ship.pos = ship.pos + to * k;
                ship.vel = lead->ship.vel;
                ship.orient = Quat::slerp(ship.orient, lead->ship.orient, static_cast<float>(k));
                return true;
            }
            Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
            input.steer = game::steer_towards(ship.orient, dir, 1.f);
            input.throttle = 1.f;
            input.cruise = dist > 2500 && game::dot(ship.orient.forward(), dir) > 0.97f;
            return false;  // the flight model flies us there
        }
        if (nav == Nav::Lane) {
            if (!lane || !lane->update(dt)) {
                // TLExited = ship, the last ring
                if (lane && mission && mission->runner)
                    mission->runner->event({game::MissionEvent::Type::TLExited, "Player", lane->ring_names().back(), ""});
                // Leave the lane at the last ring, moving at normal flight speed.
                ship.vel = game::to_d(ship.orient.forward()) * 80.0;
                lane.reset();
                nav = Nav::Free;
                if (lane_rejoin >= 0) {
                    nav = Nav::Formation;
                    formation_leader = lane_rejoin;
                    lane_rejoin = -1;
                }
                input.throttle = 1.f;
                return false;
            }
            ship.pos = lane->position();
            ship.orient = Quat::look(lane->direction());
            ship.vel = game::to_d(lane->direction()) * lane->speed();
            return true;
        }
        // Approach: fly the ship towards the target with the normal flight model.
        const SystemObject* o = object_named(sys, nav_target);
        if (!o) { nav = Nav::Free; return false; }
        DVec3 tp{o->pos.x, o->pos.y, o->pos.z};
        DVec3 to = tp - ship.pos;
        double dist = to.length();
        if (dist < approach_distance(*o)) {
            if (o->is_tradelane()) {
                // Which way: the lane goes on in the direction the player flies through the
                // ring (towards the ring beyond it, seen from where the player comes from).
                std::string way;
                if (!o->next_ring.empty() && !o->prev_ring.empty())
                    if (auto* nx = object_named(sys, o->next_ring)) {
                        DVec3 rp{o->pos.x, o->pos.y, o->pos.z};
                        DVec3 along = DVec3{nx->pos.x, nx->pos.y, nx->pos.z} - rp, in = rp - ship.pos;
                        bool forward = along.x * in.x + along.y * in.y + along.z * in.z >= 0;
                        // The last ring that way (a trip stops at the ring it is given).
                        const SystemObject* end = o;
                        for (int guard = 0; guard < 256; ++guard) {
                            const std::string& nn = forward ? end->next_ring : end->prev_ring;
                            const SystemObject* nxt = nn.empty() ? nullptr : object_named(sys, nn);
                            if (!nxt) break;
                            end = nxt;
                        }
                        if (end != o) way = end->nickname;
                    }
                lane = game::LaneTrip::start(sys, *o, 2000.f, way);
                nav = lane ? Nav::Lane : Nav::Free;
                // TLEntered = ship, ring entered, the ring after it
                if (lane && mission && mission->runner)
                    mission->runner->event({game::MissionEvent::Type::TLEntered, "Player", lane->ring_names()[0], lane->ring_names()[1]});
                // Ships following the player close by take the lane with them.
                if (lane)
                    for (auto& f : npcs) {
                        if (!f.body.alive() || f.lane || f.order_step >= f.orders.size() || (f.ship.pos - ship.pos).length() > 3000) continue;
                        auto& step = f.orders[f.order_step];
                        if (!iequals(step.name, "FollowPlayer") && !(iequals(step.name, "Follow") && iequals(step.arg(0), "Player"))) continue;
                        f.lane = lane;
                        if (mission && mission->runner && !f.mission_name.empty())
                            mission->runner->event({game::MissionEvent::Type::TLEntered, f.mission_name, lane->ring_names()[0], lane->ring_names()[1]});
                    }
            } else if (o->is_jump()) {
                pending_jump_system = o->goto_system;
                pending_jump_object = o->goto_object;
                nav = Nav::Free;
            } else {
                on_docked(*o);
            }
            input.cruise = false;
            return true;
        }
        Vec3 dir = render::normalize(Vec3{static_cast<float>(to.x), static_cast<float>(to.y), static_cast<float>(to.z)});
        Vec3 local = ship.orient.conjugate().rotate(dir);
        input.steer = {std::clamp(local.y * 3.f, -1.f, 1.f), std::clamp(-local.x * 3.f, -1.f, 1.f), 0};
        if (local.z > 0.9f) input.steer.y = local.x < 0 ? 1.f : -1.f;  // straight behind: turn round
        input.throttle = 1.f;
        input.cruise = dist > 3000 && -local.z > 0.97f;
        return false;  // the flight model still runs, with these inputs
    }

    void setup_combat(const ShipDatabase& db, const Vfs& vfs, const Loadout* lo, Renderer& r, const Args& args) {
        this->db = &db;
        rend = &r;
        world.set_shield_mods(&db);
        body.id = 0;
        world.player_id = 0;
        body.radius = 8;
        body.hull = body.max_hull = arch->hit_pts * (lo ? db.armor_scale_of(*lo) : 1.f);
        if (lo) body.set_shield(db.shield_of(*lo));
        guns = guns_for(db, vfs, *arch, lo);
        if (args.npcs <= 0) return;
        const ShipArchetype* na = db.ship(args.npc_ship);
        if (!na) { SDL_Log("unknown NPC ship %s", args.npc_ship.c_str()); return; }
        const Loadout* nlo = db.loadout_for_ship(args.npc_ship);
        const Pilot* pilot = pilots ? pilots->pilot(pilot_for(vfs, args)) : nullptr;
        if (pilots && !pilot) SDL_Log("no pilot data for %s; using the simple test AI", args.npc_ship.c_str());
        else if (pilot) SDL_Log("NPC pilot: %s", pilot->nickname.c_str());
        for (int i = 0; i < args.npcs; ++i) {
            Vec3 off = ship.orient.rotate({(i - (args.npcs - 1) * 0.5f) * 90.f, 25.f * (i % 2), -700.f - 60.f * i});
            Vec3 f = ship.orient.forward();
            spawn_npc(db, vfs, r, *na, nlo, pilot, na->nickname + " " + std::to_string(i + 1),
                      ship.pos + game::to_d(off), Quat::look({-f.x, -f.y, -f.z}), true);
        }
    }

    // Puts a ship into space with its loadout, pilot, effects and damage points.
    NpcShip& spawn_npc(const ShipDatabase& db, const Vfs& vfs, Renderer& r, const ShipArchetype& na, const Loadout* nlo,
                       const Pilot* pilot, std::string name, DVec3 pos, Quat orient, bool hostile) {
        int slot = static_cast<int>(npcs.size());
        NpcShip n;
        n.name = std::move(name);
        n.arch = &na;
        n.hostile = hostile;
        n.mesh = r.load_model(na.model, na.material_libraries);
        for (int p = 0; p < r.model_part_count(n.mesh); ++p) n.part_offsets.push_back(r.model_part_offset(n.mesh, p));
        const EngineArchetype* eng = nlo ? db.engine_of(*nlo) : nullptr;
        n.model = game::FlightModel(game::FlightParams::from(na, eng, db.cruise_speed()));
        n.engine = eng;
        n.ship.pos = pos;
        n.ship.orient = orient;
        n.body.id = next_body_id++;
        n.body.radius = 8;
        n.body.hull = n.body.max_hull = na.hit_pts * (nlo ? db.armor_scale_of(*nlo) : 1.f);
        if (nlo) n.body.set_shield(db.shield_of(*nlo));
        n.guns = guns_for(db, vfs, na, nlo);
        if (fxdb) {
            n.engine_fx = engine_fx_for(*fxdb, vfs, na, eng, fx_seed += 16, pending_textures);
            n.trail_fx = trail_fx_for(*fxdb, vfs, na, eng, false, fx_seed += 16, pending_textures);
        }
        n.damage.hardpoints = model_hardpoints(vfs, na);
        auto nsh = shield_shape_for(n.damage.hardpoints);
        n.damage.shield_center = nsh.center;
        n.damage.shield_radii = nsh.radii;
        if (pilot) {
            n.ai.emplace(*pilot, static_cast<std::uint32_t>(n.body.id));
            float rx, uy;
            game::FighterAi::wing_slot(slot, rx, uy);
            n.ai->set_trail_offset(rx, uy);
        }
        npcs.push_back(std::move(n));
        return npcs.back();
    }

    // The pilot for test NPCs: --npc-pilot, else the first npcships.ini entry flying this
    // ship, else the population default for light fighters.
    static std::string pilot_for(const Vfs& vfs, const Args& args) {
        if (!args.npc_pilot.empty()) return args.npc_pilot;
        if (vfs.exists("missions/npcships.ini"))
            for (auto& sec : parse_ini(vfs.read("missions/npcships.ini"))) {
                auto a = sec.find("ship_archetype");
                auto p = sec.find("pilot");
                if (a && p && !a->values.empty() && !p->values.empty() && iequals(a->values[0].as_string(), args.npc_ship))
                    return p->values[0].as_string();
            }
        return "light_fighter_default";
    }

    // ---- fights between ships
    game::Vibes vibes;  // SetVibe: how mission ships feel about each other
    static constexpr double kNpcScanRange = 2500;  // how far a ship looks for enemies other than the player (our estimate)
    // Whether ship a attacks ship b: the mission's vibe from a to b first, else how a's faction
    // feels about b's. It goes one way: a mission can have b take the attack without firing back.
    bool npc_enemies(const NpcShip& a, const NpcShip& b) const {
        if (auto v = vibes.between(a.names, b.names)) return attitude_of(*v) == Attitude::Hostile;
        if (!factions || a.faction.empty() || b.faction.empty()) return false;
        auto* f = factions->faction(a.faction);
        if (!f) return false;
        auto it = f->rep.find(to_lower(b.faction));
        return it != f->rep.end() && attitude_of(it->second) == Attitude::Hostile;
    }
    // Who a ship fights now: the player if it is hostile to them, or a nearer enemy ship.
    struct Foe { game::AiBody body; int id = 0; double dist = 0; };
    std::optional<Foe> npc_foe(const NpcShip& n, bool player_too = true) const {
        std::optional<Foe> best;
        if (player_too && n.hostile && body.alive())
            best = Foe{{ship.pos, ship.vel, ship.orient}, body.id, (ship.pos - n.ship.pos).length()};
        for (auto& o : npcs) {
            if (&o == &n || !o.body.alive() || o.docked_away || o.cloaked) continue;
            double d = (o.ship.pos - n.ship.pos).length();
            if (d > kNpcScanRange || (best && d >= best->dist) || !npc_enemies(n, o)) continue;
            best = Foe{{o.ship.pos, o.ship.vel, o.ship.orient}, o.body.id, d};
        }
        for (auto& ms : msn_solars) {
            if (!ms.destructible || !ms.body.alive() || !solar_here(ms)) continue;
            double d = (ms.pos - n.ship.pos).length();
            if (d > kNpcScanRange || (best && d >= best->dist)) continue;
            bool hate = false;
            if (auto v = vibes.between(n.names, ms.names)) hate = attitude_of(*v) == Attitude::Hostile;
            else if (factions && !n.faction.empty() && !ms.faction.empty())
                if (auto* f = factions->faction(n.faction)) {
                    auto it = f->rep.find(to_lower(ms.faction));
                    hate = it != f->rep.end() && attitude_of(it->second) == Attitude::Hostile;
                }
            if (hate) best = Foe{{ms.pos, {}, ms.orient}, ms.body.id, d};
        }
        return best;
    }

    // Gunboats, cruisers, transports and the like do not dogfight: they hold their course
    // and their turrets fire at what comes in range.
    // A docking ring (or a fixture docked "with" a base) rather than the planet or base itself.
    static bool ring_like(const SystemObject& o) {
        return !o.dock_with.empty() || game::dock_kind(o.archetype) == game::DockKind::Ring;
    }
    static bool is_big_ship(const NpcShip& n) {
        if (!n.arch) return false;
        const std::string& t = n.arch->type;
        return !t.empty() && !iequals(t, "FIGHTER") && !iequals(t, "ELITE") && !iequals(t, "VERYHEAVYFIGHTER") &&
               !iequals(t, "HEAVYFIGHTER") && !iequals(t, "LIGHTFIGHTER");
    }
    // Warships (gunboats, cruisers, battleships) carry on with their orders under fire;
    // transports and freighters stop.
    static bool is_warship(const NpcShip& n) {
        if (!n.arch) return false;
        const std::string& t = n.arch->type;
        return iequals(t, "GUNBOAT") || iequals(t, "CRUISER") || iequals(t, "CAPITAL");
    }
    void npc_think_big(NpcShip& n, const Foe& foe, bool keep_course = false) {
        if (!keep_course) {
            n.input = {};
            n.input.throttle = 0.f;
        }
        if (n.guns.empty() || n.burst <= 0) return;
        float speed = n.guns[0].arch ? n.guns[0].arch->muzzle_velocity : 600.f;
        float range = speed * (n.guns[0].munition ? n.guns[0].munition->lifetime : 1.f);
        auto aim_at = [&](const Foe& f) {
            DVec3 lead = f.body.pos + f.body.vel * (f.dist / speed) - n.ship.pos;
            return render::normalize(Vec3{static_cast<float>(lead.x), static_cast<float>(lead.y), static_cast<float>(lead.z)});
        };
        // A warship's turrets don't all follow one fighter: with a big enemy (a station, a
        // capital ship) in range as well, half of them keep firing at that one.
        std::optional<Foe> big = is_warship(n) ? npc_big_foe(n, foe.id, range * 0.9) : std::nullopt;
        if (big && n.guns.size() > 1) {
            for (int half = 0; half < 2; ++half) {
                const Foe& f = half == 0 ? foe : *big;
                if (f.dist > range * 0.9) continue;
                std::vector<float> keep(n.guns.size());
                for (std::size_t i = 0; i < n.guns.size(); ++i) {
                    keep[i] = n.guns[i].cooldown;
                    if (static_cast<int>(i % 2) != half) n.guns[i].cooldown = 1e9f;  // the other half's turn
                }
                fire_guns(n.guns, n.body.id, n.ship, aim_at(f));
                for (std::size_t i = 0; i < n.guns.size(); ++i)
                    if (static_cast<int>(i % 2) != half) n.guns[i].cooldown = keep[i];
            }
            return;
        }
        if (foe.dist > range * 0.9) return;
        fire_guns(n.guns, n.body.id, n.ship, aim_at(foe));
    }
    // The nearest big enemy (a hostile destructible solar or big ship) within reach, other
    // than the one it is already fighting.
    std::optional<Foe> npc_big_foe(const NpcShip& n, int except, double reach) const {
        std::optional<Foe> best;
        for (auto& o : npcs) {
            if (&o == &n || o.body.id == except || !o.body.alive() || o.docked_away || o.cloaked || !is_big_ship(o)) continue;
            double d = (o.ship.pos - n.ship.pos).length();
            if (d > reach || (best && d >= best->dist) || !npc_enemies(n, o)) continue;
            best = Foe{{o.ship.pos, o.ship.vel, o.ship.orient}, o.body.id, d};
        }
        for (auto& ms : msn_solars) {
            if (!ms.destructible || !ms.body.alive() || !solar_here(ms) || ms.body.id == except) continue;
            double d = (ms.pos - n.ship.pos).length() - ms.body.radius;
            if (d > reach || (best && d >= best->dist)) continue;
            if (auto v = vibes.between(n.names, ms.names); v && attitude_of(*v) == Attitude::Hostile)
                best = Foe{{ms.pos, {}, ms.orient}, ms.body.id, std::max(0.0, d)};
        }
        return best;
    }

    // Original-data AI: the pilot's blocks decide how it flies and shoots.
    void npc_think_pilot(NpcShip& n, float dt, const Foe& foe) {
        if (foe.id == body.id && !body.alive()) { n.input = {}; n.input.throttle = 0.5f; return; }
        game::AiBody self{n.ship.pos, n.ship.vel, n.ship.orient};
        game::AiBody tgt = foe.body;
        game::AiWeapons w;
        if (!n.guns.empty() && n.guns[0].arch) w.muzzle_speed = n.guns[0].arch->muzzle_velocity;
        if (!n.guns.empty() && n.guns[0].munition) w.range = w.muzzle_speed * n.guns[0].munition->lifetime;
        float hull = n.body.max_hull > 0 ? n.body.hull / n.body.max_hull : 1.f;
        auto out = n.ai->update(self, tgt, hull, true, w, dt);
        n.input = out.input;
        if (out.fire && !ally_in_line(n, out.aim_dir, w.muzzle_speed, w.range)) fire_guns(n.guns, n.body.id, n.ship, out.aim_dir);
    }

    // Pilots hold fire while a wingman is in the line of fire, also beyond the target,
    // where the bolts that miss still fly on.
    // Allies are checked where they will be when the bolt passes them.
    bool ally_in_line(const NpcShip& n, Vec3 dir, float muzzle_speed, float range) const {
        for (auto& o : npcs) {
            // Its own target and other ships it would attack are no reason to hold fire.
            if (&o == &n || !o.body.alive() || npc_enemies(n, o)) continue;
            DVec3 now = o.ship.pos - n.ship.pos;
            double t = now.length() / std::max(1.f, muzzle_speed);
            DVec3 to = now + (o.ship.vel - n.ship.vel) * t;
            double along = to.x * dir.x + to.y * dir.y + to.z * dir.z;
            if (along <= 0 || along > range) continue;
            double off = (to - game::to_d(dir) * along).length();
            if (off < o.body.radius * 2.0 + along * 0.08) return true;  // the accuracy cone spreads bolts
        }
        return false;
    }

    // Our own simple pursuit AI: steer towards where the player will be, fire when the
    // guns line up. Good enough to test combat; proper AI comes with the mission system.
    void call_thorn(const std::string& file, const std::string& anchor) {
        if (!vfs || docked()) return;
        std::string path = to_lower(file);
        std::replace(path.begin(), path.end(), '\\', '/');
        path.erase(std::unique(path.begin(), path.end(), [](char x, char y) { return x == '/' && y == '/'; }), path.end());
        if (!path.empty() && path[0] == '/') path.erase(0, 1);
        if (!vfs->exists(path)) {
            SDL_Log("space scene %s not found", path.c_str());
            return;
        }
        try {
            SpaceScene sc;
            sc.script = std::make_unique<ThnScript>(ThnScript::parse(vfs->read(path)));
            sc.player = std::make_unique<game::ThnPlayer>(*sc.script);
            sc.anchor = anchor;
            for (auto& e : sc.script->entities)
                if (iequals(e.type, "MARKER") && to_lower(e.name).find("main_object") != std::string::npos) sc.marker = e.name;
            for (auto& e : sc.script->entities) {
                if (!iequals(e.type, "COMPOUND") || !iequals(e.category, "Spaceship") || !db || !rend) continue;
                bool stand_in = std::any_of(sc.script->attachments.begin(), sc.script->attachments.end(), [&](const ThnAttach& a) {
                    return a.position && iequals(a.child, e.name) && !sc.marker.empty() && iequals(a.parent, sc.marker);
                });
                const ShipArchetype* sa = stand_in ? nullptr : db->ship(e.template_name);
                if (sa) sc.props.push_back({e.name, rend->load_model(sa->model, sa->material_libraries), sa});
            }
            SDL_Log("space scene %s: %.1f s, %s", path.c_str(), sc.player->duration(),
                    sc.marker.empty() ? "in system coordinates" : "around its object");
            space_scene = std::move(sc);
        } catch (const std::exception& e) {
            SDL_Log("space scene %s: %s", path.c_str(), e.what());
        }
    }
    void update_space_scene(float dt) {
        if (!space_scene) return;
        space_scene->time += dt;
        if (docked() || space_scene->player->done(space_scene->time)) space_scene.reset();
    }
    // Where and how an object stands: the player, a mission ship, or a still object.
    std::optional<std::pair<DVec3, Quat>> pose_of(std::string_view o) const {
        if (iequals(o, "Player")) return std::make_pair(ship.pos, ship.orient);
        for (auto& n : npcs)
            if (n.body.alive() && (iequals(n.mission_name, o) || iequals(n.name, o))) return std::make_pair(n.ship.pos, n.ship.orient);
        if (auto p = where(o)) return std::make_pair(*p, Quat{});
        return std::nullopt;
    }
    // The scene's camera, when one is playing; false otherwise.
    bool space_scene_view(Camera& cam) {
        if (!space_scene) return false;
        auto& sc = *space_scene;
        if (!sc.marker.empty()) {
            auto pose = pose_of(sc.anchor);
            if (!pose) return false;
            Vec3 r = pose->second.rotate({1, 0, 0}), u = pose->second.rotate({0, 1, 0}), b = pose->second.rotate({0, 0, 1});
            sc.player->bind(sc.marker, {static_cast<float>(pose->first.x), static_cast<float>(pose->first.y), static_cast<float>(pose->first.z)},
                            {r.x, r.y, r.z, u.x, u.y, u.z, b.x, b.y, b.z});
        }
        sc.player->seek(sc.time);
        game::ThnPlayer::View v;
        if (!sc.player->view(v)) return false;
        cam.pos = {v.pos.x, v.pos.y, v.pos.z};
        cam.set_basis(v.forward, v.up);
        cam.fov_y = v.fov_y;
        return true;
    }

    // Marks the enemies beyond the clamp (farthest first) to keep their distance.
    void clamp_attackers() {
        std::vector<NpcShip*> foes;
        for (auto& n : npcs) {
            n.held_off = false;
            bool traffic = n.mission_name.rfind("~traffic", 0) == 0;
            if (n.hostile && n.body.alive() && !n.docked_away && (!traffic || rpop_clamp)) foes.push_back(&n);
        }
        if (enemy_clamp < 0 || static_cast<int>(foes.size()) <= enemy_clamp) return;
        std::sort(foes.begin(), foes.end(), [&](NpcShip* a, NpcShip* b) {
            return (a->ship.pos - ship.pos).length() < (b->ship.pos - ship.pos).length();
        });
        for (std::size_t i = static_cast<std::size_t>(enemy_clamp); i < foes.size(); ++i) foes[i]->held_off = true;
    }
    static constexpr double kHoldOffDistance = 2500;
    // A held-off enemy waits at a distance from the player, without firing.
    void hold_off(NpcShip& n) {
        DVec3 away = n.ship.pos - ship.pos;
        double d = away.length();
        DVec3 dir = d > 1 ? away * (1.0 / d) : DVec3{0, 0, 1};
        if (d < kHoldOffDistance) steer_to(n, ship.pos + dir * (kHoldOffDistance + 200), 50.f, 0.8f, false);
        else { n.input = {}; n.input.throttle = 0.f; }
    }

    // A ship takes a trade lane; the ships flying in formation with it, and the player when
    // in its formation, ride along. Reported as TLEntered = ship, ring, next ring.
    void npc_enter_lane(NpcShip& n, const SystemObject& ring, const std::string& toward) {
        auto trip = game::LaneTrip::start(rend->system(), ring, 2000.f, toward);
        if (!trip) return;
        auto enter = [&](NpcShip& s) {
            s.lane = trip;
            if (mission && mission->runner && !s.mission_name.empty())
                mission->runner->event({game::MissionEvent::Type::TLEntered, s.mission_name, trip->ring_names()[0], trip->ring_names()[1]});
        };
        enter(n);
        for (auto& f : npcs) {
            if (&f == &n || !f.body.alive() || f.lane || f.order_step >= f.orders.size()) continue;
            auto& step = f.orders[f.order_step];
            if (iequals(step.name, "Follow") && iequals(step.arg(0), n.mission_name) && (f.ship.pos - n.ship.pos).length() < 2000) enter(f);
        }
        if (nav == Nav::Formation && formation_leader == n.body.id) {
            lane = trip;
            nav = Nav::Lane;
            if (mission && mission->runner)
                mission->runner->event({game::MissionEvent::Type::TLEntered, "Player", trip->ring_names()[0], trip->ring_names()[1]});
            lane_rejoin = n.body.id;
        }
    }
    // Moves a ship along its lane; false once it has left it (TLExited = ship, last ring).
    bool npc_ride_lane(NpcShip& n, double dt) {
        if (!n.lane) return false;
        if (!n.lane->update(dt)) {
            if (mission && mission->runner && !n.mission_name.empty())
                mission->runner->event({game::MissionEvent::Type::TLExited, n.mission_name, n.lane->ring_names().back(), ""});
            n.ship.vel = game::to_d(n.lane->direction()) * 80.0;
            n.lane.reset();
            return false;
        }
        n.ship.pos = n.lane->position();
        n.ship.orient = Quat::look(n.lane->direction());
        n.ship.vel = game::to_d(n.lane->direction()) * n.lane->speed();
        return true;
    }

    // A mission ship that leaves the scene (docks, its time runs out) no longer counts for
    // "every ship of the label destroyed".
    void npc_left(const NpcShip& n) {
        if (mission && mission->runner && !n.mission_name.empty()) mission->runner->ship_left(n.mission_name);
    }

    void npc_think(NpcShip& n, const Foe& foe) {
        if (foe.id == body.id && !body.alive()) { n.input.throttle = 0.5f; n.input.steer = {}; return; }
        float speed = n.guns.empty() || !n.guns[0].arch ? 600.f : n.guns[0].arch->muzzle_velocity;
        DVec3 to = foe.body.pos - n.ship.pos;
        double dist = to.length();
        DVec3 lead = foe.body.pos + foe.body.vel * (dist / speed) - n.ship.pos;
        Vec3 dir = render::normalize(Vec3{static_cast<float>(lead.x), static_cast<float>(lead.y), static_cast<float>(lead.z)});
        Vec3 local = n.ship.orient.conjugate().rotate(dir);
        n.input.steer = {std::clamp(local.y * 3.f, -1.f, 1.f), std::clamp(-local.x * 3.f, -1.f, 1.f), 0};
        n.input.throttle = dist < 150 ? 0.2f : 1.f;
        n.input.cruise = false;
        bool aligned = -local.z > 0.985f;
        float range = speed * (n.guns.empty() || !n.guns[0].munition ? 1.f : n.guns[0].munition->lifetime);
        // Bursts of about a second with pauses, and a small aiming error, so a group of
        // pilots does not focus every bolt on the player at once.
        if (aligned && dist < range * 0.9 && n.burst > 0) {
            float a = std::sin(static_cast<float>(sim_time) * 7.3f + n.body.id * 1.7f) * 0.03f;
            float b = std::cos(static_cast<float>(sim_time) * 5.1f + n.body.id * 2.3f) * 0.03f;
            Vec3 r = n.ship.orient.right(), u = n.ship.orient.up();
            Vec3 d = render::normalize(Vec3{dir.x + r.x * a + u.x * b, dir.y + r.y * a + u.y * b, dir.z + r.z * a + u.z * b});
            fire_guns(n.guns, n.body.id, n.ship, d);
        }
    }

    double sim_time = 0;

    void update_combat(double dt_d) {
        float dt = static_cast<float>(dt_d);
        sim_time += dt_d;
        for (auto& n : npcs) {
            if (n.lifetime >= 0 && n.body.alive()) {
                n.lifetime -= dt;
                if (n.lifetime < 0) {  // its time is up: it leaves the scene, without an explosion
                    n.mesh = {};
                    n.body.hull = 0;
                    n.docked_away = true;
                    npc_left(n);
                }
            }
            game::step_burst(n.burst, dt);
        }
        world.update_guns(guns, dt);
        if (firing && body.alive()) fire_guns(guns, body.id, ship, aim_dir);
        clamp_attackers();
        for (auto& n : npcs) {
            if (!n.body.alive()) continue;
            world.update_guns(n.guns, dt);
            if (n.lane && npc_ride_lane(n, dt_d)) {
                n.body.pos = n.ship.pos;
                n.body.update(dt);
                continue;
            }
            if (n.held_off) {
                // Kept off the player by the enemy clamp, a fighter waits at a distance; a
                // warship's turrets still fire at a big enemy (a station, a capital ship).
                std::optional<Foe> big = is_warship(n) ? npc_big_foe(n, body.id, 1e9) : std::nullopt;
                if (big) npc_think_big(n, *big, !n.orders.empty() && npc_follow_orders(n, dt));
                else hold_off(n);
            } else if (!n.orders.empty() && npc_follow_orders(n, dt)) {
                if (is_warship(n))
                    if (auto foe = npc_foe(n)) npc_think_big(n, *foe, true);
            }
            else if (auto foe = npc_foe(n)) {
                if (is_big_ship(n)) npc_think_big(n, *foe);
                else if (n.ai) npc_think_pilot(n, dt, *foe);
                else npc_think(n, *foe);
            } else { n.input = {}; n.input.throttle = 0.f; }
            n.model.update(n.ship, n.input, dt_d);
            n.body.pos = n.ship.pos;
            n.body.update(dt);
        }
        body.pos = ship.pos;
        body.update(dt);
        std::vector<game::Combatant*> targets{&body};
        for (auto& n : npcs) targets.push_back(&n.body);
        // Weapon platforms and other destructible solars: fire at a hostile player in range.
        for (auto& ms : msn_solars) {
            if (!ms.destructible || !ms.body.alive() || !solar_here(ms)) continue;
            targets.push_back(&ms.body);
            world.update_guns(ms.guns, dt);
            game::step_burst(ms.burst, dt);
            if (ms.guns.empty() || ms.burst <= 0 || !body.alive() || !solar_hostile(ms)) continue;
            float speed = ms.guns[0].arch ? ms.guns[0].arch->muzzle_velocity : 600.f;
            float range = speed * (ms.guns[0].munition ? ms.guns[0].munition->lifetime : 1.f);
            DVec3 to = ship.pos - ms.pos;
            double dist = to.length();
            if (dist > range * 0.9) continue;
            DVec3 lead = to + ship.vel * (dist / speed);
            game::ShipState st;
            st.pos = ms.pos;
            st.orient = ms.orient;
            fire_guns(ms.guns, ms.body.id, st, render::normalize(Vec3{static_cast<float>(lead.x), static_cast<float>(lead.y), static_cast<float>(lead.z)}));
        }
        music.since_combat += dt;
        world.update(dt, targets, [&](game::Combatant& t, const game::Projectile& p) {
            // Report the hit to the mission (ProjHit = ship hit, shooter).
            if (mission && mission->runner) {
                auto name_of = [&](int id) -> std::string {
                    if (id == body.id) return "Player";
                    for (auto& nn : npcs)
                        if (nn.body.id == id) return nn.mission_name;
                    for (auto& ms : msn_solars)
                        if (ms.destructible && ms.body.id == id) return ms.nickname;
                    return {};
                };
                std::string hit = name_of(t.id), by = name_of(p.owner);
                last_hit_by[t.id] = by;
                if (!hit.empty()) mission->runner->event({game::MissionEvent::Type::ProjHit, hit, by, ""});
                if (SDL_getenv("SV_TRACE_HITS")) SDL_Log("HIT %s by %s", hit.c_str(), by.c_str());
            }
            // Shots landing on the player or on an enemy mean a fight is on (battle music).
            if (t.id == 0) music.since_combat = 0;
            for (auto& nn : npcs)
                if (nn.body.id == t.id && nn.hostile) music.since_combat = 0;
            // A hit on a raised shield plays the shield's effect, turned to face out from the
            // ship at the point of impact; otherwise the munition's own hit effect.
            const std::string* shield_fx = nullptr;
            if (t.shield > 0 && t.shield_arch && fxdb) {
                auto& name = t.shield_arch->hit_effect(p.hull_damage + p.energy_damage);
                if (!name.empty() && fxdb->vis(name)) shield_fx = &name;
            }
            if (shield_fx) {
                DVec3 out = p.pos - t.pos;
                double len = out.length();
                Vec3 n = len > 1e-6 ? Vec3{static_cast<float>(out.x / len), static_cast<float>(out.y / len), static_cast<float>(out.z / len)}
                                    : Vec3{0, 1, 0};
                Vec3 axis{-n.z, 0, n.x};  // +Y x n
                float s2 = std::sqrt(axis.x * axis.x + axis.z * axis.z);
                Quat q = s2 > 1e-5f ? Quat::axis_angle({axis.x / s2, 0, axis.z / s2}, std::atan2(s2, n.y))
                                    : (n.y > 0 ? Quat{} : Quat::axis_angle({1, 0, 0}, 3.14159265f));
                spawn_fx(*shield_fx, p.pos, {}, q);
                ++shield_hits;
                const game::ShipState* hs = t.id == 0 ? &ship : nullptr;
                for (auto& nn : npcs)
                    if (nn.body.id == t.id) hs = &nn.ship;
                if (hs) shield_flashes.push_back({t.id, hs->orient.conjugate().rotate(n), 0});
                if (shield_flashes.size() > 64) shield_flashes.erase(shield_flashes.begin());
            } else if (p.munition && fxdb && fxdb->vis(p.munition->hit_effect)) {
                spawn_fx(p.munition->hit_effect, p.pos, {}, Quat{});
            } else {
                flashes.push_back({p.pos, 0, t.shield > 0});
            }
        });
        for (auto& n : npcs)
            if (!n.body.alive() && n.mesh) {
                // The ship's explosion_arch names the effect it dies with (fx/explosions.ini).
                const std::string& boom = fxdb && n.arch ? fxdb->explosion_effect(n.arch->explosion_arch) : std::string();
                if (!boom.empty() && fxdb->vis(boom))
                    spawn_fx(boom, n.ship.pos, n.ship.vel * 0.5, n.ship.orient);
                else
                    explosions.push_back({n.ship.pos, 0, 35});
                break_up(n);
                if (mission && mission->runner && !n.mission_name.empty())
                    mission->runner->event({game::MissionEvent::Type::Destroyed, n.mission_name, killer(n.body.id), ""});
                n.mesh = {};
            }
        for (auto& ms : msn_solars)
            if (ms.destructible && !ms.body.alive() && ms.mesh) {
                const std::string& boom = fxdb && ms.arch ? fxdb->explosion_effect(ms.arch->explosion_arch) : std::string();
                if (!boom.empty() && fxdb->vis(boom)) spawn_fx(boom, ms.pos, {}, ms.orient);
                else explosions.push_back({ms.pos, 0, 120});
                ms.mesh = {};
                if (mission && mission->runner) mission->runner->event({game::MissionEvent::Type::Destroyed, ms.nickname, killer(ms.body.id), ""});
            }
        for (auto& e : explosions) e.age += dt;
        std::erase_if(explosions, [](const Explosion& e) { return e.age > 2.0f; });
        for (auto& f : shield_flashes) f.age += dt;
        std::erase_if(shield_flashes, [](const ShieldFlash& f) { return f.age > kShieldFlashTime; });
        for (auto& f : flashes) f.age += dt;
        std::erase_if(flashes, [](const Flash& f) { return f.age > 0.15f; });
        update_effects(dt_d);
        update_loot(dt_d);
        update_mission(dt);
        update_space_scene(dt);
        update_traffic(dt);
        update_music();
        update_scene_sound(dt);
        update_ship_sound();
        update_npc_hum();
        update_radio();
    }

    // ---- navigation map (M)
    bool show_map = false;
    game::NavMap nav_map(const StarSystem& sys) const {
        game::NavMap m;
        m.title = sys.nickname;
        for (auto& o : sys.objects) {
            DVec3 p{o.pos.x, o.pos.y, o.pos.z};
            if (o.is_tradelane()) {
                if (!o.next_ring.empty())
                    if (auto* n = game::find_object(sys, o.next_ring)) m.lanes.emplace_back(p, DVec3{n->pos.x, n->pos.y, n->pos.z});
                continue;
            }
            const SolarArchetype* sa = universe ? universe->solar(o.archetype) : nullptr;
            game::NavMapItem it;
            it.pos = p;
            it.radius = sa ? sa->solar_radius : 0;
            std::string type = sa ? sa->type : std::string();
            if (!o.star.empty() || iequals(type, "SUN")) it.kind = game::NavMapItem::Kind::Star;
            else if (iequals(type, "PLANET")) it.kind = game::NavMapItem::Kind::Planet;
            else if (o.is_jump()) it.kind = game::NavMapItem::Kind::Gate;
            else if (!o.base.empty()) it.kind = game::NavMapItem::Kind::Base;
            else if (o.ids_name) it.kind = game::NavMapItem::Kind::Other;
            else continue;  // unnamed props, rings, buoys
            if (iequals(type, "DOCKING_RING")) continue;  // the planet already stands for it
            if (o.ids_name && strings) it.label = strings->name(static_cast<std::uint32_t>(o.ids_name), "");
            m.items.push_back(std::move(it));
        }
        m.extent = game::nav_map_extent(m.items);
        m.player = ship.pos;
        Vec3 f = ship.orient.rotate({0, 0, -1});
        m.player_heading = std::atan2(f.x, -f.z);
        if (mission && mission->waypoint && iequals(mission->waypoint->system, sys.nickname)) {
            auto& wp = *mission->waypoint;
            auto pos = wp.object.empty() ? wp.pos : where(wp.object);
            if (!pos) pos = wp.pos;
            if (pos) {
                m.has_waypoint = true;
                m.waypoint = *pos;
                m.waypoint_label = wp.label;
            }
        }
        return m;
    }

    // ---- random traffic
    void load_traffic_data() {
        auto& t = traffic;
        t.loaded = true;
        auto read = [&](const char* p) { return vfs->exists(p) ? parse_ini(vfs->read(p)) : IniFile{}; };
        try {
            t.archs = parse_npc_ship_archs(read("missions/npcships.ini"));
            t.factions = parse_faction_ships(read("missions/faction_prop.ini"));
            t.classes = parse_ship_classes(read("missions/shipclasses.ini"));
        } catch (const std::exception& e) {
            SDL_Log("traffic data: %s", e.what());
        }
    }
    const EncounterDef* encounter_def(std::string_view name) {
        auto key = to_lower(name);
        auto it = traffic.encounters.find(key);
        if (it == traffic.encounters.end()) {
            std::optional<EncounterDef> d;
            std::string file = "missions/encounters/" + key + ".ini";
            try {
                if (vfs->exists(file)) d = parse_encounter(parse_ini(vfs->read(file)));
            } catch (const std::exception& e) {
                SDL_Log("encounter %s: %s", file.c_str(), e.what());
            }
            it = traffic.encounters.emplace(key, std::move(d)).first;
        }
        return it->second ? &*it->second : nullptr;
    }
    // A random point inside a zone (its centre when none is found).
    DVec3 point_in_zone(const PopZone& z) {
        std::uniform_real_distribution<double> u(-1, 1);
        double ext = std::max({z.size[0], z.size[1], z.size[2]});
        for (int i = 0; i < 30; ++i) {
            DVec3 p{z.pos[0] + u(traffic_rng) * ext, z.pos[1] + u(traffic_rng) * ext, z.pos[2] + u(traffic_rng) * ext};
            if (z.contains(static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z))) return p;
        }
        return {z.pos[0], z.pos[1], z.pos[2]};
    }
    static MsnCommand order(std::string name, std::vector<std::string> args) {
        MsnCommand c;
        c.name = std::move(name);
        for (auto& a : args) {
            IniValue v;
            v.s = a;
            c.args.push_back(v);
        }
        return c;
    }
    // The next leg for a traffic leader: wander to another point of its zone, or for
    // traders, to a base to dock at (and leave).
    void give_traffic_orders(NpcShip& n) {
        auto& zones = traffic.pop->zones();
        if (n.pop_zone < 0 || n.pop_zone >= static_cast<int>(zones.size())) return;
        auto& z = zones[n.pop_zone];
        n.orders.clear();
        n.order_step = 0; n.order_fought = 0;
        n.order_time = 0;
        if (iequals(n.pop_behavior, "trade") && rend) {
            // The nearest dockable base.
            const SystemObject* best = nullptr;
            double bd = 0;
            for (auto& o : rend->system().objects) {
                if (o.base.empty()) continue;
                double d = (DVec3{o.pos.x, o.pos.y, o.pos.z} - n.ship.pos).length();
                if (!best || d < bd) { best = &o; bd = d; }
            }
            if (best && bd < 30000) {
                n.orders.push_back(order("Dock", {best->nickname}));
                return;
            }
        }
        DVec3 p = point_in_zone(z);
        char buf[3][32];
        std::snprintf(buf[0], sizeof buf[0], "%.0f", p.x);
        std::snprintf(buf[1], sizeof buf[1], "%.0f", p.y);
        std::snprintf(buf[2], sizeof buf[2], "%.0f", p.z);
        n.orders.push_back(order("GotoVec", {"goto_cruise", buf[0], buf[1], buf[2], "300"}));
    }
    void update_music() {
        if (!mixer || !vfs || !universe || !rend) return;
        auto& m = music;
        if (!m.loaded) {
            m.loaded = true;
            try {
                for (const char* f : {"audio/music.ini", "audio/ambience_sounds.ini", "audio/gf_sounds.ini", "audio/sounds.ini",
                                      "audio/story_sounds.ini", "audio/engine_sounds.ini", "audio/interface_sounds.ini"})
                    if (vfs->exists(f)) m.db.add(parse_ini(vfs->read(f)));
            } catch (const std::exception& e) {
                SDL_Log("music list: %s", e.what());
            }
        }
        const std::string& sys = rend->system().nickname;
        if (sys != m.system) {
            m.system = sys;
            m.tracks = {};
            m.decoded.clear();
            m.mood = game::MusicMood::Space;
            std::string file = universe->system_file(sys);
            try {
                if (!file.empty() && vfs->exists(file)) m.tracks = parse_system_music(parse_ini(vfs->read(file)));
            } catch (const std::exception& e) {
                SDL_Log("music: %s", e.what());
            }
        }
        // The mood from the nearest enemy and the last shots.
        game::MusicInput in;
        in.since_combat = m.since_combat;
        for (auto& n : npcs)
            if (n.hostile && n.mesh) in.nearest_hostile = std::min(in.nearest_hostile, (n.ship.pos - ship.pos).length());
        // Docked: the room's own music and ambience. A room without music keeps what plays.
        const RoomInfo* info = nullptr;
        if (docked() && !iequals(room.base, player.base)) room.load_base(*vfs, player.base);
        if (docked() && room.rooms) {
            info = room.rooms->room(room_view_name());
            if (!info) info = room.rooms->room(room.rooms->start_room);  // as the room view falls back
        }
        std::string want = m.playing;
        const char* what = "room";
        if (!docked()) {
            m.mood = game::choose_mood(in, m.mood);
            // A motif played once gives the mood track back when it has run out.
            if (m.mission.once && !m.mission.motif.empty() && iequals(m.playing, m.mission.motif) && m.handle &&
                !mixer->playing(m.handle))
                m.mission.motif.clear();
            want = game::music_track(m.mission, m.tracks, m.mood);
            what = !m.mission.motif.empty() ? "mission" : m.mood == game::MusicMood::Battle ? "battle" : m.mood == game::MusicMood::Danger ? "danger" : "space";
        } else {
            m.mood = game::MusicMood::Space;
            if (info && !info->music.empty()) want = info->music;
        }
        const std::string& amb = info ? info->ambient : std::string();
        if (!iequals(amb, m.ambient)) {
            if (m.ambient_handle) mixer->fade(m.ambient_handle, 0, 1.f, true);
            m.ambient_handle = 0;
            m.ambient = amb;
            const SoundDef* d = amb.empty() ? nullptr : m.db.find(amb);
            if (auto snd = d ? sound(*d) : nullptr) {
                m.ambient_handle = mixer->play(snd, 0, true);
                mixer->fade(m.ambient_handle, d->gain(), 1.f);
                SDL_Log("ambience: room loop (%.0f s)", snd->seconds());
            }
        }
        if (iequals(want, m.playing)) return;
        // Cross-fade: the old track fades out while the new one fades in.
        float fade = std::max(0.05f, m.mission.fade);
        if (m.handle) mixer->fade(m.handle, 0, fade, true);
        m.handle = 0;
        m.playing = want;
        const SoundDef* d = want.empty() ? nullptr : m.db.find(want);
        auto snd = d ? sound(*d) : nullptr;
        if (!snd) return;
        bool once = !m.mission.motif.empty() && iequals(want, m.mission.motif) && m.mission.once;
        m.handle = mixer->play(snd, 0, !once);
        mixer->fade(m.handle, d->gain(), fade);
        SDL_Log("music: %s track (%.0f s)", what, snd->seconds());
    }
    // Cutscene sound: each START_SOUND plays its SOUND entity's sound once (or looping), at
    // the volume of its list and the entity's attenuation. Sounds are decoded when the scene
    // starts, so playback does not wait on a decoder.
    void update_scene_sound(float dt) {
        if (!mixer || !vfs) return;
        auto& m = music;
        const ThnScript* now = room.scene.get();
        if (now != m.scene) {
            for (auto& ss : m.scene_sounds)
                if (ss.loop) mixer->fade(ss.handle, 0, 0.5f, true);
            m.scene_sounds.clear();
            m.scene = now;
            if (now) {
                int found = 0, entities = 0;
                for (auto& e : now->entities) {
                    if (e.type != "SOUND" || e.template_name.empty()) continue;
                    ++entities;
                    if (const SoundDef* d = m.db.find(e.template_name); d && sound(*d)) ++found;
                }
                SDL_Log("scene sound: %d of %d sounds ready", found, entities);
            }
        }
        for (auto& c : room.sound_cues) {
            const SoundDef* d = m.db.find(c.sound);
            auto snd = d ? sound(*d) : nullptr;
            if (!snd) continue;
            float gain = d->gain() * std::pow(10.f, c.attenuation / 20.f);
            m.scene_sounds.push_back({mixer->play(snd, gain, c.loop), c.duration, c.loop});
        }
        room.sound_cues.clear();
        for (auto& ss : m.scene_sounds) {
            if (!ss.loop || ss.left <= 0) continue;
            ss.left -= dt;
            if (ss.left <= 0) mixer->fade(ss.handle, 0, 0.25f, true);
        }
        std::erase_if(m.scene_sounds, [this](const Music::SceneSound& ss) { return !mixer->playing(ss.handle); });
    }
    // A one-shot sound at a place in space, as loud as its distance to the player allows.
    void play_at(const std::string& nickname, DVec3 pos) {
        if (!mixer || !vfs || docked()) return;
        const SoundDef* d = music.db.find(nickname);
        if (!d) return;
        float g = d->gain() * d->gain_at(static_cast<float>((pos - ship.pos).length()));
        if (g < 0.01f) return;
        if (auto snd = sound(*d)) {
            mixer->play(snd, g, false);
            ++space_sounds;
        }
    }
    int space_sounds = 0;  // one-shot sounds played in space (reported by screenshot runs)
    void play_here(const std::string& nickname) { play_at(nickname, ship.pos); }

    // The player's engine and shield: the engine hum loops in space, cruise starts, runs and
    // stops with its own sounds, and the shield sounds as it collapses and comes back.
    struct ShipSound {
        game::Mixer::Handle rumble = 0, cruise = 0;
        bool cruising = false, charging = false, shield_down = false;
    } ship_sound;
    void update_ship_sound() {
        if (!mixer || !vfs) return;
        auto& ss = ship_sound;
        auto loop = [&](game::Mixer::Handle& h, const std::string& nick, bool on) {
            if (!on || nick.empty()) {
                if (h) mixer->fade(h, 0, 0.3f, true);
                h = 0;
                return;
            }
            if (h && mixer->playing(h)) return;
            const SoundDef* d = music.db.find(nick);
            auto snd = d ? sound(*d) : nullptr;
            if (!snd) return;
            h = mixer->play(snd, 0, true);
            mixer->fade(h, d->gain(), 0.3f);
        };
        bool in_space = !docked() && body.alive();
        const auto& st = ship;
        bool charging = in_space && st.cruise_charge > 0 && !st.cruising;
        bool cruising = in_space && st.cruising;
        if (engine) {
            loop(ss.rumble, engine->rumble_sound, in_space);
            if (charging && !ss.charging) play_here(engine->cruise_start_sound);
            if (ss.cruising && !cruising && in_space) play_here(engine->cruise_stop_sound);
            loop(ss.cruise, engine->cruise_loop_sound, cruising);
        }
        ss.charging = charging;
        ss.cruising = cruising;
        bool down = in_space && body.shield_arch && body.shield_offline > 0;
        if (body.shield_arch && in_space && down != ss.shield_down)
            play_here(down ? body.shield_arch->collapse_sound : body.shield_arch->rebuilt_sound);
        ss.shield_down = down;
    }
    // Other ships' engines: the nearest few within their hum's range loop it, as loud as the
    // distance allows. Hums of ships that are gone or out of range fade out.
    struct NpcHum { int id; game::Mixer::Handle handle; };
    std::vector<NpcHum> npc_hums;
    static constexpr std::size_t kMaxNpcHums = 6;
    int npc_hums_started = 0;  // reported by screenshot runs
    void update_npc_hum() {
        if (!mixer || !vfs) return;
        struct Near { const NpcShip* n; const SoundDef* d; float dist; };
        std::vector<Near> near;
        if (!docked())
            for (auto& n : npcs) {
                if (!n.mesh || !n.body.alive() || n.cloaked || !n.engine || n.engine->rumble_sound.empty()) continue;
                const SoundDef* d = music.db.find(n.engine->rumble_sound);
                if (!d) continue;
                float dist = static_cast<float>((n.ship.pos - ship.pos).length());
                if (d->gain_at(dist) * d->gain() >= 0.01f) near.push_back({&n, d, dist});
            }
        std::sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.dist < b.dist; });
        if (near.size() > kMaxNpcHums) near.resize(kMaxNpcHums);
        std::erase_if(npc_hums, [&](const NpcHum& h) {
            bool keep = std::any_of(near.begin(), near.end(), [&](const Near& x) { return x.n->body.id == h.id; });
            if (!keep) mixer->fade(h.handle, 0, 0.5f, true);
            return !keep;
        });
        for (auto& x : near) {
            float g = x.d->gain() * x.d->gain_at(x.dist);
            auto it = std::find_if(npc_hums.begin(), npc_hums.end(), [&](const NpcHum& h) { return h.id == x.n->body.id; });
            if (it != npc_hums.end()) {
                mixer->set_gain(it->handle, g);
                continue;
            }
            if (auto snd = sound(*x.d)) {
                auto h = mixer->play(snd, 0, true);
                mixer->fade(h, g, 0.5f);
                npc_hums.push_back({x.n->body.id, h});
                ++npc_hums_started;
            }
        }
    }
    // A sound file decoded once and kept (music, ambience, scene sounds).
    std::shared_ptr<Sound> sound(const SoundDef& d) {
        auto& snd = music.decoded[to_lower(d.nickname)];
        if (!snd) {
            std::string path = CharacterData::normal_path(d.file);
            try {
                if (vfs->exists(path)) snd = std::make_shared<Sound>(decode_wav(vfs->read(path)));
            } catch (const std::exception& e) {
                SDL_Log("sound %s: %s", d.nickname.c_str(), e.what());
            }
        }
        return snd;
    }
    void update_traffic(float dt) {
        if (!vfs || !universe || !rend || !db) return;
        auto& t = traffic;
        const std::string& sys = rend->system().nickname;
        if (t.system != sys) {
            if (!t.loaded) load_traffic_data();
            t.system = sys;
            t.pop.reset();
            std::string file = universe->system_file(sys);
            try {
                if (!file.empty())
                    t.pop.emplace(parse_pop_zones(parse_ini(vfs->read(file))), t.archs, t.factions, t.classes,
                                  [this](std::string_view n) { return encounter_def(n); }, 1234u + static_cast<std::uint32_t>(sys.size()));
            } catch (const std::exception& e) {
                SDL_Log("traffic zones of %s: %s", sys.c_str(), e.what());
            }
        }
        if (!t.pop) return;
        auto& pop = *t.pop;
        // Gone: destroyed, docked, or left far behind.
        for (auto& n : npcs) {
            if (n.pop_zone < 0) continue;
            bool far = (n.ship.pos - ship.pos).length() > 14000;
            if (!n.body.alive() || far) {
                pop.ship_gone(static_cast<std::size_t>(n.pop_zone), n.pop_arch);
                n.pop_zone = -1;
                if (far) {
                    n.mesh = {};
                    n.body.hull = 0;
                    n.docked_away = true;  // just out of the scene, no explosion
                    npc_left(n);
                }
            } else if (n.pop_leader && n.order_step >= n.orders.size()) {
                give_traffic_orders(n);
            }
        }
        // Traffic that is gone leaves the list (its explosion and wreckage live on their own).
        std::erase_if(npcs, [](const NpcShip& n) {
            return n.pop_zone < 0 && !n.body.alive() && !n.mesh && n.mission_name.rfind("~traffic", 0) == 0;
        });
        pop.set_enabled(traffic_on && (!mission || mission->random_pop));
        if (mission)
            for (auto& b : mission->pop_blocks) pop.block_sphere(b.c, b.r, true);
        if (docked()) return;
        for (auto& s : pop.update(dt, ship.pos)) {
            std::string leader;
            std::uniform_real_distribution<float> yaw(0, 6.2831853f);
            Quat q = Quat::axis_angle({0, 1, 0}, yaw(traffic_rng));
            for (std::size_t i = 0; i < s.ships.size(); ++i) {
                const NpcShipArch* a = s.ships[i];
                const ShipArchetype* sa = db->ship(a->ship_archetype);
                if (!sa) continue;
                const Loadout* lo = db->loadout(a->loadout);
                const Pilot* pilot = pilots && !a->pilot.empty() ? pilots->pilot(a->pilot) : nullptr;
                bool hostile = factions && attitude_of(player.rep_with(s.faction)) == Attitude::Hostile;
                std::string name = a->nickname;
                if (factions && strings)
                    if (auto* f = factions->faction(s.faction)) name = strings->name(f->ids_short_name ? f->ids_short_name : f->ids_name, name);
                Vec3 off{-60.f * static_cast<float>(i), 0, 60.f * static_cast<float>(i)};
                DVec3 pos = s.pos + game::to_d(q.rotate(off));
                auto& n = spawn_npc(*db, *vfs, *rend, *sa, lo, pilot, name, pos, q, hostile);
                n.pop_zone = static_cast<int>(s.zone);
                n.pop_arch = a;
                n.faction = s.faction;
                n.pop_behavior = s.behavior;
                n.mission_name = "~traffic" + std::to_string(++t.serial);
                if (leader.empty()) {
                    leader = n.mission_name;
                    n.pop_leader = true;
                    give_traffic_orders(n);
                } else {
                    n.orders = {order("Follow", {leader, "0", std::to_string(off.x), "0", std::to_string(off.z)})};
                }
            }
        }
    }

    // ---- story missions
    // An offer is open while the mission waits for it to be accepted (a trigger left waiting
    // on a refusal after the player said yes does not keep it open).
    bool offer_open() const {
        if (!mission || !mission->runner) return false;
        for (auto& c : mission->runner->waiting_on("MsnResponse"))
            if (iequals(c.arg(0), "accept")) return true;
        return false;
    }
    // The queued cutscene for the room the player is in, if any.
    const Mission::Rtc* room_rtc() const {
        if (!mission || !docked()) return nullptr;
        for (auto& r : mission->rtcs)
            if (iequals(r.def.base, player.base) && iequals(r.def.room, room_view_name()) && (!r.played || r.repeatable)) return &r;
        return nullptr;
    }
    // The offer text: from the offer scene in this room, else the last SetOffer.
    std::string offer_text() const {
        if (auto* r = room_rtc(); r && r->def.mission_text_id && strings) {
            auto id = static_cast<std::uint32_t>(r->def.mission_text_id);
            if (auto t = strings->infocard(id)) return rdl_to_text(*t);
            return strings->name(id, "");
        }
        return mission ? mission->offer : std::string();
    }
    // The room the player stands in, as missions name it ("Bar", "Cityscape").
    std::string mission_room() const {
        std::string r = docked() ? room_view_name() : std::string();
        if (auto u = r.rfind('_'); u != std::string::npos) r = r.substr(u + 1);
        return r;
    }
    // Who the mission waits for the player to talk to here (mission character nicknames).
    std::vector<std::string> talk_partners() const {
        std::vector<std::string> out;
        if (!mission || !mission->runner || !docked()) return out;
        for (auto& c : mission->runner->waiting_on("CharSelect"))
            if (iequals(c.arg(1), mission_room()) && iequals(c.arg(2), player.base) &&
                std::find_if(out.begin(), out.end(), [&](auto& o) { return iequals(o, c.arg(0)); }) == out.end())
                out.push_back(c.arg(0));
        return out;
    }
    std::string talk_partner_name(const std::string& who) const {
        if (mission)
            if (auto* npc = mission->script.npc(who)) return npc_display_name(npc);
        return who;
    }
    // Talks to the first person the mission waits for here, as clicking them in the room.
    void talk() {
        auto who = talk_partners();
        if (who.empty()) return;
        mission->runner->event({game::MissionEvent::Type::CharSelect, who.front(), mission_room(), player.base});
    }
    bool popup_open() const { return mission && mission->popup.has_value(); }
    // Closes the mission's message box with its first button, as the player clicking it.
    void close_popup() {
        if (!popup_open()) return;
        std::string button = mission->popup->buttons.front();
        mission->popup.reset();
        if (mission->runner) mission->runner->event({game::MissionEvent::Type::PopUpDialog, button, "", ""});
    }
    std::string popup_title() const {
        if (!popup_open() || !strings) return {};
        return strings->name(mission->popup->title, "");
    }
    std::string popup_text() const {
        if (!popup_open() || !strings) return {};
        auto id = mission->popup->text;
        if (auto t = strings->infocard(id)) return rdl_to_text(*t);
        return strings->name(id, "");
    }
    void answer_offer(bool accept) {
        if (!offer_open()) return;
        mission->runner->event({game::MissionEvent::Type::MsnResponse, accept ? "accept" : "reject", "", ""});
    }
    struct MissionView : game::MissionWorld {
        const FlightSession& fs;
        std::string sys;
        MissionView(const FlightSession& f, std::string s) : fs(f), sys(std::move(s)) {}
        std::string system() const override { return sys; }
        bool in_space() const override { return !fs.docked(); }
        std::string base() const override { return fs.docked() ? fs.player.base : std::string(); }
        const NpcShip* npc(std::string_view o) const {
            for (auto& n : fs.npcs)
                if (n.body.alive() && iequals(n.mission_name, o)) return &n;
            return nullptr;
        }
        std::optional<DVec3> position(std::string_view o) const override { return fs.where(o); }
        std::string room() const override { return fs.mission_room(); }
        std::vector<DVec3> positions_of(std::string_view label) const override {
            std::vector<DVec3> out;
            if (!fs.mission) return out;
            for (auto& n : fs.npcs) {
                if (!n.body.alive() || n.mission_name.empty()) continue;
                bool in = iequals(n.mission_name, label);
                for (auto& l : n.names) in = in || iequals(l, label);
                if (in) out.push_back(n.ship.pos);
            }
            return out;
        }
        std::optional<DVec3> axis(std::string_view o) const override {
            const SystemObject* so = nullptr;
            for (auto& m : fs.msn_solars)
                if (fs.solar_here(m) && m.alive() && iequals(m.nickname, o)) so = &m.obj;
            if (!so && fs.rend) so = game::find_object(fs.rend->system(), o);
            if (!so) return std::nullopt;
            Mat4 r = Mat4::euler_deg(so->rotate_deg);
            return DVec3{r.at(0, 2), r.at(1, 2), r.at(2, 2)};
        }
        bool in_tradelane(std::string_view o) const override {
            if (iequals(o, "Player")) return fs.nav == Nav::Lane;
            for (auto& n : fs.npcs)
                if (n.body.alive() && iequals(n.mission_name, o)) return n.lane.has_value();
            return false;
        }
        float health(std::string_view o) const override {
            if (iequals(o, "Player")) return fs.body.hull / std::max(1.f, fs.body.max_hull);
            if (auto* n = npc(o)) return n->body.hull / std::max(1.f, n->body.max_hull);
            return 0;
        }
    };

    bool start_mission(const Vfs& vfs, const std::string& name) {
        std::string dir = "missions/" + to_lower(name) + "/";
        std::string file = dir + to_lower(name) + ".ini";
        if (!vfs.exists(file)) {
            SDL_Log("no mission script %s", file.c_str());
            return false;
        }
        auto m = std::make_unique<Mission>();
        m->script = parse_mission(parse_ini(vfs.read(file)));
        for (const std::string& f : {m->script.npc_ship_file, std::string("missions/npcships.ini")}) {
            std::string path = to_lower(f);
            std::replace(path.begin(), path.end(), '\\', '/');
            if (!path.empty() && vfs.exists(path))
                for (auto& a : parse_npc_ship_archs(parse_ini(vfs.read(path)))) m->archs.push_back(std::move(a));
        }
        if (vfs.exists("missions/formations.ini")) m->shapes = parse_formations(parse_ini(vfs.read("missions/formations.ini")));
        m->name = name;
        mission = std::move(m);
        dock_rules = {};
        enemy_clamp = -1;
        rpop_clamp = false;
        marked.clear();
        music.mission = {};
        mission->runner.emplace(mission->script);
        vibes.clear();
        mission->runner->start();
        SDL_Log("mission %s: %zu triggers", name.c_str(), mission->script.triggers.size());
        return true;
    }

    // Actions that only change what the mission shows or queues (objective, waypoint, log,
    // offer, cutscenes). They are logged so a save can replay them.
    bool apply_state_action(Mission& m, const MsnCommand& a) {
        if (iequals(a.name, "SetNNObj")) {
            // ids, text | navmarker, system, name, text, x, y, z | rep_inst, ..., object
            // A second argument OBJECTIVE_HISTORY only writes to the mission log: the
            // current objective stays.
            if (iequals(a.arg(1), "OBJECTIVE_HISTORY")) {
                if (!m.objective.empty() && (m.history.empty() || m.history.back() != m.objective)) m.history.push_back(m.objective);
                return true;
            }
            if (iequals(a.arg(0), "null")) {
                m.objective.clear();
                m.waypoint.reset();
            }
            for (auto& o : m.script.objectives) {
                if (!iequals(o.nickname, a.arg(0)) || !iequals(o.type.name, "type") || o.type.args.empty()) continue;
                auto ids = [&](std::size_t i) {
                    return strings ? strings->name(static_cast<std::uint32_t>(o.type.num(i)), o.nickname) : o.nickname;
                };
                if (iequals(o.type.arg(0), "ids")) {
                    m.objective = ids(1);
                    m.waypoint.reset();
                } else if (iequals(o.type.arg(0), "navmarker") || iequals(o.type.arg(0), "rep_inst")) {
                    // navmarker = system, name ids, text ids, x, y, z; rep_inst = system, ids, count,
                    // x, y, z, object: the object (a jump gate, say) can lead to the named system,
                    // so it is looked for here first.
                    bool rep = iequals(o.type.arg(0), "rep_inst");
                    m.objective = ids(rep ? 2 : 3);
                    Mission::Waypoint wp{o.type.arg(1), o.type.args.size() > 7 ? o.type.arg(7) : std::string(), ids(2),
                                         DVec3{o.type.num(4), o.type.num(5), o.type.num(6)}};
                    if (rep && !wp.object.empty() && rend && game::find_object(rend->system(), wp.object)) wp.system = rend->system().nickname;
                    // A navmarker at 0, 0, 0 marks no place ("defend yourselves"): text only.
                    if (wp.object.empty() && o.type.num(4) == 0 && o.type.num(5) == 0 && o.type.num(6) == 0) m.waypoint.reset();
                    else m.waypoint = wp;
                }
            }
        } else if (iequals(a.name, "NNPath")) {
            // NNPath = name ids, text ids, object, system: a waypoint at an object.
            std::string label = strings ? strings->name(static_cast<std::uint32_t>(a.num(0)), a.arg(2)) : a.arg(2);
            m.waypoint = Mission::Waypoint{a.arg(3), a.arg(2), label, std::nullopt};
        } else if (iequals(a.name, "NNIds")) {
            if (iequals(a.arg(1), "HISTORY") && strings)
                if (auto t = strings->infocard(static_cast<std::uint32_t>(a.num(0))))
                    m.history.push_back(rdl_to_text(*t));
        } else if (iequals(a.name, "SetTitle") || iequals(a.name, "SetOffer")) {
            std::string text;
            if (strings) {
                auto id = static_cast<std::uint32_t>(a.num(0));
                if (auto t = strings->infocard(id)) text = rdl_to_text(*t);
                else text = strings->name(id, "");
            }
            (iequals(a.name, "SetTitle") ? m.title : m.offer) = text;
        } else if (iequals(a.name, "AddRTC")) {
            Mission::Rtc rtc{a.arg(0), {}, iequals(a.arg(1), "repeatable")};
            std::string path = to_lower(a.arg(0));
            std::replace(path.begin(), path.end(), '\\', '/');
            path.erase(std::unique(path.begin(), path.end(), [](char x, char y) { return x == '/' && y == '/'; }), path.end());
            if (!path.empty() && path[0] == '/') path.erase(0, 1);
            try {
                if (vfs && vfs->exists(path)) rtc.def = parse_rtc(parse_ini(vfs->read(path)));
            } catch (const std::exception& e) {
                SDL_Log("mission: cutscene %s: %s", path.c_str(), e.what());
            }
            m.rtcs.push_back(std::move(rtc));
        } else if (iequals(a.name, "RemoveRTC")) {
            std::erase_if(m.rtcs, [&](const Mission::Rtc& r) { return iequals(r.path, a.arg(0)); });
        } else if (iequals(a.name, "RandomPopSphere")) {
            // x, y, z, radius, on | off
            DVec3 c{a.num(0), a.num(1), a.num(2)};
            double r = a.num(3);
            std::erase_if(m.pop_blocks, [&](const Mission::PopBlock& b) { return (b.c - c).length() < 1 && std::abs(b.r - r) < 1; });
            if (iequals(a.arg(4), "off")) m.pop_blocks.push_back({c, r});
        } else if (iequals(a.name, "RandomPop")) {
            m.random_pop = !iequals(a.arg(0), "false");
        } else {
            return false;
        }
        return true;
    }

    // The mission's progress as a save section: trigger states and the state actions so far.
    std::string mission_section() const {
        if (!mission || !mission->runner) return {};
        auto& m = *mission;
        auto p = m.runner->progress();
        std::string out = "[Mission]\nname = " + m.name + "\noutcome = " + std::to_string(p.outcome) + "\n";
        for (auto& n : p.active) out += "active = " + n + "\n";
        for (auto& [n, c] : p.fired) out += "fired = " + n + ", " + std::to_string(c) + "\n";
        for (auto& a : m.state_log) {
            out += "act = " + a.name;
            for (std::size_t i = 0; i < a.args.size(); ++i) out += ", " + a.arg(i);
            out += "\n";
        }
        return out;
    }
    // Starts the mission named in a save section and puts its progress back.
    bool restore_mission(const Vfs& v, const IniSection& sec) {
        auto name = sec.find("name");
        if (!name || name->values.empty() || !start_mission(v, name->values[0].as_string())) return false;
        game::MissionRunner::Progress p;
        if (auto o = sec.find("outcome"); o && !o->values.empty()) p.outcome = o->values[0].as_int();
        for (auto* e : sec.find_all("active"))
            if (!e->values.empty()) p.active.push_back(e->values[0].as_string());
        for (auto* e : sec.find_all("fired"))
            if (e->values.size() >= 2) p.fired.emplace_back(e->values[0].as_string(), e->values[1].as_int());
        mission->runner->restore(p);
        for (auto* e : sec.find_all("act")) {
            if (e->values.empty()) continue;
            MsnCommand a;
            a.name = e->values[0].as_string();
            a.args.assign(e->values.begin() + 1, e->values.end());
            if (apply_state_action(*mission, a)) mission->state_log.push_back(a);
        }
        SDL_Log("mission %s restored: %zu triggers active", mission->name.c_str(), p.active.size());
        return true;
    }

    std::string npc_display_name(const MsnNpcDef* npc) const {
        if (npc && npc->individual_name && strings) return strings->name(static_cast<std::uint32_t>(npc->individual_name), npc->nickname);
        return npc ? npc->nickname : std::string();
    }

    // SpawnFormation = formation [, x, y, z [, w, x, y, z]]: its ships in their slots, the
    // first one leading and the others following it.
    void mission_spawn_formation(const MsnCommand& a) {
        auto& m = *mission;
        const MsnFormationDef* f = nullptr;
        for (auto& d : m.script.formations)
            if (iequals(d.nickname, a.arg(0))) f = &d;
        if (!f) {  // a lone ship spawned this way (SpawnFormation = cruiser3 in M04)
            if (m.script.ship(a.arg(0))) {
                std::optional<DVec3> at;
                if (a.args.size() >= 4) at = DVec3{a.num(1), a.num(2), a.num(3)};
                mission_spawn(a.arg(0), at);
            }
            return;
        }
        const FormationShape* shape = nullptr;
        for (auto& sh : m.shapes)
            if (iequals(sh.nickname, f->formation)) shape = &sh;
        DVec3 pos{f->position[0], f->position[1], f->position[2]};
        Quat q = Quat{f->orientation[0], f->orientation[1], f->orientation[2], f->orientation[3]}.normalized();
        if (auto r = rel_spot(f->rel_pos)) {
            pos = r->first;
            q = r->second;
        }
        if (a.args.size() >= 4) pos = {a.num(1), a.num(2), a.num(3)};
        if (a.args.size() >= 8) q = Quat{a.num(4), a.num(5), a.num(6), a.num(7)}.normalized();
        std::string leader;
        for (std::size_t i = 0; i < f->ships.size(); ++i) {
            Vec3 slot = shape && i < shape->slots.size() ? Vec3{shape->slots[i][0], shape->slots[i][1], shape->slots[i][2]}
                                                         : Vec3{(i % 2 ? -1.f : 1.f) * 30.f * ((i + 1) / 2), 0, 30.f * ((i + 1) / 2)};
            std::size_t before = npcs.size();
            mission_spawn(f->ships[i], pos + game::to_d(q.rotate(slot)), q);
            if (npcs.size() == before) continue;
            if (leader.empty()) {
                leader = f->ships[i];
            } else {
                MsnCommand follow;
                follow.name = "Follow";
                for (const std::string& v : {leader, std::string("0")}) {
                    IniValue iv;
                    iv.s = v;
                    follow.args.push_back(iv);
                }
                for (float c : {slot.x, slot.y, slot.z}) {
                    IniValue iv;
                    iv.type = IniValue::Type::Float;
                    iv.f = c;
                    follow.args.push_back(iv);
                }
                npcs.back().orders = {follow};
            }
        }
    }

    // rel_pos: the spot that far from the object at that angle around its heading, facing it.
    std::optional<std::pair<DVec3, Quat>> rel_spot(const MsnRelPos& r) const {
        if (r.object.empty()) return std::nullopt;
        DVec3 anchor;
        Quat heading{};
        if (iequals(r.object, "Player")) {
            anchor = ship.pos;
            heading = ship.orient;
        } else if (auto p = where(r.object)) {
            anchor = *p;
        } else {
            return std::nullopt;
        }
        Quat turn = Quat::axis_angle({0, 1, 0}, r.angle * 3.14159265f / 180.f);
        Vec3 dir = (heading * turn).rotate({0, 0, -1});
        DVec3 spot = anchor + game::to_d(dir) * static_cast<double>(r.distance);
        return std::pair{spot, Quat::look(Vec3{-dir.x, -dir.y, -dir.z}, heading.rotate({0, 1, 0}))};
    }

    void mission_spawn(const std::string& name, std::optional<DVec3> at = std::nullopt, std::optional<Quat> facing = std::nullopt) {
        auto& m = *mission;
        const MsnShipDef* def = m.script.ship(name);
        const MsnNpcDef* npc = def ? m.script.npc(def->npc) : nullptr;
        const NpcShipArch* arch = nullptr;
        if (npc)
            for (auto& a : m.archs)
                if (iequals(a.nickname, npc->ship_arch)) arch = &a;
        const ShipArchetype* sa = arch && db ? db->ship(arch->ship_archetype) : nullptr;
        if (!def || !sa || !rend || !vfs) {
            SDL_Log("mission: cannot spawn %s", name.c_str());
            return;
        }
        const Loadout* lo = db->loadout(arch->loadout);
        const Pilot* pilot = pilots && !arch->pilot.empty() ? pilots->pilot(arch->pilot) : nullptr;
        bool hostile = factions && !npc->affiliation.empty() && attitude_of(player.rep_with(npc->affiliation)) == Attitude::Hostile;
        DVec3 pos = at ? *at : DVec3{def->position[0], def->position[1], def->position[2]};
        Quat q = facing ? *facing : Quat{def->orientation[0], def->orientation[1], def->orientation[2], def->orientation[3]};
        if (!at)
            if (auto r = rel_spot(def->rel_pos)) {
                pos = r->first;
                if (!facing) q = r->second;
            }
        // arrival_obj = base: it launches from there, just in front of the base.
        if (!at && !def->arrival_obj.empty())
            if (auto* o = game::find_object(rend->system(), def->arrival_obj)) {
                auto sp = game::exit_point(*o, 150.f);
                pos = sp.pos;
                if (!facing) q = sp.orient;
            }
        auto& n = spawn_npc(*db, *vfs, *rend, *sa, lo, pilot, npc_display_name(npc), pos, q.normalized(), hostile);
        n.mission_name = def->nickname;
        n.faction = npc->affiliation;
        n.names = {def->nickname};
        for (auto& l : def->labels) n.names.push_back(l);
        m.runner->ship_spawned(def->nickname);
    }

    // The [MsnSolar] (of this or an earlier mission) that carries a base, if any.
    // A base aboard a mission ship (the Osiris): brings that ship in from this mission or a
    // story mission next to it (M10 moves the player aboard M11's Osiris; M12 begins aboard
    // the one M11 brings). True when the base is there now.
    bool bring_base_ship(std::string_view base) {
        if (!mission || !vfs || !rend) return false;
        auto here = [&] {
            for (auto& m : msn_solars)
                if (solar_here(m) && iequals(m.obj.base, base)) return true;
            for (auto& o : rend->system().objects)
                if (iequals(o.base, base) || iequals(o.dock_with, base)) return true;
            return false;
        };
        if (here()) return true;
        if (auto solar = solar_with_base(*mission, base); !solar.empty()) {
            spawn_solar(*mission, solar);
            if (here()) return true;
        }
        const auto& order = game::story_missions();
        auto it = std::find_if(order.begin(), order.end(), [&](const std::string& n) { return iequals(n, mission->name); });
        if (it == order.end()) return false;
        for (int d : {1, -1, 2, -2}) {
            auto pos = (it - order.begin()) + d;
            if (pos < 0 || pos >= static_cast<long>(order.size())) continue;
            const std::string& n = order[static_cast<std::size_t>(pos)];
            std::string file = "missions/" + to_lower(n) + "/" + to_lower(n) + ".ini";
            if (!vfs->exists(file)) continue;
            Mission other;
            other.script = parse_mission(parse_ini(vfs->read(file)));
            if (auto solar = solar_with_base(other, base); !solar.empty()) {
                spawn_solar(other, solar);
                if (here()) return true;
            }
        }
        return false;
    }

    std::string solar_with_base(const Mission& m, std::string_view base) const {
        for (auto& s : msn_solars)
            if (iequals(s.obj.base, base)) return s.nickname;
        for (auto& d : m.script.solars)
            if (iequals(d.base, base)) return d.nickname;
        return {};
    }

    // Where a mission begins (see game::mission_start): a base with a station in the
    // system, or aboard an object the mission puts into space; else the system's first base.
    std::optional<Relocation> mission_place(const Mission& m) const {
        if (!universe || !econ) return std::nullopt;
        auto where = game::mission_start(m.script);
        auto station = [&](const std::string& sys, const std::string& base) {
            auto ss = universe->load_system(sys);
            return ss && std::any_of(ss->objects.begin(), ss->objects.end(),
                                     [&](const SystemObject& o) { return iequals(o.base, base); });
        };
        for (auto& pl : where.places) {
            auto* eb = econ->base(pl.base);
            if (!eb || (!where.system.empty() && !iequals(eb->system, where.system))) continue;
            std::string solar;
            for (auto& d : m.script.solars)
                if (iequals(d.base, pl.base) && (d.system.empty() || iequals(d.system, eb->system))) solar = d.nickname;
            for (auto& ms : msn_solars)  // one an earlier mission left in space
                if (solar.empty() && iequals(ms.obj.base, pl.base) && (ms.system.empty() || iequals(ms.system, eb->system)))
                    solar = ms.nickname;
            if (solar.empty() && !station(eb->system, eb->nickname)) continue;
            return Relocation{eb->nickname, pl.room, solar};
        }
        if (!where.system.empty())
            if (auto ss = universe->load_system(where.system))
                for (auto& o : ss->objects)
                    if (!o.base.empty() && econ->base(o.base)) return Relocation{o.base, "", ""};
        return std::nullopt;
    }
    // The next system on the shortest way through jump gates and holes (empty: no way).
    mutable std::unordered_map<std::string, std::vector<std::string>> jump_links;
    const std::vector<std::string>& links_of(const std::string& system) const {
        auto key = to_lower(system);
        if (auto it = jump_links.find(key); it != jump_links.end()) return it->second;
        auto& v = jump_links[key];
        if (universe)
            if (auto ss = universe->load_system(system))
                for (auto& o : ss->objects)
                    if (o.is_jump() && std::find_if(v.begin(), v.end(), [&](const std::string& x) { return iequals(x, o.goto_system); }) == v.end())
                        v.push_back(o.goto_system);
        return v;
    }
    // Whether a waypoint's object is a gate or hole into `here` (one the player has just used).
    mutable std::unordered_map<std::string, std::string> gate_goes;  // "system/object" -> its goto system
    template <class W> bool leads_here(const W& wp, const std::string& here) const {
        if (wp.object.empty()) return false;
        std::string key = to_lower(wp.system + "/" + wp.object);
        auto it = gate_goes.find(key);
        if (it == gate_goes.end()) {
            std::string to;
            if (universe)
                if (auto ss = universe->load_system(wp.system))
                    if (auto* o = game::find_object(*ss, wp.object)) to = o->goto_system;
            it = gate_goes.emplace(key, to).first;
        }
        return iequals(it->second, here);
    }
    std::string next_system_toward(const std::string& from, const std::string& to) const {
        if (iequals(from, to)) return {};
        std::unordered_map<std::string, std::string> first;  // system -> first hop
        std::vector<std::string> queue{from};
        first[to_lower(from)] = "";
        for (std::size_t i = 0; i < queue.size() && queue.size() < 200; ++i)
            for (auto& n : links_of(queue[i])) {
                auto k = to_lower(n);
                if (first.count(k)) continue;
                first[k] = i == 0 ? n : first[to_lower(queue[i])];
                if (iequals(n, to)) return first[k];
                queue.push_back(n);
            }
        return {};
    }
    std::string base_system(std::string_view base) const {
        auto* b = econ ? econ->base(base) : nullptr;
        return b ? b->system : std::string();
    }

    // SpawnSolar: puts a [MsnSolar] into space (once; it stays until the mission ends).
    void spawn_solar(const Mission& m, std::string_view nickname) {
        // Once there, it stays; but one an earlier mission left elsewhere under the same name
        // makes way (M12's Osiris at the Nomad lair, M13's back in St01).
        for (auto& d : m.script.solars)
            if (iequals(d.nickname, nickname))
                std::erase_if(msn_solars, [&](const MissionSolar& s) {
                    return iequals(s.nickname, nickname) &&
                           (s.pos - DVec3{d.position[0], d.position[1], d.position[2]}).length() > 1.0 && !solar_here(s);
                });
        for (auto& s : msn_solars)
            if (iequals(s.nickname, nickname)) return;
        for (auto& d : m.script.solars)
            if (iequals(d.nickname, nickname) && universe && rend) {
                const SolarArchetype* sa = universe->solar(d.archetype);
                if (!sa) return;
                MissionSolar ms;
                ms.nickname = d.nickname;
                ms.name = d.string_id && strings ? strings->name(static_cast<std::uint32_t>(d.string_id), d.nickname) : d.nickname;
                ms.mesh = rend->load_model(sa->model, sa->material_libraries);
                ms.arch = sa;
                ms.pos = {d.position[0], d.position[1], d.position[2]};
                ms.orient = Quat{d.orientation[0], d.orientation[1], d.orientation[2], d.orientation[3]}.normalized();
                ms.obj.nickname = d.nickname;
                ms.obj.archetype = d.archetype;
                ms.obj.base = d.base;
                ms.obj.reputation = d.faction;
                ms.obj.ids_name = d.string_id;
                ms.obj.pos = {d.position[0], d.position[1], d.position[2]};
                ms.obj.rotate_deg = game::euler_degrees(ms.orient);
                ms.system = d.system;
                // Some solars name a system that doesn't fit their spot (one meant for the
                // system the player is in, written down as another): when the spot lies among
                // this system's objects and not among the named one's, it is placed here.
                if (!d.system.empty() && universe && rend && !iequals(d.system, rend->system().nickname)) {
                    auto nearest = [&](const StarSystem& sy) {
                        double best = 1e18;
                        for (auto& o : sy.objects) best = std::min(best, (DVec3{o.pos.x, o.pos.y, o.pos.z} - ms.pos).length());
                        return best;
                    };
                    double here = nearest(rend->system());
                    auto named = universe->load_system(d.system);
                    double there = named ? nearest(*named) : 1e18;
                    if (here < 10000 && there > 2 * here) {
                        SDL_Log("mission: solar %s is placed in %s, not %s", d.nickname.c_str(), rend->system().nickname.c_str(), d.system.c_str());
                        ms.system = rend->system().nickname;
                    }
                }
                ms.faction = d.faction;
                ms.names = {d.nickname};
                for (auto& l : d.labels) ms.names.push_back(l);
                if (mission && mission->runner) mission->runner->ship_spawned(d.nickname);
                if (sa->destructible && sa->hit_pts > 0) {
                    ms.destructible = true;
                    ms.body.id = next_body_id++;
                    ms.body.pos = ms.pos;
                    ms.body.hull = ms.body.max_hull = sa->hit_pts;
                    // Its hit sphere: the model's reach where known (a battleship's solar_radius
                    // would swallow what lies around it), else our estimate from the archetype.
                    float reach = rend && ms.mesh ? rend->model_radius(ms.mesh) : 0.f;
                    ms.body.radius = reach > 0 ? std::max(20.f, reach * 0.8f) : std::max(20.f, sa->solar_radius * 0.3f);
                    if (SDL_getenv("SV_TRACE_HITS")) SDL_Log("solar %s: hit sphere %.0f m", ms.nickname.c_str(), ms.body.radius);
                    if (db)
                        if (const Loadout* lo = db->loadout(d.loadout.empty() ? sa->loadout : d.loadout))
                            for (auto& e : lo->equip)
                                if (const GunArchetype* g = db->gun(e.item)) {
                                    game::Gun gun;
                                    gun.arch = g;
                                    gun.munition = db->munition(g->projectile);
                                    ms.guns.push_back(gun);
                                }
                }
                msn_solars.push_back(std::move(ms));
            }
    }

    // Where a mission object is: the player, a mission ship or a solar in this system.
    std::optional<DVec3> where(std::string_view o) const {
        if (iequals(o, "Player")) return ship.pos;
        for (auto& n : npcs)
            if (n.body.alive() && (iequals(n.mission_name, o) || iequals(n.name, o))) return n.ship.pos;
        for (auto& m : msn_solars)
            if (solar_here(m) && m.alive() && iequals(m.nickname, o)) return m.pos;
        if (rend)
            if (auto* so = game::find_object(rend->system(), o)) return DVec3{so->pos.x, so->pos.y, so->pos.z};
        // A formation's nickname stands for its first ship still flying.
        if (mission)
            for (auto& fm : mission->script.formations)
                if (iequals(fm.nickname, o))
                    for (auto& sh : fm.ships)
                        for (auto& n : npcs)
                            if (n.body.alive() && iequals(n.mission_name, sh)) return n.ship.pos;
        return std::nullopt;
    }

    // Steers toward a point; true once within `range`.
    static bool steer_to(NpcShip& n, DVec3 target, float range, float throttle, bool may_cruise) {
        DVec3 to = target - n.ship.pos;
        double dist = to.length();
        if (dist <= range) {
            n.input.throttle = 0;
            n.input.cruise = false;
            n.input.steer = {};
            return true;
        }
        Vec3 dir{static_cast<float>(to.x / dist), static_cast<float>(to.y / dist), static_cast<float>(to.z / dist)};
        Vec3 local = n.ship.orient.conjugate().rotate(dir);
        n.input.steer = {std::clamp(local.y * 3.f, -1.f, 1.f), std::clamp(-local.x * 3.f, -1.f, 1.f), 0};
        bool facing = -local.z > 0.9f;
        n.input.throttle = facing ? throttle : 0.3f * throttle;
        n.input.cruise = may_cruise && facing && dist > 2500;
        return false;
    }

    // Works the ship's current order. Returns false when there is nothing to do, or a
    // hostile ship is close enough to the player to fight instead.
    bool npc_follow_orders(NpcShip& n, float dt) {
        // A fight close by comes first; warships fight with their turrets on the way. A list
        // with SetPriority = ALWAYS_EXECUTE is flown whatever happens around the ship.
        bool always = false;
        for (std::size_t i = 0; i < n.orders.size() && i <= n.order_step; ++i)
            if (iequals(n.orders[i].name, "SetPriority")) always = iequals(n.orders[i].arg(0), "ALWAYS_EXECUTE");
        // A fight holds up a ship that nothing can destroy (Invulnerable) on its way somewhere
        // for a minute at most; then it carries on (M10: Botzler's run must not end in an
        // endless dogfight).
        bool going = n.order_step < n.orders.size() && iequals(n.orders[n.order_step].name.substr(0, 4), "Goto");
        if (!always && !(going && n.body.hull_floor > 0 && n.order_fought >= 60.f))
            if (auto foe = npc_foe(n); foe && foe->dist < 1500 && !is_warship(n)) {
                n.order_fought += dt;
                return false;
            }
        while (n.order_step < n.orders.size()) {
            const MsnCommand& o = n.orders[n.order_step];
            n.order_time += dt;
            auto next = [&] { ++n.order_step; n.order_time = 0; n.order_sub = 0; n.order_fought = 0; };
            const std::string& k = o.name;
            if (iequals(k, "GotoVec")) {
                // goto type, x, y, z, range, ...
                bool cruise = !iequals(o.arg(0), "goto_no_cruise");
                if (steer_to(n, {o.num(1), o.num(2), o.num(3)}, std::max(50.f, o.num(4, 100)), 1.f, cruise)) { next(); continue; }
                return true;
            }
            if (iequals(k, "GotoSpline")) {
                // goto type, four points, range, ...: the curve through the middle two, the outer
                // two giving its bends (our reading: each leg starts where the last one ended).
                DVec3 p[4];
                for (int i = 0; i < 4; ++i) p[i] = {o.num(1 + 3 * i), o.num(2 + 3 * i), o.num(3 + 3 * i)};
                constexpr int steps = 8;
                while (n.order_sub < steps) {
                    double t = (n.order_sub + 1.0) / steps, t2 = t * t, t3 = t2 * t;
                    DVec3 at = (p[1] * 2 + (p[2] - p[0]) * t + (p[0] * 2 - p[1] * 5 + p[2] * 4 - p[3]) * t2 +
                                (p[1] * 3 - p[0] - p[2] * 3 + p[3]) * t3) * 0.5;
                    bool last = n.order_sub == steps - 1;
                    float range = last ? std::max(50.f, o.num(13, 100)) : 150.f;
                    if (steer_to(n, at, range, 1.f, false)) { ++n.order_sub; continue; }
                    n.input.cruise = !iequals(o.arg(0), "goto_no_cruise") && (p[2] - n.ship.pos).length() > 2500;
                    return true;
                }
                next();
                continue;
            }
            if (iequals(k, "GotoShip")) {
                // goto type, target, range, ...
                auto p = where(o.arg(1));
                if (!p) { next(); continue; }
                bool cruise = !iequals(o.arg(0), "goto_no_cruise");
                if (steer_to(n, *p, std::max(50.f, o.num(2, 200)), 1.f, cruise)) { next(); continue; }
                return true;
            }
            if (iequals(k, "Follow") || iequals(k, "FollowPlayer")) {
                // Follow = target, distance, offset x, y, z: hold that spot beside the leader.
                std::string who = iequals(k, "FollowPlayer") ? std::string("Player") : o.arg(0);
                const game::ShipState* lead = iequals(who, "Player") ? &ship : nullptr;
                for (auto& m : npcs)
                    if (m.body.alive() && iequals(m.mission_name, who)) lead = &m.ship;
                if (!lead) { next(); continue; }
                Vec3 off = iequals(k, "Follow") && o.args.size() >= 5 ? Vec3{o.num(2), o.num(3), o.num(4)} : Vec3{30, 0, 40};
                DVec3 spot = lead->pos + game::to_d(lead->orient.rotate(off));
                if (steer_to(n, spot, 30, 1.f, true)) {  // far behind: cruise to catch up
                    n.ship.orient = lead->orient;
                    n.input.throttle = 0.8f;
                }
                // A leader in cruise takes the wing along into cruise (else it falls behind for
                // good: M09 fails when Ozu is left 3 km back).
                if (lead->vel.length() > 150) {
                    n.input.cruise = true;
                    n.input.throttle = 1.f;
                }
                return true;  // follows until given new orders
            }
            if (iequals(k, "Delay")) {
                if (n.order_time >= o.num(0)) { next(); continue; }
                n.input = {};
                return true;
            }
            if (iequals(k, "Dock")) {
                // Dock = ring, next ring: take the trade lane that way, with its formation.
                if (rend)
                    if (auto* ring = game::find_object(rend->system(), o.arg(0)); ring && ring->is_tradelane()) {
                        DVec3 rp{ring->pos.x, ring->pos.y, ring->pos.z};
                        if (!steer_to(n, rp, 250, 1.f, true)) return true;
                        next();
                        npc_enter_lane(n, *ring, o.arg(1));
                        return true;
                    }
                // Fly to the dock target and leave the scene there.
                auto p = where(o.arg(0));
                if (!p || steer_to(n, *p, 300, 1.f, true)) {
                    n.docked_away = true;
                    npc_left(n);
                    n.mesh = {};
                    n.body.hull = 0;
                    next();
                    continue;
                }
                return true;
            }
            if (iequals(k, "Idle")) {
                n.input = {};
                return true;
            }
            next();  // formation, priority, avoidance, lifetime: nothing to fly yet
        }
        return false;
    }

    // The room the player is in: the one the base screen shows.
    std::string room_view_name() const {
        if (at_dealer) return room_for_tab();
        if (!base_room.empty()) return base_room;
        if (room.rooms && iequals(room.base, player.base)) return room.rooms->start_room;
        return {};  // not loaded yet: the room view shows the start room
    }
    // Back to the base's start room (key 0).
    void leave_dealer() {
        at_dealer = false;
        trade_sel = -1;
        trade_msg.clear();
    }

    // Every live mission ship with this nickname or label.
    template <class F>
    void for_mission_ships(const std::string& name, F f) {
        for (auto& n : npcs) {
            if (n.mission_name.empty()) continue;
            bool match = iequals(n.mission_name, name);
            if (!match && mission)
                if (auto* d = mission->script.ship(n.mission_name))
                    for (auto& l : d->labels) match = match || iequals(l, name);
            // A formation's nickname stands for its ships (GiveObjList = formation, list).
            if (!match && mission)
                for (auto& fm : mission->script.formations)
                    if (iequals(fm.nickname, name))
                        for (auto& sh : fm.ships) match = match || iequals(sh, n.mission_name);
            if (match) f(n);
        }
    }

    // Spoken radio lines: the speaker's voice (mission ship -> its NPC -> voice) says the line,
    // and the call lasts as long as the clip. Without a clip the call keeps its fixed time.
    std::optional<VoiceDb> voices;
    int lines_spoken = 0;  // reported by screenshot runs
    std::string comm_voice(const std::string& source) const {
        if (!mission) return {};
        const auto& sc = mission->script;
        const MsnShipDef* sh = sc.ship(source);
        const MsnNpcDef* npc = sc.npc(sh ? sh->npc : source);
        return npc ? npc->voice : std::string();
    }
    void load_voices() {
        if (voices || !vfs) return;
        voices.emplace();
        for (auto& f : vfs->list(".ini"))
            if (to_lower(f).rfind("audio/voices_", 0) == 0) {
                try {
                    voices->add(parse_ini(vfs->read(f)));
                } catch (const std::exception& e) {
                    SDL_Log("voices %s: %s", f.c_str(), e.what());
                }
            }
    }
    // Plays one line in one voice; its length in seconds, or 0 when the line is not there.
    float say(const std::string& voice, const std::string& line, game::Mixer::Handle* handle = nullptr) {
        if (!mixer || !vfs || voice.empty() || line.empty()) return 0;
        load_voices();
        auto wave = voices->line_wave(*vfs, voice, line);
        if (!wave) return 0;
        try {
            auto snd = std::make_shared<Sound>(decode_wav(*wave));
            float gain = 1;
            if (const Voice* v = voices->voice(voice))
                if (auto it = v->lines.find(to_lower(line)); it != v->lines.end()) gain = std::pow(10.f, it->second.attenuation / 20.f);
            auto h = mixer->play(snd, gain, false);
            if (handle) *handle = h;
            ++lines_spoken;
            return snd->seconds();
        } catch (const std::exception& e) {
            SDL_Log("voice line: %s", e.what());
            return 0;
        }
    }
    void speak(Mission::Comm& c) {
        if (float t = say(c.voice, c.line); t > 0) c.left = std::max(1.f, t + 0.3f);
    }
    // Radio calls made of fragments (docking replies): spoken one after another.
    struct RadioPart { std::string voice, line; };
    std::vector<RadioPart> radio;
    game::Mixer::Handle radio_handle = 0;
    void radio_call(const std::string& voice, const std::vector<std::string>& lines) {
        if (voice.empty()) return;
        for (auto& l : lines) radio.push_back({voice, l});
    }
    void update_radio() {
        if (!mixer || (radio_handle && mixer->playing(radio_handle))) return;
        radio_handle = 0;
        while (!radio.empty() && !radio_handle) {
            RadioPart p = radio.front();
            radio.erase(radio.begin());
            say(p.voice, p.line, &radio_handle);
        }
    }

    static constexpr float kNagInterval = 20.f;  // seconds between reminders (our estimate)
    int nags_given = 0;                           // reported by screenshot runs
    void update_mission(float dt) {
        if (!mission || !mission->runner) return;
        auto& m = *mission;
        // A cutscene that has ended: report it, and move the player where it says.
        if (m.playing_rtc >= 0 && !room.scene && room.pending_scene.empty()) {
            auto& r = m.rtcs[static_cast<std::size_t>(m.playing_rtc)];
            m.playing_rtc = -1;
            m.runner->event({game::MissionEvent::Type::RTCDone, r.path, "", ""});
            if (!r.def.relocate_player.empty()) {
                if (r.def.relocate_base.empty() || iequals(r.def.relocate_base, player.base)) {
                    base_room = r.def.relocate_player;
                    at_dealer = false;
                } else {
                    pending_relocation = Relocation{r.def.relocate_base, r.def.relocate_player, solar_with_base(m, r.def.relocate_base)};
                }
            }
        }
        if (m.next_in > 0 && (m.next_in -= dt) <= 0) pending_next_mission = game::next_story_mission(m.name);
        // Radio calls play one after another; each reports when it is done.
        if (!m.comms.empty()) {
            if (!m.comms.front().started) {
                m.comms.front().started = true;
                speak(m.comms.front());
            }
            m.comms.front().left -= dt;
            if (m.comms.front().left <= 0) {
                m.runner->event({game::MissionEvent::Type::CommComplete, m.comms.front().line, "", ""});
                m.comms.erase(m.comms.begin());
            }
        }
        // Nags: reminders while the player stays too far from where they should be.
        for (auto& n : m.nags) {
            if (docked() || (ship.pos - n.pos).length() <= n.dist) {
                n.wait = kNagInterval;
                continue;
            }
            n.wait -= dt;
            if (n.wait > 0) continue;
            n.wait = kNagInterval;
            std::string who = n.speaker;
            for (auto& x : npcs)
                if (iequals(x.mission_name, who)) who = x.name;
            if (auto* npc = m.script.npc(who)) who = npc_display_name(npc);
            m.comms.push_back({who, n.line, 4.f, comm_voice(n.speaker)});
            if (strings && n.ids) {
                notice = strings->name(n.ids, "");
                notice_time = notice.empty() ? 0.f : 5.f;
            }
            ++nags_given;
        }
        // Report what changed since the last frame: docking, launching, rooms, systems.
        {
            using T = game::MissionEvent::Type;
            std::string sys = rend ? rend->system().nickname : std::string();
            // Rooms are named <base>_<room>; scripts use the room part ("Bar", "Equipment").
            std::string room = docked() ? room_view_name() : std::string();
            if (auto u = room.rfind('_'); u != std::string::npos) room = room.substr(u + 1);
            if (m.seen) {
                if (!m.was_docked && docked()) m.runner->event({T::SpaceExit, "", "", ""});
                if (m.was_docked && !docked()) {
                    m.checkpoint = mission_section();  // a save in space goes back to here
                    m.checkpoint_base = m.last_base;
                    m.runner->event({T::BaseExit, m.last_base, "", ""});
                    m.runner->event({T::PlayerLaunch, "", "", ""});
                    m.launch_done = 2.f;  // LaunchComplete once clear of the dock (our estimate)
                }
                if (!iequals(room, m.last_room)) {
                    if (!m.last_room.empty()) m.runner->event({T::LocExit, m.last_room, m.last_base, ""});
                    if (!room.empty()) m.runner->event({T::LocEnter, room, player.base, ""});
                }
                if (!iequals(sys, m.last_system) && !m.last_system.empty()) {
                    m.runner->event({T::SystemExit, m.last_system, "", ""});
                    if (!docked()) m.jump_in = {sys, 1.5f};  // once the jump tunnel is behind the player
                }
            } else if (!room.empty()) {
                m.runner->event({T::LocEnter, room, player.base, ""});  // starting in a room
            }
            if (m.launch_done > 0 && (m.launch_done -= dt) <= 0 && !docked()) m.runner->event({T::LaunchComplete, "Player", "", ""});
            if (m.jump_in && (m.jump_in->second -= dt) <= 0) {
                if (iequals(m.jump_in->first, sys)) m.runner->event({T::JumpInComplete, sys, "", ""});
                m.jump_in.reset();
            }
            m.seen = true;
            m.was_docked = docked();
            m.last_room = room;
            m.last_system = sys;
            // Cutscenes queued for this room play on entry: the room's view plays the scene.
            for (std::size_t i = 0; i < m.rtcs.size(); ++i) {
                auto& r = m.rtcs[i];
                if (!r.played && m.playing_rtc < 0 && docked() && iequals(r.def.base, player.base) && iequals(r.def.room, room) &&
                    !r.def.is_offer()) {
                    SDL_Log("mission: cutscene in %s", room.c_str());
                    this->room.pending_scene = r.def.action;
                    r.played = true;
                    m.playing_rtc = static_cast<int>(i);
                }
            }
            if (docked()) m.last_base = player.base;
        }
        MissionView view(*this, rend ? rend->system().nickname : std::string());
        static const bool trace = SDL_getenv("SV_TRACE_TRIGGERS") != nullptr;  // debugging: log each trigger action
        m.runner->update(dt, view, [&](const MsnCommand& a, const MsnTrigger& trg) {
            if (trace) SDL_Log("TRG %.0f %s: %s %s", sim_time, trg.nickname.c_str(), a.name.c_str(), a.arg(0).c_str());
            if (iequals(a.name, "SpawnShip")) {
                // SpawnShip = ship, objective list (or no_ol) [, x, y, z [, orientation w, x, y, z]]:
                // the spot overrides the ship's own (M13 brings Orillion out beside the Osiris).
                std::optional<DVec3> at;
                std::optional<Quat> facing;
                if (a.args.size() >= 5) at = DVec3{a.num(2), a.num(3), a.num(4)};
                if (a.args.size() >= 9) facing = Quat{a.num(5), a.num(6), a.num(7), a.num(8)}.normalized();
                mission_spawn(a.arg(0), at, facing);
                if (a.args.size() > 1)
                    if (auto* ol = m.script.obj_list(a.arg(1)))
                        for_mission_ships(a.arg(0), [&](NpcShip& n) {
                            if (n.orders.empty()) n.orders = ol->steps;
                        });
            }
            else if (iequals(a.name, "SpawnLoot")) {
                spawn_loot(a.arg(0));
            }
            else if (iequals(a.name, "Destroy")) {
                // Destroy = ship [, EXPLODE | SILENT]: it blows up (and counts as destroyed), or
                // with SILENT just vanishes.
                bool silent = iequals(a.arg(1), "SILENT");
                for (auto& n : npcs)
                    if (iequals(n.mission_name, a.arg(0)) && n.body.alive()) {
                        n.body.hull_floor = n.body.player_floor = 0;
                        n.body.hull = 0;  // the next combat step explodes it and reports it
                        if (silent) {
                            n.mesh = {};
                            npc_left(n);
                        }
                    }
            } else if (iequals(a.name, "SendComm") || iequals(a.name, "EtherComm") || iequals(a.name, "Ethercomm")) {
                // Speaker and line; the voice clip's length comes later with audio.
                std::string who = a.arg(0);
                for (auto& n : npcs)
                    if (iequals(n.mission_name, who)) who = n.name;
                if (auto* npc = m.script.npc(who)) who = npc_display_name(npc);
                // SendComm = source, target, line; EtherComm = voice, name id, target, line, ...
                bool ether = !iequals(a.name, "SendComm");
                if (ether && strings && a.num(1) > 0)
                    if (auto n = strings->name(static_cast<std::uint32_t>(a.num(1)), ""); !n.empty()) who = n;
                m.comms.push_back({who, a.arg(ether ? 3 : 2), 4.f, comm_voice(a.arg(0))});
            } else if (iequals(a.name, "Invulnerable")) {
                // Invulnerable = ship, on [, player may destroy it, fraction].
                bool on = a.args.size() > 1 && a.args[1].as_bool();
                float share = a.args.size() > 3 ? a.num(3) : 0.f;
                // Our reading of the flags: the share holds other ships' hits only; the player
                // can wear the ship down past it (missions wait for that), and with the second
                // flag false cannot destroy it. Without a share nothing destroys it.
                bool player_kills = a.args.size() > 2 && a.args[2].as_bool();
                auto apply = [&](game::Combatant& b) {
                    b.hull_floor = on ? std::max(1.f, b.max_hull * share) : 0.f;
                    b.player_floor = !on ? 0.f : a.args.size() <= 3 ? b.hull_floor : player_kills ? 0.f : 1.f;
                };
                if (iequals(a.arg(0), "Player")) apply(body);
                else for_mission_ships(a.arg(0), [&](NpcShip& n) { apply(n.body); });
            } else if (iequals(a.name, "AdjHealth")) {
                // AdjHealth = ship, change: adds that share of its full hull.
                auto apply = [&](game::Combatant& b) {
                    if (b.alive()) b.hull = std::clamp(b.hull + b.max_hull * a.num(1), std::max(b.hull_floor, 0.f), b.max_hull);
                };
                if (iequals(a.arg(0), "Player")) apply(body);
                else for_mission_ships(a.arg(0), [&](NpcShip& n) { apply(n.body); });
            } else if (iequals(a.name, "SetLifeTime") || iequals(a.name, "SetLifetime")) {
                for_mission_ships(a.arg(0), [&](NpcShip& n) { n.lifetime = std::max(0.f, a.num(1)); });
            } else if (iequals(a.name, "PlayerCanDock") || iequals(a.name, "PlayerCanTradelane")) {
                // = allowed [, exceptions...]: while not allowed, only the listed ones are.
                bool dock = iequals(a.name, "PlayerCanDock");
                bool& can = dock ? dock_rules.can_dock : dock_rules.can_lane;
                auto& except = dock ? dock_rules.dock_except : dock_rules.lane_except;
                can = !a.args.empty() && a.args[0].as_bool();
                except.clear();
                for (std::size_t i = 1; i < a.args.size(); ++i) except.push_back(a.arg(i));
            } else if (iequals(a.name, "LockDock")) {
                // LockDock = player, object, lock | unlock (also written object, player, ...).
                std::string obj = iequals(a.arg(0), "Player") ? a.arg(1) : a.arg(0);
                auto& l = dock_rules.locked;
                std::erase_if(l, [&](const std::string& x) { return iequals(x, obj); });
                if (iequals(a.arg(2), "lock")) l.push_back(obj);
            } else if (iequals(a.name, "SetRep")) {
                // SetRep = player, faction, value (-1..1).
                if (iequals(a.arg(0), "Player") && a.args.size() > 2) player.rep[to_lower(a.arg(1))] = std::clamp(a.num(2), -1.f, 1.f);
            } else if (iequals(a.name, "NagDistLeaving") || iequals(a.name, "NagDistTowards")) {
                if (a.args.size() >= 8) {
                    Mission::Nag n{a.arg(0), a.arg(1), a.arg(2), DVec3{a.num(3), a.num(4), a.num(5)},
                                   static_cast<std::uint32_t>(a.num(6)), a.num(7), kNagInterval};
                    std::erase_if(m.nags, [&](const Mission::Nag& x) { return iequals(x.name, n.name); });
                    m.nags.push_back(std::move(n));
                }
            } else if (iequals(a.name, "NagOff")) {
                std::erase_if(m.nags, [&](const Mission::Nag& x) { return iequals(x.name, a.arg(0)); });
            } else if (iequals(a.name, "DockRequest")) {
                // DockRequest = object: the player's ship asks to dock there itself (M12: the
                // airlock into the Nomad lair, as the player flies up to it).
                if (rend && !docked())
                    if (auto* o = object_named(rend->system(), a.arg(0))) {
                        contacts.push_back({o->nickname, {}, 0, true});
                        target = static_cast<int>(contacts.size() - 1);
                        dock_request(rend->system());
                    }
            } else if (iequals(a.name, "PobjIdle")) {
                // PobjIdle: the player's orders end (no_params); with a ship named, its orders.
                if (a.args.empty() || iequals(a.arg(0), "no_params") || iequals(a.arg(0), "Player")) player_idle();
                for_mission_ships(a.arg(0), [&](NpcShip& n) {
                    n.orders.clear();
                    n.order_step = 0; n.order_fought = 0;
                    n.order_time = 0;
                });
            } else if (iequals(a.name, "RevertCam")) {
                // Gives the camera back after a scripted view; the flight camera never leaves.
            } else if (iequals(a.name, "CallThorn")) {
                call_thorn(a.arg(0), a.arg(1));
            } else if (iequals(a.name, "PlayerEnemyClamp")) {
                enemy_clamp = std::max(0, static_cast<int>(a.num(1)));
            } else if (iequals(a.name, "RpopAttClamp")) {
                rpop_clamp = iequals(a.arg(0), "true");
            } else if (iequals(a.name, "Save")) {
                pending_save = a.arg(0);
            } else if (iequals(a.name, "MarkObj")) {
                // MarkObj = ship, label or object, 1 | 0.
                std::string who = a.arg(0);
                std::erase_if(marked, [&](const std::string& x) { return iequals(x, who); });
                if (a.num(1) != 0) marked.push_back(who);
            } else if (iequals(a.name, "PlaySoundEffect")) {
                play_here(a.arg(0));
            } else if (iequals(a.name, "PlayMusic")) {
                std::vector<std::string> args;
                for (auto& v : a.args) args.push_back(v.as_string());
                music.mission = game::parse_play_music(args);
            } else if (iequals(a.name, "SpawnFormation")) {
                mission_spawn_formation(a);
            } else if (iequals(a.name, "SpawnSolar")) {
                spawn_solar(m, a.arg(0));
            } else if (iequals(a.name, "GiveObjList")) {
                // To the player, a list's FollowPlayer = formation, ships... puts those ships
                // in the player's wing: they follow the player.
                if (auto* ol = m.script.obj_list(a.arg(1)); ol && iequals(a.arg(0), "Player"))
                    for (auto& step : ol->steps)
                        if (iequals(step.name, "FollowPlayer"))
                            for (std::size_t i = 1; i < step.args.size(); ++i)
                                for_mission_ships(step.arg(i), [&](NpcShip& n) {
                                    MsnCommand follow;
                                    follow.name = "FollowPlayer";
                                    n.orders = {follow};
                                    n.order_step = 0; n.order_fought = 0;
                                    n.order_time = 0;
                                });
                if (auto* ol = m.script.obj_list(a.arg(1)); ol && iequals(a.arg(0), "Player")) player_orders(ol->steps);
                if (auto* ol = m.script.obj_list(a.arg(1)))
                    for_mission_ships(a.arg(0), [&](NpcShip& n) {
                        n.orders = ol->steps;
                        n.order_step = 0; n.order_fought = 0;
                        n.order_time = 0;
                    });
            } else if (iequals(a.name, "RelocateShip")) {
                // RelocateShip = ship, x, y, z [, orientation w, x, y, z]: moves it there at once.
                // The player too: scenes park them out of the way and bring them back.
                std::optional<Quat> q;
                if (a.args.size() >= 8) q = Quat{a.num(4), a.num(5), a.num(6), a.num(7)}.normalized();
                if (iequals(a.arg(0), "Player")) {
                    ship.pos = {a.num(1), a.num(2), a.num(3)};
                    ship.vel = {};
                    if (q) ship.orient = cam_orient = *q;
                } else
                    for_mission_ships(a.arg(0), [&](NpcShip& n) {
                        n.ship.pos = {a.num(1), a.num(2), a.num(3)};
                        n.ship.vel = {};
                        if (q) n.ship.orient = *q;
                    });
            } else if (iequals(a.name, "LightFuse")) {
                // LightFuse = ship, fuse: its sparks, fire and smoke start at the hardpoints.
                for_mission_ships(a.arg(0), [&](NpcShip& n) { light_fuse(n.damage, a.arg(1), true); });
            } else if (iequals(a.name, "Cloak")) {
                for_mission_ships(a.arg(0), [&](NpcShip& n) { n.cloaked = a.args.size() > 1 && a.args[1].as_bool(); });
            } else if (a.name.size() >= 7 && iequals(std::string_view(a.name).substr(0, 7), "SetVibe")) {
                // SetVibe, SetVibeLbl, SetVibeLblToShip, SetVibeShipToLbl = a, b, REP_*: how a
                // feels about b. Toward the player it decides whether the ship attacks.
                std::string x = a.arg(0), y = a.arg(1), rep = a.arg(2);
                bool hostile = attitude_of(game::rep_value(rep)) == Attitude::Hostile;  // not REP_NEUTRAL_HOSTILE
                vibes.set(x, y, game::rep_value(rep));
                if (iequals(y, "Player")) for_mission_ships(x, [&](NpcShip& n) { n.hostile = hostile; });
                else if (iequals(x, "Player")) for_mission_ships(y, [&](NpcShip& n) { n.hostile = hostile; });
                // Mission solars (M06's weapon platforms) by nickname or label.
                const std::string& other = iequals(y, "Player") ? x : iequals(x, "Player") ? y : std::string();
                for (auto& ms : msn_solars)
                    for (auto& nm : ms.names)
                        if (!other.empty() && iequals(nm, other)) ms.vibe = game::rep_value(rep);
            } else if (iequals(a.name, "StartDialog")) {
                // A dialog is a row of radio lines, played in order.
                if (auto* d = m.script.dialog(a.arg(0)))
                    for (auto& l : d->lines) {
                        std::string who = l.source;
                        for (auto& n : npcs)
                            if (iequals(n.mission_name, who)) who = n.name;
                        if (auto* npc = m.script.npc(who)) who = npc_display_name(npc);
                        m.comms.push_back({who, l.line, 4.f, comm_voice(l.source)});
                    }
            } else if (iequals(a.name, "PopUpDialog") || iequals(a.name, "Popupdialog")) {
                // PopUpDialog = title id, text id, buttons (CLOSE, ...)
                Mission::Popup p{static_cast<std::uint32_t>(a.num(0)), static_cast<std::uint32_t>(a.num(1)), {}};
                for (std::size_t i = 2; i < a.args.size(); ++i) p.buttons.push_back(a.arg(i));
                if (p.buttons.empty()) p.buttons.push_back("CLOSE");
                m.popup = std::move(p);
            } else if (iequals(a.name, "SetShipAndLoadout")) {
                // SetShipAndLoadout = ship, loadout; "none" takes the ship away (between
                // scenes), which we leave to the next one given.
                if (!iequals(a.arg(0), "none")) pending_ship = {a.arg(0), iequals(a.arg(1), "none") ? std::string() : a.arg(1)};
            } else if (iequals(a.name, "LockManeuvers")) {
                // LockManeuvers = true | false: the player's maneuvers (dock, formation) all off or on.
                bool lock = a.args.empty() || a.args[0].as_bool();
                for (const char* k : {"dock", "formation"}) lock ? (void)m.maneuver_off.insert(k) : (void)m.maneuver_off.erase(k);
                m.maneuvers_locked = lock;
            } else if (iequals(a.name, "EnableManeuver")) {
                // EnableManeuver = Dock | formation | ..., true / false
                if (!a.args.empty() && a.args.size() > 1 && !a.args[1].as_bool()) m.maneuver_off.insert(to_lower(a.arg(0)));
                else m.maneuver_off.erase(to_lower(a.arg(0)));
            } else if (iequals(a.name, "ForceLand")) {
                // ForceLand = base: the player lands there at once, in another system if need be.
                pending_relocation = Relocation{a.arg(0), "", solar_with_base(m, a.arg(0))};
            } else if (iequals(a.name, "MovePlayer")) {
                // MovePlayer = x, y, z, radius: puts the player there (scene changes).
                ship.pos = {a.num(0), a.num(1), a.num(2)};
                ship.vel = {};
            } else if (apply_state_action(m, a)) {
                m.state_log.push_back(a);
            } else if (iequals(a.name, "ChangeState")) {
                bool won = iequals(a.arg(0), "SUCCEED");
                m.result = won ? "MISSION COMPLETE" : "MISSION FAILED";
                if (strings && a.num(1) > 0)
                    if (auto t = strings->string(static_cast<std::uint32_t>(a.num(1)))) m.result += ": " + *t;
                SDL_Log("mission: %s", m.result.c_str());
                if (won && !game::next_story_mission(m.name).empty()) m.next_in = kNextMissionDelay;
            } else if (std::find(m.unhandled.begin(), m.unhandled.end(), a.name) == m.unhandled.end()) {
                m.unhandled.push_back(a.name);
            }
        });
    }

    void draw_combat(Renderer& r) {
        for (auto& w : wrecks)
            if (w.age < w.life) r.draw_model_part(w.mesh, w.part, w.pos, w.orient.matrix(), *w.lod_ranges);
        for (auto& m : msn_solars)
            if (m.mesh && solar_here(m)) r.draw_model(m.mesh, m.pos, m.orient.matrix(), m.arch->lod_ranges);
        for (auto& l : loots)
            if (l.mesh) r.draw_model(l.mesh, l.pos, Mat4{}, {});
        for (auto& n : npcs)
            if (n.body.alive() && n.mesh && !n.cloaked)
                r.draw_model(n.mesh, n.ship.pos, n.ship.orient.matrix() * Mat4::rotate_z(n.ship.bank), n.arch->lod_ranges);
        for (auto& p : world.projectiles()) {
            if (draw_beam(r, p)) continue;
            Color3 c = p.owner == 0 ? Color3{0.4f, 0.8f, 1.f} : Color3{1.f, 0.35f, 0.2f};
            // A short streak: a few glows along the last few metres of travel.
            DVec3 back = p.vel * (-1.0 / std::max(1.0, p.vel.length()));
            for (int i = 0; i < 4; ++i) r.draw_glow(p.pos + back * (i * 2.0), 0.9f - i * 0.15f, c, 2.2f - i * 0.45f);
        }
        for (auto& f : flashes)
            r.draw_glow(f.pos, 6.f + f.age * 40.f, f.shield ? Color3{0.4f, 0.7f, 1.f} : Color3{1.f, 0.7f, 0.3f}, 3.f * (1.f - f.age / 0.15f));
        for (auto& e : explosions) {
            float t = e.age / 2.0f;
            r.draw_glow(e.pos, e.size * (0.3f + t * 1.4f), {1.f, 0.55f, 0.2f}, 8.f * (1.f - t) * (1.f - t));
            r.draw_glow(e.pos, e.size * 0.4f * (1.f + t), {1.f, 0.9f, 0.7f}, 12.f * std::max(0.f, 1.f - t * 3.f));
        }
        for (auto& f : shield_flashes) {
            const game::ShipState* hs = f.id == 0 ? &ship : nullptr;
            const DamageFx* d = f.id == 0 ? &damage : nullptr;
            for (auto& nn : npcs)
                if (nn.body.id == f.id && nn.body.alive()) {
                    hs = &nn.ship;
                    d = &nn.damage;
                }
            if (!hs || !d) continue;
            Vec3 rr = d->shield_radii;
            float k = 1.f - f.age / kShieldFlashTime;
            auto axis = [&](Vec3 a, float len) {
                Vec3 v = hs->orient.rotate(a);
                return Vec3{v.x * len, v.y * len, v.z * len};
            };
            DVec3 centre = hs->pos + game::to_d(hs->orient.rotate(d->shield_center));
            r.draw_shield(centre, axis({1, 0, 0}, rr.x), axis({0, 1, 0}, rr.y), axis({0, 0, 1}, rr.z), f.local,
                          {0.45f, 0.65f, 1.f}, 0.6f * k * k);
        }
        draw_effects(r);
    }

    // Original interface models come from the player's own data, loaded on first use.
    Renderer::ModelHandle hud_model(Renderer& r, const std::string& path) {
        if (auto it = hud_models.find(path); it != hud_models.end()) return it->second;
        Renderer::ModelHandle h;
        try {
            if (!hud_meshes_loaded) {
                hud_meshes_loaded = true;
                r.add_mesh_library("interface/interface.generic.vms");
            }
            h = r.load_model(path, {"interface/hud/hud.txm"});
        } catch (const std::exception& e) {
            SDL_Log("HUD model %s: %s", path.c_str(), e.what());
        }
        return hud_models[path] = h;
    }

    void spawn(const StarSystem& sys, const Args& args) {
        // Default: in front of the first station, facing it.
        DVec3 focus{0, 0, 0};
        bool found = false;
        for (auto& o : sys.objects)
            if (o.archetype.find("station") != std::string::npos || o.archetype.find("Station") != std::string::npos) {
                focus = {o.pos.x, o.pos.y, o.pos.z};
                found = true;
                break;
            }
        if (!found && !sys.objects.empty()) focus = {sys.objects[0].pos.x, sys.objects[0].pos.y, sys.objects[0].pos.z};
        ship.pos = focus + DVec3{0, 150, 2200};
        if (args.has_camera) ship.pos = args.camera;
        DVec3 look = args.has_look ? args.look : focus;
        DVec3 d = look - ship.pos;
        ship.orient = Quat::look({static_cast<float>(d.x), static_cast<float>(d.y), static_cast<float>(d.z)});
        cam_orient = ship.orient;
    }

    void update_contacts(const StarSystem& sys) {
        std::string selected = target >= 0 && target < static_cast<int>(contacts.size()) ? contacts[target].name : "";
        contacts.clear();
        for (auto& o : sys.objects) {
            game::HudContact c;
            c.name = o.nickname;
            c.label = label_of(o);
            if (!o.reputation.empty()) {
                auto att = attitude_of(player.rep_with(o.reputation));
                c.hostile = att == Attitude::Hostile;
                c.friendly = att == Attitude::Friendly;
                const Faction* f = factions ? factions->faction(o.reputation) : nullptr;
                if (f && strings) c.faction = strings->name(f->ids_name, "");
            }
            c.pos = {o.pos.x, o.pos.y, o.pos.z};
            c.radius = 200;
            c.marked = is_marked(o.nickname);
            contacts.push_back(std::move(c));
        }
        for (auto& m : msn_solars) {
            if (!solar_here(m) || !m.alive()) continue;
            game::HudContact c;
            c.name = m.nickname;
            c.label = m.name;
            if (m.destructible) {
                c.hostile = solar_hostile(m);
                c.hull = m.body.hull / std::max(1.f, m.body.max_hull);
            }
            c.pos = m.pos;
            c.radius = m.arch ? std::max(50.f, m.arch->solar_radius) : 100.f;
            c.marked = is_marked(m.nickname);
            contacts.push_back(std::move(c));
        }
        for (auto& l : loots) {
            game::HudContact c;
            c.name = l.nickname;
            c.label = l.name;
            c.pos = l.pos;
            c.radius = 5;
            c.marked = is_marked(l.nickname);
            contacts.push_back(std::move(c));
        }
        for (auto& n : npcs) {
            if (!n.body.alive() || n.cloaked) continue;
            game::HudContact c;
            c.name = n.name;
            c.pos = n.ship.pos;
            c.radius = 12;
            c.hostile = n.hostile;
            if (!n.mission_name.empty()) {
                c.marked = is_marked(n.mission_name);
                if (!c.marked && mission)
                    if (auto* d = mission->script.ship(n.mission_name))
                        for (auto& l : d->labels) c.marked = c.marked || is_marked(l);
            }
            c.hull = n.body.hull / std::max(1.f, n.body.max_hull);
            c.shield = n.body.max_shield > 0 ? n.body.shield / n.body.max_shield : 0;
            contacts.push_back(std::move(c));
        }
        std::sort(contacts.begin(), contacts.end(), [&](auto& a, auto& b) {
            return (a.pos - ship.pos).length() < (b.pos - ship.pos).length();
        });
        target = -1;
        for (std::size_t i = 0; i < contacts.size(); ++i)
            if (contacts[i].name == selected) target = static_cast<int>(i);
        if (target >= 0) contacts[target].selected = true;
    }

    void next_target() {
        if (contacts.empty()) return;
        target = (target + 1) % static_cast<int>(std::min<std::size_t>(contacts.size(), 10));
        for (auto& c : contacts) c.selected = false;
        contacts[target].selected = true;
    }

    // Chase camera: trails the ship's orientation with a little lag, from the ship's
    // own camera_offset (up, back), so turns read on screen as in the original.
    void update_camera(Camera& cam, double dt) {
        float k = 1.f - std::exp(-static_cast<float>(dt) * 7.f);
        cam_orient = Quat::slerp(cam_orient, ship.orient, k).normalized();
        Vec3 off = cam_orient.rotate({0, arch ? arch->camera_offset.x : 8.f, arch ? arch->camera_offset.y : 34.f});
        cam.pos = ship.pos + game::to_d(off);
        cam.set_basis(cam_orient.forward(), cam_orient.up());
        if (space_scene_view(cam)) return;
        if (!docked()) cam.fov_y = flight_fov_y;  // back from a scene's own lens
    }
    float flight_fov_y = 0.8f;  // the chase camera's, set at start (scenes bring their own)

    void draw_space_scene(Renderer& r) {
        if (!space_scene) return;
        for (auto& p : space_scene->props) {
            auto* st = space_scene->player->state(p.entity);
            if (!st || !p.mesh) continue;
            const Mat3& o = st->orient;  // rows: right, up, back -> the model matrix's columns
            Mat4 m;
            m.at(0, 0) = o[0]; m.at(1, 0) = o[1]; m.at(2, 0) = o[2];
            m.at(0, 1) = o[3]; m.at(1, 1) = o[4]; m.at(2, 1) = o[5];
            m.at(0, 2) = o[6]; m.at(1, 2) = o[7]; m.at(2, 2) = o[8];
            r.draw_model(p.mesh, DVec3{st->pos.x, st->pos.y, st->pos.z}, m, p.arch->lod_ranges);
        }
    }

    void draw(Renderer& r) {
        draw_space_scene(r);
        Mat4 rot = ship.orient.matrix() * Mat4::rotate_z(ship.bank);
        if (body.alive()) r.draw_model(mesh, ship.pos, rot, arch ? arch->lod_ranges : std::vector<float>{});
        draw_combat(r);
    }

    game::HudState hud_state(const StarSystem& sys, float cursor_x, float cursor_y) const {
        game::HudState h;
        h.speed = ship.speed();
        h.max_speed = model.params().max_speed();
        h.throttle = input.throttle;
        h.cruise_charge = model.params().cruise_charge_time > 0 ? ship.cruise_charge / model.params().cruise_charge_time : 0;
        h.cruising = ship.cruising;
        h.mouse_flight = mouse_flight;
        h.cursor_x = cursor_x;
        h.cursor_y = cursor_y;
        h.system_name = sys.nickname;
        h.status = docked() && econ ? std::string() : nav_status();  // the base screen names the base
        h.hull = body.max_hull > 0 ? body.hull / body.max_hull : 1;
        h.shield = body.max_shield > 0 ? body.shield / body.max_shield : 0;
        h.contacts = contacts;
        if (mission && mission->waypoint && iequals(mission->waypoint->system, sys.nickname)) {
            auto& wp = *mission->waypoint;
            auto pos = wp.object.empty() ? wp.pos : where(wp.object);
            if (!pos) pos = wp.pos;
            if (pos) {
                h.has_waypoint = true;
                h.waypoint = *pos;
                h.waypoint_label = wp.label;
            }
        }
        return h;
    }
};

// The player's mounted equipment as a loadout (engine, shield and guns come from it).
Loadout player_loadout(const game::PlayerState& p) {
    Loadout l;
    l.nickname = "player";
    l.archetype = p.ship;
    for (auto& m : p.equipment) l.equip.push_back({m.item, m.hardpoint});
    return l;
}

// Rebuilds the ship from the player state: model (when the ship changed), flight model,
// guns, shield and hold. NPCs are spawned only when asked (scripted test runs).
void refit(FlightSession& fs, const ShipDatabase& db, const Vfs& vfs, Renderer& r, const Args& args, bool spawn_npcs) {
    const ShipArchetype* arch = db.ship(fs.player.ship);
    if (!arch) throw std::runtime_error("unknown ship " + fs.player.ship);
    Loadout lo = player_loadout(fs.player);
    if (arch != fs.arch) {
        fs.arch = arch;
        fs.mesh = r.load_model(arch->model, arch->material_libraries);
    }
    fs.model = game::FlightModel(game::FlightParams::from(*arch, db.engine_of(lo), db.cruise_speed()));
    fs.engine = db.engine_of(lo);
    if (fs.fxdb) {
        fs.engine_fx = engine_fx_for(*fs.fxdb, vfs, *arch, db.engine_of(lo), fs.fx_seed += 16, fs.pending_textures);
        fs.trail_fx = trail_fx_for(*fs.fxdb, vfs, *arch, db.engine_of(lo), true, fs.fx_seed += 16, fs.pending_textures);
    }
    fs.damage = {};
    fs.damage.hardpoints = model_hardpoints(vfs, *arch);
    auto psh = shield_shape_for(fs.damage.hardpoints);
    fs.damage.shield_center = psh.center;
    fs.damage.shield_radii = psh.radii;
    fs.player.ship = arch->nickname;
    fs.player.hold_size = arch->hold_size;
    fs.npcs.clear();
    fs.next_body_id = 1;
    fs.wrecks.clear();
    fs.loots.clear();
    fs.msn_solars.clear();
    Args a = args;
    if (!spawn_npcs) a.npcs = 0;
    fs.setup_combat(db, vfs, &lo, r, a);
}

// A ship with the equipment of a loadout from the data (its first one if none is named).
void set_ship(FlightSession& fs, const ShipDatabase& db, const Vfs& vfs, Renderer& r, const Args& args, const std::string& ship,
              const std::string& loadout, bool spawn_npcs) {
    const Loadout* lo = loadout.empty() ? nullptr : db.loadout(loadout);
    if (!lo) lo = db.loadout_for_ship(ship);
    fs.player.ship = ship;
    fs.player.loadout = lo ? lo->nickname : std::string();
    fs.player.equipment.clear();
    if (lo)
        for (auto& e : lo->equip) fs.player.equipment.push_back({e.item, e.hardpoint});
    refit(fs, db, vfs, r, args, spawn_npcs);
}

// Fits the ship a mission gave the player, if any.
void apply_pending_ship(FlightSession& fs, const ShipDatabase& db, const Vfs& vfs, Renderer& r, const Args& args) {
    if (!fs.pending_ship) return;
    auto [ship, loadout] = *fs.pending_ship;
    fs.pending_ship.reset();
    if (!db.ship(ship)) {
        SDL_Log("mission ship %s not found", ship.c_str());
        return;
    }
    set_ship(fs, db, vfs, r, args, ship, loadout, false);
    SDL_Log("mission gives the player %s (%s)", ship.c_str(), fs.player.loadout.c_str());
}

// The game's EXE folder (Freelancer.ini and the text DLLs): --exe, or EXE next to DATA.
std::filesystem::path find_ci(const std::filesystem::path& dir, std::string_view name) {
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(dir, ec))
        if (iequals(e.path().filename().string(), name)) return e.path();
    return {};
}

std::filesystem::path find_exe_dir(const Args& args) {
    if (!args.exe.empty()) return args.exe;
    auto data = std::filesystem::absolute(args.mounts[0]).lexically_normal();
    if (!data.has_filename()) data = data.parent_path();
    return find_ci(data.parent_path(), "EXE");
}

// Standing of a new player: the house lines of EXE/MPNewCharacter.FL, or else how the
// new character's faction (NewCharacter.ini rep_group) feels about everyone.
std::map<std::string, float> initial_rep(const std::filesystem::path& exe, const Factions& factions,
                                         const std::optional<NewGameProfile>& start) {
    if (!exe.empty())
        if (auto f = find_ci(exe, "mpnewcharacter.fl"); !f.empty()) {
            auto b = read_file(f);
            auto rep = read_house_lines(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()));
            if (!rep.empty()) return rep;
        }
    if (start)
        if (auto* g = factions.faction(start->rep_group)) return g->rep;
    return {};
}

// Puts a saved or new player into the world: system, ship, then docked or in space.
void apply_player(FlightSession& fs, game::PlayerState p, const ShipDatabase& db, const Vfs& vfs, Renderer& r, Camera& cam,
                  const Args& args) {
    if (!iequals(r.system().nickname, p.system)) r.load_system(p.system);
    fs.nav = FlightSession::Nav::Free;
    fs.lane.reset();
    std::string base = p.base;
    p.base.clear();
    fs.player = std::move(p);
    if (fs.player.equipment.empty()) set_ship(fs, db, vfs, r, args, fs.player.ship, fs.player.loadout, false);
    else refit(fs, db, vfs, r, args, false);
    fs.ship.vel = {};
    fs.input = {};
    if (!base.empty() && !fs.dock_at_base(r.system(), base)) SDL_Log("base %s not found in %s", base.c_str(), fs.player.system.c_str());
    if (base.empty() && fs.player.position) {
        fs.ship.pos = {fs.player.position->x, fs.player.position->y, fs.player.position->z};
        fs.cam_orient = fs.ship.orient;
    }
    fs.target = -1;
    fs.update_contacts(r.system());
    fs.update_camera(cam, 1.0);
}

std::string save_path(const Args& args) {
    if (!args.save_file.empty()) return args.save_file;
    char* pref = SDL_GetPrefPath("Sterrenvaarder", "Sterrenvaarder");
    std::string dir = pref ? pref : "";
    SDL_free(pref);
    return dir + "quicksave.ini";
}

void save_game(FlightSession& fs, const Renderer& r, const std::string& path) {
    game::PlayerState p = fs.player;
    p.system = r.system().nickname;
    if (fs.docked()) {
        p.position.reset();
    } else {
        p.base.clear();
        p.position = Vec3{static_cast<float>(fs.ship.pos.x), static_cast<float>(fs.ship.pos.y), static_cast<float>(fs.ship.pos.z)};
    }
    // During a mission the save holds its progress. In space it goes back to the last
    // launch, at that base, as mission ships and fights can't be saved.
    std::string msn;
    if (fs.mission) {
        if (!fs.docked() && !fs.mission->checkpoint.empty()) {
            msn = fs.mission->checkpoint;
            p.base = fs.mission->checkpoint_base;
            p.position.reset();
        } else {
            msn = fs.mission_section();
        }
    }
    std::ofstream f(path, std::ios::binary);
    f << game::write_save(p) << (msn.empty() ? "" : "\n" + msn);
    fs.trade_msg = f ? "GAME SAVED" : "SAVE FAILED";
    SDL_Log("%s: %s", fs.trade_msg.c_str(), path.c_str());
}

std::optional<game::PlayerState> read_save_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return game::read_save(text);
}


// Reads Freelancer.ini ([Data] file lists) and the text resources, if the EXE folder is there.
GameStrings load_strings(const std::filesystem::path& exe, DataFiles& files) {
    GameStrings gs;
    if (exe.empty()) {
        SDL_Log("no EXE folder found next to DATA (use --exe): names fall back to nicknames");
        return gs;
    }
    std::vector<std::string> dlls;
    if (auto ini = find_ci(exe, "freelancer.ini"); !ini.empty()) {
        auto b = read_file(ini);
        std::string_view text(reinterpret_cast<const char*>(b.data()), b.size());
        files.read_freelancer_ini(text);
        dlls = resource_dlls(text);
    }
    dlls.insert(dlls.begin(), "resources.dll");
    for (std::size_t i = 0; i < dlls.size(); ++i) {
        auto path = find_ci(exe, dlls[i]);
        if (path.empty()) continue;
        try {
            gs.add(static_cast<std::uint32_t>(i), PeResources::parse(read_file(path)));
        } catch (const std::exception& e) {
            SDL_Log("%s: %s", dlls[i].c_str(), e.what());
        }
    }
    SDL_Log("text resources: %zu strings from %s", gs.size(), exe.string().c_str());
    return gs;
}

// Completes a jump the navigation asked for: load the target system and appear in
// front of the destination gate or hole.
void handle_jump(FlightSession& fs, Renderer& renderer, Camera& cam) {
    if (fs.pending_jump_system.empty()) return;
    std::string sys = fs.pending_jump_system, obj = fs.pending_jump_object;
    fs.pending_jump_system.clear();
    fs.pending_jump_object.clear();
    // Gates of the system left behind that lead where the player goes: ships on their way to
    // dock with one of them (an escort sent ahead to the gate) make the jump too.
    std::vector<std::string> same_way;
    for (auto& o : renderer.system().objects)
        if (o.is_jump() && iequals(o.goto_system, sys)) same_way.push_back(o.nickname);
    try {
        renderer.load_system(sys);
    } catch (const std::exception& e) {
        SDL_Log("jump to %s failed: %s", sys.c_str(), e.what());
        return;
    }
    // Mission ships following the player (an escort, a wingman) jump with them; the rest of
    // the system's ships stay behind.
    auto follows_player = [&](const NpcShip& n) {
        if (n.order_step >= n.orders.size()) return false;
        const auto& o = n.orders[n.order_step];
        if (iequals(o.name, "Dock"))
            for (auto& g : same_way)
                if (iequals(o.arg(0), g)) return true;
        return iequals(o.name, "FollowPlayer") || (iequals(o.name, "Follow") && iequals(o.arg(0), "Player"));
    };
    // Ships the mission looks for arriving there (NPCSystemEnter = system, ship...) come along
    // too, as a wingman would; also when the trigger that looks is only switched on once the
    // player is there (M10: entering Rh02 starts the wait for Von Claussen).
    auto awaited = [&](const NpcShip& n) {
        if (!fs.mission || !fs.mission->runner) return false;
        for (auto& t : fs.mission->script.triggers)
            for (auto& c : t.conditions)
                if (iequals(c.name, "NPCSystemEnter") && iequals(c.arg(0), sys))
                    for (std::size_t i = 1; i < c.args.size(); ++i)
                        for (auto& nm : n.names)
                            if (iequals(nm, c.arg(i))) return true;
        return false;
    };
    std::vector<NpcShip> escort;
    for (auto& n : fs.npcs)
        if (n.body.alive() && !n.mission_name.empty() && !n.docked_away && (follows_player(n) || awaited(n)) && (n.ship.pos - fs.ship.pos).length() < 10000)
            escort.push_back(std::move(n));
        else if (n.body.alive() && !n.mission_name.empty() && !n.docked_away && SDL_getenv("SV_TRACE_TRIGGERS"))
            SDL_Log("stays behind: %s (%s, %.0f m)", n.mission_name.c_str(), n.order_step < n.orders.size() ? n.orders[n.order_step].name.c_str() : "no orders",
                    (n.ship.pos - fs.ship.pos).length());
    fs.npcs.clear();
    if (escort.empty()) fs.next_body_id = 1;
    fs.wrecks.clear();
    fs.loots.clear();
    if (auto* o = game::find_object(renderer.system(), obj)) {
        auto sp = game::exit_point(*o, 600.f);
        fs.ship.pos = sp.pos;
        fs.ship.orient = sp.orient;
        fs.ship.vel = game::to_d(sp.orient.forward()) * 60.0;
        fs.cam_orient = sp.orient;
    }
    for (std::size_t i = 0; i < escort.size(); ++i) {
        auto& n = escort[i];
        float side = (i % 2 ? -1.f : 1.f) * 50.f * static_cast<float>(i / 2 + 1);
        n.ship.pos = fs.ship.pos + game::to_d(fs.ship.orient.rotate({side, 0, 120.f + 60.f * static_cast<float>(i)}));
        n.ship.orient = fs.ship.orient;
        n.ship.vel = fs.ship.vel;
        n.body.pos = n.ship.pos;
        n.lane.reset();
        if (n.order_step < n.orders.size() && iequals(n.orders[n.order_step].name, "Dock")) {  // done: it came through
            ++n.order_step;
            n.order_time = 0;
        }
        fs.npcs.push_back(std::move(n));
    }
    if (!escort.empty()) SDL_Log("%zu mission ships jump along", escort.size());
    fs.target = -1;
    fs.update_contacts(renderer.system());
    fs.update_camera(cam, 1.0);
    fs.arrived_gate = obj;
    fs.arrived_for = 0;
    SDL_Log("jumped to %s (%s)", sys.c_str(), obj.c_str());
}

// Story flow the session asked for: start the next mission after a success, and move
// the player to a base (in another system if need be) when a cutscene or a mission says so.
void handle_story(FlightSession& fs, Renderer& renderer, Camera& cam) {
    if (!fs.pending_next_mission.empty()) {
        std::string next = fs.pending_next_mission;
        fs.pending_next_mission.clear();
        // The last mission's ships leave with it: the next one brings its own, and an old ship
        // under the same name would stand in for the new one (M09's Hakkera in M10).
        for (auto& n : fs.npcs)
            if (n.body.alive() && !n.mission_name.empty()) {  // as a ship that docks away
                n.docked_away = true;
                n.mesh = {};
                n.body.hull = 0;
            }
        if (fs.vfs && fs.start_mission(*fs.vfs, next)) {
            // The player carries over; only a mission that begins in another system moves them.
            auto where = game::mission_start(fs.mission->script);
            if (!where.system.empty() && !iequals(where.system, renderer.system().nickname))
                if (auto pl = fs.mission_place(*fs.mission)) fs.pending_relocation = pl;
        }
    }
    if (!fs.pending_relocation) return;
    auto r = *fs.pending_relocation;
    fs.pending_relocation.reset();
    std::string sys = fs.base_system(r.base);
    if (sys.empty()) return;
    if (!iequals(sys, renderer.system().nickname)) {
        try {
            renderer.load_system(sys);
        } catch (const std::exception& e) {
            SDL_Log("move to %s failed: %s", sys.c_str(), e.what());
            return;
        }
        fs.npcs.clear();
        fs.next_body_id = 1;
        fs.wrecks.clear();
    fs.loots.clear();
    }
    if (!r.solar.empty() && fs.mission) fs.spawn_solar(*fs.mission, r.solar);
    bool docked = fs.dock_at_base(renderer.system(), r.base);
    if (!docked && r.solar.empty() && fs.bring_base_ship(r.base)) docked = fs.dock_at_base(renderer.system(), r.base);
    if (!docked) {
        SDL_Log("cannot move the player to %s", r.base.c_str());
        return;
    }
    fs.player.system = sys;
    if (!r.room.empty()) fs.base_room = r.room;
    fs.target = -1;
    fs.update_contacts(renderer.system());
    fs.update_camera(cam, 1.0);
    SDL_Log("moved to %s in %s%s%s", r.base.c_str(), sys.c_str(), r.room.empty() ? "" : ", ", r.room.c_str());
}

// Loads the room the docked player is in and moves its people and cutscene on to `time`.
// Runs every frame, and in runs without a window too, so cutscenes end and missions go on.
void advance_room(FlightSession& fs_, Renderer& renderer, double time) {
    FlightSession* fs = &fs_;
    if (!(fs->docked() && fs->vfs && fs->petal)) return;
    if (!iequals(fs->room.base, fs->player.base)) fs->room.load_base(*fs->vfs, fs->player.base);
    fs->room.chars = fs->characters_on ? &fs->chars : nullptr;
    fs->room.show(*fs->vfs, *fs->petal, renderer, fs->room_view_name());
    if (fs->shipdb) fs->room.set_ships(*fs->shipdb, renderer, fs->dealer_ships());
    float dt = fs->room.last_time >= 0 ? static_cast<float>(std::clamp(time - fs->room.last_time, 0.0, 0.25)) : 0.f;
    fs->room.last_time = time;
    fs->room.update_figures(renderer, dt);
    fs->room.renderer_for_scene = &renderer;
    if (!fs->room.pending_scene.empty() && fs->room.active()) fs->room.start_scene(*fs->vfs);
    fs->room.update_scene(dt);
}

void render_frame(Gpu& gpu, Renderer& renderer, SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, Uint32 w, Uint32 h,
                  const Camera& cam, const RenderSettings& settings, double time, FlightSession* fs, const game::HudConfig& hud_cfg,
                  float cursor_x, float cursor_y, HudBatch& hud) {
    (void)gpu;
    const Camera* view = &cam;
    renderer.set_room(nullptr);
    if (fs) advance_room(*fs, renderer, time);
    bool in_room = fs && fs->docked() && fs->room.active();
    if (in_room) {
        renderer.set_room(&fs->room.lighting);
        fs->room.draw(renderer);
        view = &fs->room.cam;
    }
    if (fs) {
        if (!in_room) fs->draw(renderer);
        hud.clear();
        auto layout = game::HudLayout::make(static_cast<float>(w), static_cast<float>(h), hud_cfg.max_aspect, hud_cfg.scale);
        // Docked: only the base screen, as the original hides the flight HUD at bases.
        bool base_screen = fs->docked() && fs->econ;
        if (base_screen) {
            game::build_base_screen(hud, layout, fs->base_screen(renderer.system()));
            if (fs->mission) {
                float s = static_cast<float>(h) / 1080.f, cx = static_cast<float>(w) * 0.5f;
                auto& m = *fs->mission;
                if (!m.objective.empty()) hud.text(cx, 70 * s, 16 * s, m.objective, {0.55f, 0.85f, 1.f, 0.95f}, TextAlign::Center);
                if (!m.comms.empty())
                    hud.text(cx, 100 * s, 15 * s, m.comms.front().speaker + "  (talking)", {0.9f, 0.9f, 0.6f, 0.95f}, TextAlign::Center);
                if (auto who = fs->talk_partners(); !who.empty() && !fs->offer_open() && !fs->room.scene)
                    hud.text(cx, 130 * s, 16 * s, "T = TALK TO " + fs->talk_partner_name(who.front()), {1, 0.85f, 0.4f, 1},
                             TextAlign::Center);
                if (fs->offer_open()) {
                    // The offer: its title and text in a panel, and the question.
                    float pw = 760 * s, px = cx - pw * 0.5f, py = static_cast<float>(h) * 0.22f, ts = 14 * s, lh = 22 * s;
                    auto lines = HudBatch::wrap_text(ts, fs->offer_text(), pw - 40 * s);
                    if (lines.size() > 14) lines.resize(14);
                    float ph = 110 * s + static_cast<float>(lines.size()) * lh;
                    hud.rect(px, py, pw, ph, {0.02f, 0.06f, 0.12f, 0.85f});
                    hud.rect_outline(px, py, pw, ph, 1.5f * s, {0.35f, 0.6f, 0.85f, 0.9f});
                    hud.text(cx, py + 18 * s, 18 * s, m.title.empty() ? std::string("MISSION OFFER") : m.title, {0.9f, 0.95f, 1, 1},
                             TextAlign::Center);
                    float y = py + 56 * s;
                    for (auto& l : lines) {
                        hud.text(px + 20 * s, y, ts, l, {0.75f, 0.85f, 0.95f, 0.95f});
                        y += lh;
                    }
                    hud.text(cx, py + ph - 34 * s, 20 * s, "ACCEPT MISSION?  Y = YES   N = NO", {1, 0.85f, 0.4f, 1},
                             TextAlign::Center);
                }
            }
        }
        else if (fs->show_map) game::build_nav_map(hud, layout, fs->nav_map(renderer.system()));
        else if (!fs->space_scene)  // a cutscene shows the picture without the flight HUD
            game::build_flight_hud(hud, layout, hud_cfg, cam, fs->ship.pos, fs->hud_state(renderer.system(), cursor_x, cursor_y));
        if (!base_screen && !fs->show_map && fs->mission) {
            // Mission lines: the current objective, who is on the radio, and the outcome.
            auto& m = *fs->mission;
            float s = static_cast<float>(h) / 1080.f, cx = static_cast<float>(w) * 0.5f;
            HudColor text{0.55f, 0.85f, 1.f, 0.95f}, call{0.9f, 0.9f, 0.6f, 0.95f};
            if (!m.objective.empty()) hud.text(cx, 70 * s, 16 * s, m.objective, text, TextAlign::Center);
            if (!m.comms.empty()) hud.text(cx, 100 * s, 15 * s, m.comms.front().speaker + "  (radio)", call, TextAlign::Center);
            if (!m.result.empty()) hud.text(cx, static_cast<float>(h) * 0.35f, 26 * s, m.result, {1, 0.85f, 0.4f, 1}, TextAlign::Center);
        }
        if (fs->popup_open() && !fs->space_scene && !(fs->docked() && fs->room.scene)) {
            // The mission's message box, centred, with its button.
            float s = static_cast<float>(h) / 1080.f, cx = static_cast<float>(w) * 0.5f;
            float pw = 620 * s, px = cx - pw * 0.5f, py = static_cast<float>(h) * 0.3f, ts = 14 * s, lh = 22 * s;
            auto lines = HudBatch::wrap_text(ts, fs->popup_text(), pw - 40 * s);
            if (lines.size() > 16) lines.resize(16);
            float ph = 110 * s + static_cast<float>(lines.size()) * lh;
            hud.rect(px, py, pw, ph, {0.02f, 0.06f, 0.12f, 0.9f});
            hud.rect_outline(px, py, pw, ph, 1.5f * s, {0.35f, 0.6f, 0.85f, 0.9f});
            hud.text(cx, py + 18 * s, 18 * s, fs->popup_title(), {0.9f, 0.95f, 1, 1}, TextAlign::Center);
            float y = py + 56 * s;
            for (auto& l : lines) {
                hud.text(px + 20 * s, y, ts, l, {0.75f, 0.85f, 0.95f, 0.95f});
                y += lh;
            }
            hud.text(cx, py + ph - 34 * s, 18 * s, fs->mission->popup->buttons.front() + "  (ENTER)", {1, 0.85f, 0.4f, 1},
                     TextAlign::Center);
        }
        renderer.set_hud(&hud);
        if (!base_screen && !fs->show_map && !fs->space_scene && hud_cfg.style == game::HudStyle::Classic)
            for (auto& d : game::classic_hud_models(layout, hud_cfg, fs->win_fovx))
                renderer.draw_hud_model(fs->hud_model(renderer, d.model), d.px, d.py, d.ppu, d.tint);
    }
    renderer.render(cmd, target, w, h, *view, settings, time);
    renderer.set_room(nullptr);
}

int run(const Args& args) {
    Vfs vfs;
    for (std::size_t i = 0; i < args.mounts.size(); ++i) vfs.mount(args.mounts[i], i == 0 ? "base" : args.mounts[i]);
    Universe universe(vfs);
    DataFiles files;
    const auto exe_dir = find_exe_dir(args);
    GameStrings strings = load_strings(exe_dir, files);
    Factions factions(vfs);
    PetalDb petal(vfs);
    PilotDb pilots(vfs);

    const bool offscreen = !args.screenshot.empty();
    if (offscreen) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
    // Sound: one stereo 16-bit stream that pulls from the mixer. Screenshot runs stay silent.
    game::Mixer mixer(44100);
    SDL_AudioStream* audio = nullptr;
    // (a screenshot run opens one only when SDL_AUDIO_DRIVER asks, e.g. "dummy" for tests)
    if ((!offscreen || SDL_getenv("SDL_AUDIO_DRIVER")) && !args.no_sound && SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SDL_AudioSpec spec{SDL_AUDIO_S16, 2, mixer.rate()};
        audio = SDL_OpenAudioDeviceStream(
            SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
            [](void* user, SDL_AudioStream* stream, int additional, int) {
                auto* mx = static_cast<game::Mixer*>(user);
                std::vector<std::int16_t> buf(static_cast<std::size_t>(additional) / sizeof(std::int16_t));
                mx->mix(buf.data(), buf.size() / 2);
                SDL_PutAudioStreamData(stream, buf.data(), static_cast<int>(buf.size() * sizeof(std::int16_t)));
            },
            &mixer);
        if (audio) SDL_ResumeAudioStreamDevice(audio);
        else SDL_Log("sound: %s", SDL_GetError());
    }

    SDL_Window* window = nullptr;
    if (!offscreen) {
        window = SDL_CreateWindow("Sterrenvaarder", args.width, args.height, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!window) throw std::runtime_error(SDL_GetError());
    }
    int rc = 0;
    {
        Gpu gpu(window);
        SDL_Log("GPU driver: %s", gpu.driver());
        Renderer renderer(gpu, vfs, universe);
        Uint64 t0 = SDL_GetTicksNS();
        renderer.load_system(args.system);
        SDL_Log("loaded %s in %.2f s: %zu objects", args.system.c_str(), (SDL_GetTicksNS() - t0) / 1e9,
                renderer.system().objects.size());

        Camera cam;
        place_default_camera(cam, renderer.system());
        if (args.has_camera) cam.pos = args.camera;
        if (args.has_look) cam.look_at(args.look);
        RenderSettings settings = args.settings;

        std::unique_ptr<ShipDatabase> ships;
        std::unique_ptr<EffectDb> fx_db;
        std::unique_ptr<Economy> econ;
        std::unique_ptr<FlightSession> fs;
        if (!args.free) {
            ships = std::make_unique<ShipDatabase>(vfs, files);
            econ = std::make_unique<Economy>(vfs, files);
            fs = std::make_unique<FlightSession>();
            fs->econ = econ.get();
            fs->strings = &strings;
            fs->factions = &factions;
            fs->vfs = &vfs;
            fs->petal = &petal;
            fs->shipdb = ships.get();
            fs->pilots = &pilots;
            fs->traffic_on = !args.no_traffic;
            fs->characters_on = !args.no_characters;
            fs->mixer = &mixer;
            fs->show_map = args.show_map;
            auto fx_files = files.effects;
            fx_files.insert(fx_files.end(), files.explosions.begin(), files.explosions.end());
            fx_db = std::make_unique<EffectDb>(vfs, fx_files);
            fx_db->add_fuses(files.fuses);
            fs->fxdb = fx_db.get();
            renderer.add_effect_textures("fx/beam.txm");
            auto start = read_new_character(vfs);
            fs->player.credits = start ? start->money : 2000;
            const auto start_rep = initial_rep(exe_dir, factions, start);
            fs->player.rep = start_rep;
            // Field of view: the chase camera's fovx from cameras.ini was defined for 4:3.
            // Keep that vertical angle and let wider screens see more to the sides (Hor+).
            float fovx = 70;
            if (vfs.exists("cameras.ini"))
                for (auto& sec : parse_ini(vfs.read("cameras.ini")))
                    if (auto* e = sec.find("fovx"); e && !e->values.empty()) {
                        if (iequals(sec.name, "ChaseCamera")) fovx = e->values[0].as_float();
                        else if (iequals(sec.name, "WinCamera")) fs->win_fovx = e->values[0].as_float();
                    }
            if (args.fov > 0) fovx = std::clamp(args.fov, 40.f, 120.f);
            cam.fov_y = 2.f * std::atan(std::tan(fovx * 3.14159265f / 360.f) * 0.75f);
            fs->flight_fov_y = cam.fov_y;
            fs->universe = &universe;
            fs->spawn(renderer.system(), args);
            set_ship(*fs, *ships, vfs, renderer, args, args.ship, {}, true);
            // A new game without --mission begins as the original's does: in space where
            // EXE/NewPlayer.FL puts the player, with its first story mission.
            std::optional<StoryStart> story;
            if (args.new_game && args.mission.empty() && args.load.empty() && !args.system_given && !exe_dir.empty())
                if (auto f = find_ci(exe_dir, "newplayer.fl"); !f.empty()) {
                    auto b = read_file(f);
                    story = read_new_player(decode_fl_file(b));
                    if (story && story->mission.empty()) story.reset();
                }
            if (!args.mission.empty()) fs->start_mission(vfs, args.mission);
            else if (story && !fs->start_mission(vfs, story->mission)) story.reset();
            fs->player.system = renderer.system().nickname;
            if (!args.load.empty()) {
                auto p = read_save_file(args.load);
                if (!p) throw std::runtime_error("cannot read save " + args.load);
                if (p->rep.empty()) p->rep = start_rep;
                apply_player(*fs, *p, *ships, vfs, renderer, cam, args);
                std::ifstream f(args.load, std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                for (auto& sec : parse_text_ini(text))
                    if (iequals(sec.name, "Mission")) fs->restore_mission(vfs, sec);
                // Saved aboard a mission ship (the Osiris): it is there again now the mission is.
                if (!p->base.empty() && !fs->docked() && fs->bring_base_ship(p->base) && fs->dock_at_base(renderer.system(), p->base))
                    SDL_Log("docked again at %s", p->base.c_str());
                // And the ship the mission waits for the player to dock with.
                if (fs->mission && fs->mission->runner)
                    for (const char* cnd : {"BaseEnter", "LocEnter"})
                        for (auto& c : fs->mission->runner->waiting_on(cnd)) fs->bring_base_ship(iequals(cnd, "BaseEnter") ? c.arg(0) : c.arg(1));
            } else if (args.new_game || (fs->mission && !args.system_given)) {
                std::string msn_base, msn_room, msn_solar;  // where --mission begins
                if (!start) throw std::runtime_error("characters/newcharacter.ini not found");
                game::PlayerState p;
                p.credits = start->money;
                p.base = start->base;
                p.system = econ->base(start->base) ? econ->base(start->base)->system : args.system;
                p.ship = args.ship_given ? args.ship : start->ship;
                p.loadout = args.ship_given ? std::string() : start->loadout;
                p.rep = start_rep;
                // --mission on its own: begin where the mission does (the original carries
                // the player over from the mission before).
                if (story) {
                    p.system = story->system;
                    p.base.clear();
                    p.position = Vec3{static_cast<float>(story->pos[0]), static_cast<float>(story->pos[1]),
                                      static_cast<float>(story->pos[2])};
                    SDL_Log("new game: %s begins in %s", fs->mission->name.c_str(), p.system.c_str());
                } else if (fs->mission && !args.system_given) {
                    if (auto pl = fs->mission_place(*fs->mission)) {
                        msn_base = pl->base;
                        msn_room = pl->room;
                        msn_solar = pl->solar;
                        p.system = fs->base_system(pl->base);
                    }
                    // Aboard a mission object: put it into space first, then dock there.
                    p.base = msn_solar.empty() && !msn_base.empty() ? msn_base : msn_solar.empty() ? p.base : "";
                    SDL_Log("mission %s starts in %s%s%s%s%s", fs->mission->name.c_str(), p.system.c_str(),
                            msn_base.empty() ? "" : " at ", msn_base.c_str(), msn_room.empty() ? "" : ", ", msn_room.c_str());
                }
                apply_player(*fs, p, *ships, vfs, renderer, cam, args);
                if (story) {
                    Mat4 m = Mat4::euler_deg({story->rotate[0], story->rotate[1], story->rotate[2]});
                    fs->ship.orient = game::Quat::look({-m.at(0, 2), -m.at(1, 2), -m.at(2, 2)}, {m.at(0, 1), m.at(1, 1), m.at(2, 1)});
                    fs->cam_orient = fs->ship.orient;
                }
                if (!msn_solar.empty()) {
                    fs->spawn_solar(*fs->mission, msn_solar);
                    if (!fs->dock_at_base(renderer.system(), msn_base)) SDL_Log("cannot dock aboard %s", msn_solar.c_str());
                }
                if (fs->docked() && !msn_room.empty()) fs->base_room = msn_room;
            }
            if (args.credits >= 0) fs->player.credits = args.credits;
            if (args.rank >= 0) fs->player.rank = args.rank;
            for (auto& [g, v] : args.reps) fs->player.rep[g] = v;
            SDL_Log("factions: %zu, player standing with %zu", factions.size(), fs->player.rep.size());
            fs->update_contacts(renderer.system());
            if (!fs->docked()) fs->next_target();
            fs->update_camera(cam, 1.0);
            SDL_Log("ship %s: top speed %.0f m/s, cruise %.0f m/s", fs->arch->nickname.c_str(), fs->model.params().max_speed(),
                    fs->model.params().cruise_speed);
        }
        HudBatch hud;
        // HUD layout: built-in defaults, then sterrenvaarder/hud.ini from the data layers
        // (so a mod can ship one), then --hud-config, then --hud-aspect.
        game::HudConfig hud_cfg;
        auto apply_hud = [&](std::string_view text, const std::string& from) {
            for (auto& w : hud_cfg.apply_ini(text)) SDL_Log("%s: %s", from.c_str(), w.c_str());
        };
        if (vfs.exists("sterrenvaarder/hud.ini")) {
            auto b = vfs.read("sterrenvaarder/hud.ini");
            apply_hud(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()), "hud.ini");
        }
        if (!args.hud_config.empty()) {
            std::ifstream f(args.hud_config, std::ios::binary);
            if (!f) throw std::runtime_error("cannot read " + args.hud_config);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            apply_hud(text, args.hud_config);
        }
        if (args.hud_aspect >= 0) hud_cfg.max_aspect = args.hud_aspect;

        // HUD font: the one fonts.ini names for the HUD (Agency FB) from the player's own system,
        // else our bundled open font (Saira Condensed, SIL OFL), else the stroke font.
        std::optional<FontAtlas> hud_font;
        if (args.hud_font != "stroke") {
            std::string family = "Agency FB";
            if (vfs.exists("fonts/fonts.ini")) {
                auto styles = parse_fonts_ini(parse_ini(vfs.read("fonts/fonts.ini")));
                if (auto* st = find_font_style(styles, "HudSmall"); st && !st->font.empty()) family = st->font;
            }
            std::vector<std::string> files;
            if (!args.hud_font.empty()) {
                if (std::filesystem::exists(args.hud_font)) files.push_back(args.hud_font);
                else family = args.hud_font;
            }
            if (auto sys = find_system_font(family)) files.push_back(*sys);
            else SDL_Log("font %s is not installed; using the bundled font", family.c_str());
            if (const char* base = SDL_GetBasePath())
                files.push_back(std::string(base) + "fonts/saira-condensed/SairaCondensed-Medium.ttf");
            for (auto& file : files) {
                std::ifstream f(file, std::ios::binary);
                std::vector<std::uint8_t> ttf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                if (ttf.empty()) continue;
                if ((hud_font = bake_font_atlas(Bytes(ttf)))) {
                    SDL_Log("HUD font: %s (%s)", hud_font->family.c_str(), file.c_str());
                    break;
                }
            }
        }
        renderer.set_hud_font(hud_font ? &*hud_font : nullptr);

        // Optional post-processing look: off unless postfx.ini or the command line turns it on.
        auto apply_postfx = [&](std::string_view text, const std::string& from) {
            for (auto& w : settings.post.apply_ini(text)) SDL_Log("%s: %s", from.c_str(), w.c_str());
        };
        if (vfs.exists("sterrenvaarder/postfx.ini")) {
            auto b = vfs.read("sterrenvaarder/postfx.ini");
            apply_postfx(std::string_view(reinterpret_cast<const char*>(b.data()), b.size()), "postfx.ini");
        }
        if (!args.postfx_config.empty()) {
            std::ifstream f(args.postfx_config, std::ios::binary);
            if (!f) throw std::runtime_error("cannot read " + args.postfx_config);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            apply_postfx(text, args.postfx_config);
        }
        if (!args.postfx_preset.empty() && !PostFx::preset(args.postfx_preset, settings.post))
            SDL_Log("unknown look preset %s", args.postfx_preset.c_str());
        if (settings.post.enabled) SDL_Log("post-processing look on");

        if (offscreen) {
            float cx = args.width * 0.5f + args.cursor_x * args.height * 0.5f;
            float cy = args.height * 0.5f + args.cursor_y * args.height * 0.5f;
            if (fs) {
                // Scripted flight so screenshots show the ship in motion.
                fs->input.throttle = args.throttle;
                fs->input.cruise = args.cruise;
                fs->input.steer = game::mouse_steer(args.cursor_x, args.cursor_y);
                fs->firing = args.fire;
                // --dock: autopilot there, once the ship is in space and the object exists
                // (a mission may spawn it after launch).
                bool dock_sent = false, thorn_sent = false;
                auto try_dock = [&] {
                    if (dock_sent || args.dock.empty() || fs->docked() || !fs->object_named(renderer.system(), args.dock)) return;
                    dock_sent = true;
                    for (std::size_t i = 0; i < fs->contacts.size(); ++i) fs->contacts[i].selected = false;
                    fs->contacts.push_back({args.dock, {}, 0, true});
                    fs->target = static_cast<int>(fs->contacts.size() - 1);
                    fs->dock_request(renderer.system());
                    SDL_Log("autopilot to %s: %s", args.dock.c_str(), fs->nav_status().c_str());
                };
                try_dock();
                // Docked runs start on the chosen base screen tab (and its room).
                if (fs->docked() && args.tab > 0 && args.tab_at < 0) fs->set_tab(static_cast<FlightSession::Tab>(std::clamp(args.tab, 0, 3)));
                for (double t = 0; t < args.sim; t += 1.0 / 60) {
                    auto steps = args.later_tabs;
                    steps.insert(steps.begin(), {args.tab, args.tab_at});
                    for (auto [n, when] : steps)
                        if (when >= 0 && t < when && t + 1.0 / 60 >= when && fs->docked()) {
                            if (n < 0) fs->leave_dealer();
                            else fs->set_tab(static_cast<FlightSession::Tab>(std::clamp(n, 0, 3)));
                        }
                    advance_room(*fs, renderer, t);
                    if (args.autoplay) {
                        std::string was = fs->autoplay_doing;
                        if (fs->docked()) fs->autoplay_docked(renderer.system(), 1.f / 60);
                        else fs->autoplay(renderer.system());
                        if (fs->autoplay_doing != was)
                            SDL_Log("autoplay at %.0f s: %s (at %.0f, %.0f, %.0f)", t, fs->autoplay_doing.empty() ? "idle" : fs->autoplay_doing.c_str(),
                                    fs->ship.pos.x, fs->ship.pos.y, fs->ship.pos.z);
                    }
                    bool nav_owns = fs->update_nav(renderer.system(), 1.0 / 60);
                    if (!nav_owns) fs->model.update(fs->ship, fs->input, 1.0 / 60);
                    handle_jump(*fs, renderer, cam);
                    handle_story(*fs, renderer, cam);
                    apply_pending_ship(*fs, *ships, vfs, renderer, args);
                    fs->pending_save.clear();  // runs without a window keep the player's saves as they are
                    if (!args.until_mission.empty() && fs->mission && iequals(fs->mission->name, args.until_mission)) {
                        SDL_Log("--until-mission: %s runs at %.0f s", fs->mission->name.c_str(), t);
                        break;
                    }
                    if (args.win >= 0 && t < args.win && t + 1.0 / 60 >= args.win && fs->mission) {
                        SDL_Log("--win: %s succeeds", fs->mission->name.c_str());
                        fs->mission->next_in = 0.01f;
                    }
                    fs->update_camera(cam, 1.0 / 60);
                    if (!args.autoplay) fs->aim_dir = aim_through(cam, cx, cy, static_cast<float>(args.width), static_cast<float>(args.height));
                    if (args.npc_die >= 0 && t < args.npc_die && t + 1.0 / 60 >= args.npc_die)
                        for (auto& n : fs->npcs) n.body.hull = 0;
                    if (args.unhurt) fs->body.hull_floor = fs->body.player_floor = std::max(fs->body.hull_floor, 1.f);
                    bool was_alive = fs->body.alive();
                    fs->update_combat(1.0 / 60);
                    if (was_alive && !fs->body.alive()) SDL_Log("the player is destroyed at %.0f s", t);
                    if (!audio) {  // no device pulls the mixer: drain it, or finished sounds pile up
                        static std::vector<std::int16_t> sink(735 * 2);
                        mixer.mix(sink.data(), 735);
                    }
                    if (!args.answer.empty() && fs->offer_open()) fs->answer_offer(iequals(args.answer, "accept"));
                    if (!args.answer.empty() && fs->docked() && !fs->room.scene && !fs->talk_partners().empty()) fs->talk();
                    if (!args.answer.empty() && fs->popup_open() && !(fs->docked() && fs->room.scene)) fs->close_popup();
                    if (args.launch >= 0 && t < args.launch && t + 1.0 / 60 >= args.launch && fs->docked())
                        fs->dock_request(renderer.system());
                    if (!fs->docked()) try_dock();
                    if (!args.thorn.empty() && !fs->docked() && !thorn_sent) {
                        thorn_sent = true;
                        auto comma = args.thorn.find(',');
                        fs->call_thorn(args.thorn.substr(0, comma), comma == std::string::npos ? "Player" : args.thorn.substr(comma + 1));
                    }
                }
                for (auto& [good, n] : args.buys) {
                    const Good* g = econ->good(good);
                    game::TradeResult res;
                    if (g && g->category == GoodCategory::Ship) res = game::buy_ship(*econ, fs->player, good);
                    else if (g && g->category == GoodCategory::Equipment && n >= 0) res = game::buy_equipment(*econ, fs->player, good);
                    else if (g && g->category == GoodCategory::Equipment) {
                        res = game::TradeResult::NoneOwned;
                        for (std::size_t i = 0; i < fs->player.equipment.size(); ++i)
                            if (iequals(fs->player.equipment[i].item, good)) {
                                res = game::sell_equipment(*econ, fs->player, i);
                                break;
                            }
                    } else res = n >= 0 ? game::buy(*econ, fs->player, good, n) : game::sell(*econ, fs->player, good, -n);
                    if (res == game::TradeResult::Ok && g && g->category != GoodCategory::Commodity)
                        refit(*fs, *ships, vfs, renderer, args, false);
                    fs->trade_msg = game::trade_message(res);
                    SDL_Log("trade %s %d: %s, credits %lld", good.c_str(), n, fs->trade_msg.c_str(), static_cast<long long>(fs->player.credits));
                }
                if (fs->docked() && args.tab > 0 && args.tab_at < 0) {
                    std::string msg = fs->trade_msg;
                    fs->set_tab(static_cast<FlightSession::Tab>(std::clamp(args.tab, 0, 3)));
                    fs->trade_msg = msg;
                }
                if (!args.save_file.empty()) save_game(*fs, renderer, args.save_file);
                fs->update_contacts(renderer.system());
                SDL_Log("after %.1f s: %s in %s at %.0f, %.0f, %.0f", args.sim, fs->nav_status().c_str(),
                        renderer.system().nickname.c_str(), fs->ship.pos.x, fs->ship.pos.y, fs->ship.pos.z);
                SDL_Log("  scene %s, popup %s, autoplay: %s", fs->space_scene ? "on" : "off", fs->popup_open() ? "open" : "none", fs->autoplay_doing.c_str());
                SDL_Log("  room scene %d, pending %s, offer %d, talk %zu, room %s", fs->room.scene ? 1 : 0, fs->room.pending_scene.c_str(), fs->offer_open() ? 1 : 0, fs->talk_partners().size(), fs->mission_room().c_str());
                if (fs->mission && !fs->mission->maneuver_off.empty()) {
                    std::string off;
                    for (auto& k : fs->mission->maneuver_off) off += " " + k;
                    SDL_Log("  maneuvers off:%s", off.c_str());
                }
                if (fs->mission) SDL_Log("  %zu radio calls queued%s%s", fs->mission->comms.size(), fs->mission->comms.empty() ? "" : ", first ", fs->mission->comms.empty() ? "" : fs->mission->comms.front().line.c_str());
                if (fs->mission) {
                    auto& m = *fs->mission;
                    int fired = 0;
                    for (auto& t : m.script.triggers) fired += m.runner->fired(t.nickname);
                    std::string un;
                    for (auto& u : m.unhandled) un += u + " ";
                    for (auto& t : m.script.triggers)
                        if (m.runner->active(t.nickname))
                            SDL_Log("  waiting: %s (%s) in %s", t.nickname.c_str(),
                                    t.conditions.empty() ? "-" : t.conditions[0].name.c_str(), t.system.c_str());
                    int held = 0;
                    for (auto& n : fs->npcs) held += n.held_off;
                    if (fs->enemy_clamp >= 0) SDL_Log("  enemy clamp %d: %d held off", fs->enemy_clamp, held);
                    SDL_Log("mission: %d of %zu triggers fired, %zu ships, objective '%s', not handled yet: %s", fired,
                            m.script.triggers.size(), fs->npcs.size(), m.objective.c_str(), un.c_str());
                }
                {
                    int live = 0, gone = 0;
                    std::map<std::string, int> names;
                    for (auto& n : fs->npcs)
                        if (n.mission_name.rfind("~traffic", 0) == 0) {
                            if (n.body.alive()) { ++live; ++names[n.name]; } else ++gone;
                        }
                    std::string list;
                    for (auto& [k, v] : names) list += k + " x" + std::to_string(v) + ", ";
                    if (live || gone) SDL_Log("traffic: %d ships around, %d gone: %s", live, gone, list.c_str());
                }
                if (fs->mixer) SDL_Log("space sounds: %d one-shots, %d spoken lines (%d nags), %d ship hums started, engine hum %s", fs->space_sounds, fs->lines_spoken, fs->nags_given, fs->npc_hums_started, fs->ship_sound.rumble ? "on" : "off");
                if (!fs->npcs.empty()) SDL_Log("player hull %.0f / %.0f, shield %.0f; %d shield hits, %zu wreck parts", fs->body.hull, fs->body.max_hull, fs->body.shield, fs->shield_hits, fs->wrecks.size());
                for (auto& n : fs->npcs)
                    SDL_Log("  %s: %s, hull %.0f / %.0f, %.0f m away, %s order %zu/%zu%s", n.name.c_str(),
                            !n.body.alive() ? "destroyed" : n.ai ? std::string(game::FighterAi::name(n.ai->state())).c_str() : "test AI",
                            n.body.hull, n.body.max_hull, (n.ship.pos - fs->ship.pos).length(), n.faction.c_str(), n.order_step,
                            n.orders.size(), n.order_step < n.orders.size() ? (" " + n.orders[n.order_step].name).c_str() : "");
                for (auto& ms : fs->msn_solars)
                    if (ms.destructible && fs->solar_here(ms)) {
                        int aimed = 0;
                        for (auto& n : fs->npcs)
                            if (n.body.alive() && fs->is_warship(n))
                                if (auto b = fs->npc_big_foe(n, -1, 1e9); b && b->id == ms.body.id) ++aimed;
                        SDL_Log("  solar %s: hull %.0f / %.0f, %.0f m away, %d warships against it", ms.nickname.c_str(), ms.body.hull,
                                ms.body.max_hull, (ms.pos - fs->ship.pos).length(), aimed);
                    }
                for (auto& n : fs->npcs)
                    if (n.body.alive())
                        if (auto f = fs->npc_foe(n))
                            for (auto& o : fs->npcs)
                                if (o.body.id == f->id) SDL_Log("  %s fights %s at %.0f m", n.name.c_str(), o.name.c_str(), f->dist);
            }
            renderer.set_output_format(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM);
            auto* out = gpu.render_target(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, args.width, args.height);
            auto* cmd = SDL_AcquireGPUCommandBuffer(gpu.device());
            render_frame(gpu, renderer, cmd, out, args.width, args.height, cam, settings, args.sim, fs.get(), hud_cfg, cx, cy,
                         hud);
            SDL_SubmitGPUCommandBuffer(cmd);
            Image img;
            img.width = args.width;
            img.height = args.height;
            img.rgba = gpu.download_rgba8(out, args.width, args.height);
            auto png = encode_png(img);
            std::ofstream(args.screenshot, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            auto& st = renderer.stats();
            SDL_Log("wrote %s (%dx%d): %d objects drawn, %d beyond draw distance, %d draw calls, %d triangles",
                    args.screenshot.c_str(), args.width, args.height, st.objects_drawn, st.culled_by_lod, st.draw_calls, st.triangles);
            if (fs) SDL_Log("ship speed %.1f m/s", fs->ship.speed());
            SDL_ReleaseGPUTexture(gpu.device(), out);
        } else {
            renderer.set_output_format(SDL_GetGPUSwapchainTextureFormat(gpu.device(), window));
            bool running = true, looking = false;
            double speed = 300.0;
            Uint64 last = SDL_GetTicksNS();
            double time = 0;
            while (running) {
                SDL_Event e;
                while (SDL_PollEvent(&e)) {
                    if (e.type == SDL_EVENT_QUIT) running = false;
                    else if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) running = false;
                    else if (e.type == SDL_EVENT_KEY_DOWN && (e.key.key == SDLK_F11 || (args.free && e.key.key == SDLK_F)))
                        SDL_SetWindowFullscreen(window, !(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
                    else if (fs && e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                        if (e.key.key == SDLK_SPACE) fs->mouse_flight = !fs->mouse_flight;
                        else if (e.key.key == SDLK_RETURN && fs->space_scene) fs->space_scene.reset();
                        else if (e.key.key == SDLK_RETURN && fs->popup_open()) fs->close_popup();
                        else if (e.key.key == SDLK_T) fs->next_target();
                        else if (e.key.key == SDLK_B && !fs->docked()) fs->tractor(!(e.key.mod & SDL_KMOD_SHIFT));
                        else if (e.key.key == SDLK_M && !fs->docked()) fs->show_map = !fs->show_map;
                        else if (e.key.key == SDLK_F3) fs->dock_request(renderer.system());
                        else if (e.key.key == SDLK_F4 && !fs->docked()) fs->formation_request();
                        else if (e.key.key == SDLK_F5) save_game(*fs, renderer, save_path(args));
                        else if (e.key.key == SDLK_F9) {
                            if (auto p = read_save_file(save_path(args))) {
                                apply_player(*fs, *p, *ships, vfs, renderer, cam, args);
                                fs->trade_msg = "GAME LOADED";
                            }
                        } else if (fs->docked() && (e.key.key == SDLK_UP || e.key.key == SDLK_DOWN)) {
                            fs->select_row(e.key.key == SDLK_UP ? -1 : 1);
                        } else if (fs->docked() && e.key.key == SDLK_T && !fs->room.scene) {
                            fs->talk();
                        } else if (fs->docked() && fs->offer_open() && (e.key.key == SDLK_Y || e.key.key == SDLK_N)) {
                            fs->answer_offer(e.key.key == SDLK_Y);
                        } else if (fs->docked() && e.key.key >= SDLK_1 && e.key.key <= SDLK_4) {
                            fs->set_tab(static_cast<FlightSession::Tab>(e.key.key - SDLK_1));
                        } else if (fs->docked() && e.key.key == SDLK_0) {
                            fs->leave_dealer();
                        } else if (fs->docked() && (e.key.key == SDLK_RIGHT || e.key.key == SDLK_LEFT)) {
                            fs->trade(e.key.key == SDLK_RIGHT ? 1 : -1, (e.key.mod & SDL_KMOD_SHIFT) != 0);
                            if (fs->refit_needed) {
                                fs->refit_needed = false;
                                refit(*fs, *ships, vfs, renderer, args, false);
                            }
                        }
                        else if (e.key.key == SDLK_Z) { fs->input.throttle = 0; fs->input.cruise = false; }
                        else if (e.key.key == SDLK_W && (e.key.mod & SDL_KMOD_SHIFT)) fs->input.cruise = !fs->input.cruise;
                        else if (e.key.key == SDLK_S) fs->input.cruise = false;
                    } else if (!fs && e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_RIGHT) {
                        looking = true;
                        SDL_SetWindowRelativeMouseMode(window, true);
                    } else if (!fs && e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_RIGHT) {
                        looking = false;
                        SDL_SetWindowRelativeMouseMode(window, false);
                    } else if (!fs && e.type == SDL_EVENT_MOUSE_MOTION && looking) {
                        cam.yaw -= e.motion.xrel * 0.003f;
                        cam.pitch = std::clamp(cam.pitch - e.motion.yrel * 0.003f, -1.55f, 1.55f);
                    } else if (!fs && e.type == SDL_EVENT_MOUSE_WHEEL) {
                        speed = std::clamp(speed * (e.wheel.y > 0 ? 1.25 : 0.8), 10.0, 200000.0);
                    }
                }
                Uint64 now = SDL_GetTicksNS();
                double dt = (now - last) / 1e9;
                last = now;
                time += dt;
                const bool* keys = SDL_GetKeyboardState(nullptr);

                int ww = 0, wh = 0;
                SDL_GetWindowSize(window, &ww, &wh);
                float mx = 0, my = 0;
                SDL_GetMouseState(&mx, &my);
                if (fs) {
                    auto& in = fs->input;
                    bool shift = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
                    if (keys[SDL_SCANCODE_W] && !shift) in.throttle = std::min(1.f, in.throttle + static_cast<float>(dt) * 1.2f);
                    if (keys[SDL_SCANCODE_S]) in.throttle = std::max(-1.f, in.throttle - static_cast<float>(dt) * 1.2f);
                    in.strafe_x = (keys[SDL_SCANCODE_D] ? 1.f : 0.f) - (keys[SDL_SCANCODE_A] ? 1.f : 0.f);
                    float roll = (keys[SDL_SCANCODE_Q] ? 1.f : 0.f) - (keys[SDL_SCANCODE_E] ? 1.f : 0.f);
                    float half = wh > 0 ? wh * 0.5f : 1.f;
                    in.steer = fs->mouse_flight ? game::mouse_steer((mx - ww * 0.5f) / half, (my - wh * 0.5f) / half) : Vec3{};
                    in.steer.z = roll;
                    bool nav_owns = fs->update_nav(renderer.system(), dt);
                    if (!nav_owns) fs->model.update(fs->ship, in, dt);
                    handle_jump(*fs, renderer, cam);
                    handle_story(*fs, renderer, cam);
                    apply_pending_ship(*fs, *ships, vfs, renderer, args);
                    if (!fs->pending_save.empty()) {  // the mission's autosave, next to the quick save
                        std::string q = save_path(args);
                        std::string dir = q.substr(0, q.find_last_of("/\\") + 1);
                        save_game(*fs, renderer, args.save_file.empty() ? dir + "autosave.ini" : args.save_file);
                        SDL_Log("autosave (%s)", fs->pending_save.c_str());
                        fs->pending_save.clear();
                    }
                    fs->update_camera(cam, dt);
                    fs->firing = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
                    fs->aim_dir = aim_through(cam, mx, my, static_cast<float>(ww), static_cast<float>(wh));
                    fs->update_combat(dt);
                    fs->update_contacts(renderer.system());
                } else {
                    double v = speed * dt * (keys[SDL_SCANCODE_LSHIFT] ? 10.0 : 1.0);
                    Vec3 f = cam.forward(), r = cam.right();
                    auto move = [&](Vec3 d, double amt) { cam.pos = cam.pos + DVec3{d.x, d.y, d.z} * amt; };
                    if (keys[SDL_SCANCODE_W]) move(f, v);
                    if (keys[SDL_SCANCODE_S]) move(f, -v);
                    if (keys[SDL_SCANCODE_D]) move(r, v);
                    if (keys[SDL_SCANCODE_A]) move(r, -v);
                    if (keys[SDL_SCANCODE_E]) move({0, 1, 0}, v);
                    if (keys[SDL_SCANCODE_Q]) move({0, 1, 0}, -v);
                }

                auto* cmd = SDL_AcquireGPUCommandBuffer(gpu.device());
                SDL_GPUTexture* swap = nullptr;
                Uint32 w = 0, h = 0;
                if (SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window, &swap, &w, &h) && swap && w && h) {
                    // Mouse is in window points; the swapchain may be in pixels (HiDPI).
                    float sx = ww > 0 ? static_cast<float>(w) / ww : 1.f, sy = wh > 0 ? static_cast<float>(h) / wh : 1.f;
                    render_frame(gpu, renderer, cmd, swap, w, h, cam, settings, time, fs.get(), hud_cfg, mx * sx, my * sy,
                                 hud);
                }
                SDL_SubmitGPUCommandBuffer(cmd);
            }
        }
    }
    if (window) SDL_DestroyWindow(window);
    if (audio) SDL_DestroyAudioStream(audio);
    SDL_Quit();
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(parse_args(argc, argv));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
