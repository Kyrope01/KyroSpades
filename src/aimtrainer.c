#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aimtrainer.h"
#include "camera.h"
#include "chunk.h"
#include "config.h"
#include "common.h"
#include "demo.h"
#include "map.h"
#include "network.h"
#include "player.h"
#include "water.h"
#include "weapon.h"
#include "window.h"

static bool active;
static struct GameState saved_gamestate;
static float saved_fog[4];
static struct {
    int local_player_id;
    int camera_mode;
    float camera_x, camera_y, camera_z;
    float rot_x, rot_y, cross_x, cross_y, muzzle_x, muzzle_y;
    struct Position view_offset;
    int health, blocks, grenades;
    unsigned char lasttool;
    unsigned char ammo, ammo_reserved;
    unsigned char reload_inprogress;
    float reload_start, weapon_last_shot;
    int button_map[3];
} saved_view;
enum Difficulty { EASY, MEDIUM, HARD, PRO, DIFFICULTY_COUNT };
static const struct DifficultyConfig {
    const char* name;
    int targets;
    float multiplier;
} modes[DIFFICULTY_COUNT] = {
    {"easy", 16, 0.1F}, {"medium", 25, 0.5F}, {"hard", 30, 1.0F}, {"pro", 40, 1.5F},
};
static enum Difficulty difficulty;
static struct Target {
    int hp;
    float respawn, move_timer;
    int strafe;
} targets[AIMTRAINER_MAX_TARGETS + 1];
static struct Challenge {
    enum { PRACTICE, COUNTDOWN, RUNNING } phase;
    double start, finish;
    int kills, shots, hits, streak, points;
} challenge;

static float random_unit(void) { return (float)rand() / (float)RAND_MAX; }

/* The arena centre is the map centre: the raised platform inside the ringed
   moat in maps/shot0560.vxl. The trainee spawns on it and every target heads
   for that fixed point instead of chasing the player. */
static const float center_x = 256.0F, center_z = 256.0F;
/* Match the standing collision hull in player_boxclipmove (0.9 + 1.35). */
#define STANDING_CLEARANCE 2.25F
static float standing_y(float x, float z) {
    return map_height_at((int)x, (int)z) + 1.0F + STANDING_CLEARANCE;
}

bool aimtrainer_active(void) { return active; }

static void place_player(struct Player* p, float x, float y, float z) {
    p->pos.x = p->physics.eye.x = x;
    p->pos.y = p->physics.eye.y = y;
    p->pos.z = p->physics.eye.z = z;
}

static void spawn_target(int id, float angle) {
    struct Player* p = &players[id];
    player_reset(p);
    targets[id] = (struct Target){.hp = 100, .move_timer = random_unit()};
    p->input.keys.sprint = difficulty >= MEDIUM;
    float max_radius = fminf(240.0F, fmaxf(14.0F, settings.render_distance - 0.75F));
    float min_radius = 14.0F;
    float sx = center_x, sz = center_z;
    for(int attempt = 0; attempt < 8; ++attempt) {
        float a = attempt == 0 ? angle : 6.28318531F * random_unit();
        float dist = min_radius + (max_radius - min_radius) * random_unit();
        float x = cosf(a), z = sinf(a);
        sx = center_x + x * dist;
        sz = center_z + z * dist;
        /* Never spawn over the moat water: it would kill the bot instantly. */
        if(!map_isair((int)floorf(sx), (int)WATER_LEVEL, (int)floorf(sz)))
            break;
    }
    place_player(p, sx, standing_y(sx, sz), sz);
    float odx = center_x - sx, odz = center_z - sz;
    float olen = hypotf(odx, odz);
    if(olen > 0.001F) { odx /= olen; odz /= olen; }
    p->orientation.x = odx;
    p->orientation.y = 0;
    p->orientation.z = odz;
    p->orientation_smooth = p->orientation;
    p->team = TEAM_2;
    p->held_item = TOOL_SPADE;
    p->connected = p->alive = 1;
    p->sound.feet_started_cycle = game_time();
    snprintf(p->name, sizeof(p->name), "Target %02d", id);
    player_prev_snap(id);
}

static void reset_targets(enum Difficulty next) {
    difficulty = next;
    for(int id = 1; id <= AIMTRAINER_MAX_TARGETS; ++id)
        players[id].alive = players[id].connected = 0;
    const int count = modes[difficulty].targets;
    float phase = random_unit();
    for(int id = 1; id <= count; ++id)
        spawn_target(id, 6.28318531F * (phase + (id - 1.0F) / count));
}

bool aimtrainer_start(void) {
    if(active || network_connected)
        return false;
    if(!map_load_aimtrainer())
        return false;
    saved_gamestate = gamestate;
    memcpy(saved_fog, fog_color, sizeof(saved_fog));
    saved_view.local_player_id = local_player_id;
    saved_view.camera_mode = camera_mode;
    saved_view.camera_x = camera_x; saved_view.camera_y = camera_y; saved_view.camera_z = camera_z;
    saved_view.rot_x = camera_rot_x; saved_view.rot_y = camera_rot_y;
    saved_view.cross_x = camera_crosshair_rot_x; saved_view.cross_y = camera_crosshair_rot_y;
    saved_view.muzzle_x = camera_muzzle_rot_x; saved_view.muzzle_y = camera_muzzle_rot_y;
    saved_view.view_offset = view_offset;
    saved_view.health = local_player_health;
    saved_view.blocks = local_player_blocks;
    saved_view.grenades = local_player_grenades;
    saved_view.lasttool = local_player_lasttool;
    saved_view.ammo = local_player_ammo;
    saved_view.ammo_reserved = local_player_ammo_reserved;
    saved_view.reload_inprogress = weapon_reload_inprogress;
    saved_view.reload_start = weapon_reload_start;
    saved_view.weapon_last_shot = weapon_last_shot;
    memcpy(saved_view.button_map, button_map, sizeof saved_view.button_map);
    memset(&gamestate, 0, sizeof(gamestate));
    gamestate.gamemode_type = GAMEMODE_TC; /* No bases, flags or objectives. */
    gamestate.team_1 = (struct Team){"Trainee", 255, 255, 255};
    gamestate.team_2 = (struct Team){"Targets", 26, 255, 0};
    fog_color[0] = fog_color[1] = fog_color[2] = 0.55F;

    player_init();
    local_player_id = 0;
    local_player_health = 100;
    local_player_blocks = local_player_grenades = 0;
    local_player_lasttool = TOOL_GUN;
    memset(button_map, 0, sizeof(button_map));
    struct Player* p = &players[0];
    place_player(p, center_x, standing_y(center_x, center_z), center_z);
    p->connected = p->alive = 1;
    p->team = TEAM_1;
    p->weapon = WEAPON_RIFLE;
    p->orientation = (struct Orientation){0, 0, 1};
    p->orientation_smooth = p->orientation;
    snprintf(p->name, sizeof(p->name), "%s", settings.name);
    p->item_disabled = p->item_showup = window_time() - 1.0F;
    p->items_show = 0;
    p->physics.lastclimb = game_time() - 1.0F;
    player_prev_snap(0);
    view_offset = (struct Position){0};
    weapon_set(false);
    camera_mode = CAMERAMODE_FPS;
    camera_rot_x = 0.0F;
    camera_rot_y = 1.57079633F;
    camera_crosshair_rot_x = camera_muzzle_rot_x = camera_rot_x;
    camera_crosshair_rot_y = camera_muzzle_rot_y = camera_rot_y;
    camera_x = center_x;
    camera_y = p->pos.y + player_height(p);
    camera_z = center_z;

    challenge = (struct Challenge){0};
    reset_targets(EASY);
    active = true;
    chunk_rebuild_all();
    return true;
}

void aimtrainer_stop(void) {
    if(!active)
        return;
    active = false;
    player_init();
    gamestate = saved_gamestate;
    memcpy(fog_color, saved_fog, sizeof(saved_fog));
    local_player_id = saved_view.local_player_id;
    camera_mode = saved_view.camera_mode;
    camera_x = saved_view.camera_x; camera_y = saved_view.camera_y; camera_z = saved_view.camera_z;
    camera_rot_x = saved_view.rot_x; camera_rot_y = saved_view.rot_y;
    camera_crosshair_rot_x = saved_view.cross_x; camera_crosshair_rot_y = saved_view.cross_y;
    camera_muzzle_rot_x = saved_view.muzzle_x; camera_muzzle_rot_y = saved_view.muzzle_y;
    view_offset = saved_view.view_offset;
    local_player_health = saved_view.health;
    local_player_blocks = saved_view.blocks;
    local_player_grenades = saved_view.grenades;
    local_player_lasttool = saved_view.lasttool;
    local_player_ammo = saved_view.ammo;
    local_player_ammo_reserved = saved_view.ammo_reserved;
    weapon_reload_inprogress = saved_view.reload_inprogress;
    weapon_reload_start = saved_view.reload_start;
    weapon_last_shot = saved_view.weapon_last_shot;
    memcpy(button_map, saved_view.button_map, sizeof button_map);
}

static int parse_difficulty(const char* name) {
    for(int i = 0; i < DIFFICULTY_COUNT; ++i)
        if(strcmp(name, modes[i].name) == 0)
            return i;
    return -1;
}

bool aimtrainer_command(const char* text) {
    if(!active)
        return false;
    char cmd[32], arg[32], extra[2];
    int fields = sscanf(text, " /%31s %31s %1s", cmd, arg, extra);
    if(fields < 1)
        return false;
    bool timed = strcmp(cmd, "challenge") == 0 || strcmp(cmd, "chalenge") == 0;
    int mode = timed ? (fields == 2 ? parse_difficulty(arg) : -1) : parse_difficulty(cmd);
    if(!timed && mode < 0)
        return false;
    if(mode < 0 || (!timed && fields != 1)) {
        chat_add(0, rgb(255, 210, 140), timed ? "Usage: /challenge <easy|medium|hard|pro>" : "Use the difficulty command without arguments.");
        return true;
    }
    if(challenge.phase != PRACTICE) {
        chat_add(0, rgb(255, 210, 140), "Finish the current challenge before changing difficulty or starting another.");
        return true;
    }
    reset_targets(mode);
    if(timed) {
        double now = window_time();
        challenge = (struct Challenge){.phase = COUNTDOWN, .start = now + 3, .finish = now + 63};
    } else {
        char message[80];
        snprintf(message, sizeof(message), "Aim Trainer: %s (%d bots)", modes[mode].name, modes[mode].targets);
        chat_add(0, rgb(255, 255, 255), message);
    }
    return true;
}

void aimtrainer_update_clock(void) {
    if(!active || challenge.phase == PRACTICE)
        return;
    double now = window_time();
    if(now >= challenge.finish) {
        float accuracy = challenge.shots ? 100.0F * challenge.hits / challenge.shots : 0.0F;
        float final_points = challenge.points * modes[difficulty].multiplier;
        char message[160];
        snprintf(message, sizeof(message), "%s: %d kills | %.1f%% accuracy | %.1f points (%d x %.1f)",
                 modes[difficulty].name, challenge.kills, accuracy, final_points,
                 challenge.points, modes[difficulty].multiplier);
        chat_add(0, rgb(255, 255, 255), message);
        chat_showpopup(message, 8.0F, rgb(255, 255, 255));
        challenge.phase = PRACTICE;
    } else if(now >= challenge.start) {
        challenge.phase = RUNNING;
    }
}

bool aimtrainer_status(char* text, size_t size) {
    if(!active || challenge.phase == PRACTICE)
        return false;
    double now = window_time();
    if(challenge.phase == COUNTDOWN)
        snprintf(text, size, "%s challenge starts in %d", modes[difficulty].name,
                 (int)ceil(fmax(0.0, challenge.start - now)));
    else
        snprintf(text, size, "%ds  |  %d kills  |  %d points",
                 (int)ceil(fmax(0.0, challenge.finish - now)), challenge.kills, challenge.points);
    return true;
}

bool aimtrainer_can_fire(void) { return !active || challenge.phase != COUNTDOWN; }

static void remove_target(int id) {
    players[id].alive = players[id].connected = 0;
    targets[id].respawn = 0.35F;
}

void aimtrainer_damage(int id, int damage) {
    if(!active || challenge.phase == COUNTDOWN || id < 1 || id > modes[difficulty].targets
       || !players[id].alive || damage <= 0)
        return;
    targets[id].hp -= damage;
    if(targets[id].hp > 0)
        return;
    remove_target(id);
    if(challenge.phase == RUNNING) {
        ++challenge.kills;
        ++challenge.points;
        ++challenge.streak;
        if(challenge.streak == 3) challenge.points += 2;
        if(challenge.streak == 5) challenge.points += 5;
    }
}

void aimtrainer_record_shot(bool hit) {
    if(!active || challenge.phase != RUNNING)
        return;
    ++challenge.shots;
    if(hit) ++challenge.hits;
    else challenge.streak = 0;
}

void aimtrainer_tick(float dt) {
    if(!active || challenge.phase == COUNTDOWN)
        return;
    for(int id = 1; id <= modes[difficulty].targets; ++id) {
        struct Player* p = &players[id];
        struct Target* bot = &targets[id];
        if(!p->alive) {
            bot->respawn -= dt;
            if(bot->respawn <= 0.0F)
                spawn_target(id, 6.28318531F * random_unit());
            continue;
        }
        bot->move_timer -= dt;
        if(difficulty >= HARD && bot->move_timer <= 0.0F) {
            bot->move_timer = 0.35F + random_unit() * 0.9F;
            bot->strafe = random_unit() < 0.5F ? -1 : 1;
            if(difficulty == PRO && !p->physics.airborne) {
                p->input.keys.crouch = random_unit() < 0.30F;
                p->physics.jump = !p->input.keys.crouch && random_unit() < 0.45F;
            }
        }
        float dx = center_x - p->pos.x, dz = center_z - p->pos.z;
        float distance = hypotf(dx, dz);
        /* Always walk straight at the centre. Crossing the moat now kills
           instantly in the water check below; do not park on a guard ring. */
        if(distance > 0.001F) {
            p->orientation.x = dx / distance;
            p->orientation.z = dz / distance;
        }
        p->input.keys.up = distance > 0.001F;
        p->input.keys.left = p->input.keys.up && bot->strafe < 0;
        p->input.keys.right = p->input.keys.up && bot->strafe > 0;
        p->input.keys.sprint = difficulty >= MEDIUM && !p->input.keys.crouch;
        player_move(p, dt, id);
        /* Kill instantly the moment the column directly beneath the bot is
           the moat water (air at WATER_LEVEL), regardless of its height. */
        int bx = (int)floorf(p->pos.x);
        int bz = (int)floorf(p->pos.z);
        if(map_isair(bx, (int)WATER_LEVEL, bz)) {
            remove_target(id);
            if(challenge.phase == RUNNING)
                --challenge.points;
        }
    }
}
