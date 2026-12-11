/*
	Copyright (c) 2026 KyroSpades contributors

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

/* The embedded tower defense server, second stone: THE HORDE.

   A faithful port of the XRspades Tower Defense host (Sources/Training
   at xrs_td), grunts alone this stone: the waves the field raises, the
   walkers that walk them, the teeth that meet the core, and the words
   - chats, trails, vetoes - the whole of it speaks. Everything the
   XRspades server runs, the same numbers, the same order, the same
   prose on the wire, so the client needs no second dialect.

   What runs here, in the order the source runs it:
   - the map is served carrying its core: the column at the cell the
     map's settings name (or the map's heart, on the nearest land),
     two blocks on a named foot, three on the top of unnamed ground,
     always the builders' violet 0x7F3080FF, and the CTF book points
     the intel and the tent at it so the client draws the objective;
   - the settings file beside the map - python-lite, the map's own
     name with .txt - names the core's cell and up to ten zombie
     spawn sites; sites unnamed leave the field its own four corners;
   - the horde itself (td_horde.c) reads the columns, floods its
     fields, ranks the corners, and raises each wave in a clearing on
     the way in;
   - every walker is a body the physics (td_physics.c) steps at
     1/60 s, steered by the port of the source's own steer: heel
     prints, the pack's single file, the strayed read, the dig
     licences, the stuck clocks, the fling, the mercy of the road;
   - the teeth meet the core on its own ground - a bite a 0.8 s, ten
     off the core, an alarm a 4 s - and any person within three;
   - the defenders' own shots the client never reports (it sends no
     Hit), so the server casts them itself: the eye's ray against the
     walkers' bands, the spade's reach as melee, and the TD rule that
     nobody runs dry - the magazine refills behind every answer;
   - the ways in said as paths (smoke sub 2), a front a colour, the
     reading blinked at the source's own beat;
   - the veto: the sphere around the core in silence, and the field's
     own word - "That block would seal the last way in." - on every
     build and line that would close the last door.

   What this stone does not carry yet, as the source has it and the
   stones to come will port it: the specials (the spitter, the
   leaper, the tank, the healer, the boomer), the hunt field, the
   grenades and their craters, the sentry guns, the store, the ping of
   a streaming spawn, and the record book. Grenades a client throws
   are read and shelved: the client animates its own throw, and the
   burst this host does not speak.

   Coordinates are the wire's own throughout: x east, y north, z
   top-down, positions the hip the PositionData carries. */

#include <enet/enet.h>
#include <pthread.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "libdeflate.h"
#include "libvxl.h"
#include "log.h"
#include "file.h"
#include "player.h"
#include "smoke_ext.h"
#include "td_server.h"
#include "td_horde.h"
#include "td_physics.h"
#include "config.h"

#define TD_SERVER_PORT 32890
#define TD_SERVER_MAP_CHUNK 1024
#define TD_SERVER_MAX_NAME 16
#define TD_CORE_ZONE_RADIUS 5
#define TD_CORE_RESEND_SECONDS 5

/* The walkers: ids 4 through 253. The host is the id 0 the client
   already is and its fellow defenders hold the ids one to three,
   so the horde's own bounds start above the seats at the table.
   The source's own bounds, the wave's whole weight. */
#define TD_ZOMBIE_MAX 250
#define TD_ZOMBIE_ID_FIRST 4
#define TD_ZOMBIE_ID_LAST (TD_ZOMBIE_ID_FIRST + TD_ZOMBIE_MAX - 1)
#define TD_HEEL_N 64
#define TD_TICK (1.0 / 60.0)
#define TD_UPDATE_EVERY 6 /* world updates: ten a second */

/* The extension the outfits ride, and its packet. */
#define TD_EXT_OUTFIT_ID 0x35
#define TD_EXT_PIEMENU_ID 0x31
#define TD_EXT_TEAMPLAY_ID 48
#define TD_PACKET_PIEMENU_ID 0x71
#define TD_PACKET_TEAMPLAY_ID 112
#define TD_TEAMPLAY_REASON_MAX 64
#define TD_PING_DURATION 10.0F
#define TD_PING_INTERVAL 1.0
#define TD_PACKET_SETOUTFIT_ID 117
#define TD_PACKET_CRUSH_KICK_ID 40 /* the client's own word for the bite's kick */
#define TD_OUTFIT_ZOMBIE 64

/* The specials of the horde, the source's own stand: one brute a
   kind, its face the outfit number the client draws it by, its fall
   paying its bounty above the grunt rate, the wave it first stands
   on, and the plan that grows it - a percentile a chance kind rolls
   a place a wave, a count kind standing one on its first wave and
   climbing from its grow wave. The boomer owns no place in the
   plan: it walks only the rounds its tuning gives it whole. The
   tank wears the plain Zombie set as a placeholder, until its own
   model stands. */
enum {
	TD_SPECIAL_SPITTER,
	TD_SPECIAL_TANK,
	TD_SPECIAL_HEALER,
	TD_SPECIAL_LEAPER,
	TD_SPECIAL_BREAKER,
	TD_SPECIAL_BOOMER,
	TD_SPECIAL_COUNT
};
typedef struct {
	const char* name;
	int outfit;
	int bounty;
	int first_wave;
	int chance;
	int chance_grow;
	int rolls_wave;
	int rolls_every;
	int every_wave;
	int grow_wave;
	int grow_every;
	int grows_to;
	int keeps;
} td_special_tuning;
static const td_special_tuning td_specials[TD_SPECIAL_COUNT] = {
	{"Spitter", 65, 5, 3, 0, 0, 0, 0, 0, 4, 1, 0, 100},
	{"Tank", 69, 10, 3, 0, 0, 0, 0, 0, 3, 1, 0, 20},
	{"Healer", 67, 8, 10, 0, 0, 0, 0, 0, 10, 3, 0, 100},
	{"Leaper", 66, 6, 7, 40, 4, 10, 3, 0, 0, 0, 0, 100},
	{"Breaker", 68, 7, 8, 60, 0, 0, 0, 0, 0, 0, 0, 100},
	{"Boomer", 70, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
};
/* The breath of the Spitter, the tuning the source stands: how often
   a spit may leave it, the span it picks its person from and the
   floor inside it no arc owes its target, the pace the arc rides at,
   and the stand it keeps - the acid works from its own ground, and
   a landing more than a breath's reach afoot of its aim reports a
   wall on the way, and the stand is worth nothing until the walker
   has moved to a line the acid can fly again. */
#define TD_SPIT_EVERY 2.5
#define TD_SPIT_RANGE 30
#define TD_SPIT_MIN 3
#define TD_SPIT_SPEED 10.0f
#define TD_SPIT_OFF_SHUT 3.0f
#define TD_SPIT_HOLD 30.0f
/* The specials a wave stands queue here, one or more brutes taking
   the due treads of the wave beside the grunts; the wave's own size
   is the ceiling the queue never needs past. */
#define TD_SPECIAL_DUE_MAX TD_H_MAX_ZOMBIES
/* The leaper's hunt, the tuning the source stands: the share in a
   hundred the door draws a hunter at, the seconds between leaps, the
   ceiling of the coil's squat, how distant a perch it aims from the
   person, how distant the person stands before the two flights begin
   at all, the lift a flight gives the sky, and the rise a perch must
   stand above the person's own ground. The sprint is the run a
   hunter runs while the hunted is far off. */
#define TD_LEAPER_HUNT_CHANCE 100
#define TD_HUNT_SPRINT 6.0f
#define TD_LEAP_EVERY 8.0
#define TD_LEAP_HOLD 1.0
#define TD_LEAP_PERCH 30
#define TD_LEAP_COUNTRY 50
#define TD_LEAP_LIFT 0.25f
#define TD_PERCH_RISE 4
/* The boomer's own rounds and wick, the tuning the source stands: the
   wave its rounds first stand on, the stride between them, and the
   share in a hundred the round's spawn is thinned to, for its treads
   are boomers alone; the fuse the wick counts once lit, the reach a
   person lights it at, the stretch the blink goes plain red for, the
   toll the core pays when the burst reaches its ground, the reach of
   the short chase the walker presses inside, and the patience against
   a wall that lights the wick on its own. */
#define TD_BOOMER_WAVE_FIRST 6
#define TD_BOOMER_WAVE_EVERY 5
#define TD_BOOMER_WAVE_SCALE 60
#define TD_BOOMER_FUSE 8.0
#define TD_BOOMER_ARM 10
#define TD_BOOMER_RED_LEAD 5.0
#define TD_BOOMER_CORE_HURT 30
#define TD_BOOMER_CHASE 30.0f
#define TD_BOOMER_STUCK 1.0
/* The healer's own clocks and words, the tuning the source stands: the
   beat its mend and its beds ride, the span a shadow keeps (a healer
   with nobody to follow takes its place behind the walker nearest it
   inside this many blocks), and the reach it reads the hurt in. The
   pace of the mend itself is a sentry's own: the second level gun's
   damage over its interval, a beat at a time. */
#define TD_HEAL_BEAT 0.5
#define TD_HEAL_JOIN 24.0f
#define TD_HEALER_REACH 20.0f
/* The breaker's own words, the tuning the source stands: the distance
   the charge turns back to a walk, the pace of the stroke the siege
   cuts at, the band around the core its line begins only inside, and
   the strips and the shoulder the flight stroke clears when the core
   stands over the walker's head. */
#define TD_BREAKER_CHARGE 24.0f
#define TD_BREAKER_STROKE 1.5
#define TD_BREAKER_DIG_RANGE 50.0f
#define TD_BREAKER_FLIGHT_DEPTH 3
#define TD_BREAKER_LANE_MARGIN 3

/* The kill types and the tools, the wire's own words. */
#define TD_KILL_WEAPON 0
#define TD_KILL_HEADSHOT 1
#define TD_KILL_MELEE 2
#define TD_KILL_GRENADE 3
#define TD_KILL_FALL 4
#define TD_KILL_CLASS_CHANGE 6 /* the reference's own: the class swap's coin */
#define TD_TOOL_SPADE 0
#define TD_TOOL_BLOCK 1
#define TD_TOOL_WEAPON 2
#define TD_BUILD_BLOCK 0
#define TD_DESTROY_BLOCK 1
/* The hand the core's own works wear on the wire, the guns' own id. */
#define TD_CORE_PAINTER 254
#define TD_TEAM_SPECTATOR 255 /* the bench's own word, the client's TEAM_SPECTATOR */

/* The guns' own ladders, one row a rung - the source's own numbers
   (WeaponTiers.h kGuns), rung 0 the classic table the worlds the
   store never stood in fight with, rungs 1 to 4 the store's. A rung
   carries its own cadence, magazine, reserve, reload and damage a
   body band; the recoil is the client's own kick, the shotgun's
   reload a shell a step. The server pays the damage and holds the
   cadence out of the row the store's word climbed the class to, so
   the numbers a gun fights with are the rung's own, never the
   stock's. */
typedef struct {
	float delay;
	int clip, stock;
	float reload_time;
	int slow;
	int damage[4];
	float recoil;
} td_gun_spec;

static const td_gun_spec td_guns[3][5] = {
	{ /* rifle: the stock gun, the M14, the Ballista, the Rifolver,
	     the SV99 */
		{0.5F, 10, 50, 2.5F, 0, {49, 100, 33, 33}, 1.0F},
		{0.5F, 5, 25, 2.5F, 0, {39, 80, 26, 26}, 1.0F},
		{0.4545F, 7, 35, 2.5F, 0, {59, 120, 40, 40}, 1.0F},
		{0.3571F, 10, 50, 2.5F, 0, {78, 160, 53, 53}, 1.0F},
		{0.3125F, 12, 60, 2.5F, 0, {98, 200, 66, 66}, 1.0F},
	},
	{ /* SMG: the stock gun, the MP5K, the AK-47, the M4 Magpul,
	     the M134 */
		{0.11F, 30, 120, 2.5F, 0, {29, 75, 18, 18}, 1.0F},
		{0.11F, 18, 72, 2.5F, 0, {17, 45, 11, 11}, 0.5F},
		{0.1F, 24, 96, 2.5F, 0, {29, 75, 18, 18}, 2.0F},
		{0.0917F, 32, 128, 2.5F, 0, {35, 90, 22, 22}, 1.0F},
		{0.0611F, 240, 480, 2.5F, 0, {41, 105, 25, 25}, 2.0F},
	},
	{ /* shotgun: the classic table, the stock shape, the SPAS-12,
	     the Remington; the fourth rung is the third again: the
	     shotgun's ladder stops at three, and the row keeps the
	     table square */
		{1.0F, 6, 48, 0.5F, 1, {27, 37, 16, 16}, 1.0F},
		{1.0F, 6, 48, 0.5F, 1, {22, 30, 13, 13}, 1.0F},
		{1.0F, 8, 64, 0.5F, 1, {32, 44, 19, 19}, 1.0F},
		{1.0F, 12, 96, 0.5F, 1, {54, 74, 32, 32}, 1.0F},
		{1.0F, 12, 96, 0.5F, 1, {54, 74, 32, 32}, 1.0F},
	},
};

/* The spade's own ladder, indexed by rung: the stock spade, the
   ladder's floor, the Bastard Sword, the Lightsaber - the reach of
   the swing, what it does to what stands in it, and its bite on a
   block. The rungs climb with the dresses the store sells. */
typedef struct {
	float range;
	int melee_damage;
	float chip;
} td_spade_spec;

static const td_spade_spec td_spades[4] = {
	{1.0F, 100, 1.0F},   /* the stock spade */
	{1.0F, 100, 1.0F},   /* rung 1: the ladder's floor, the stock shape */
	{1.5F, 100, 1.0F},   /* rung 2: a longer arm */
	{1.5F, 200, 2.0F},   /* rung 3: the long arm, the doubled bite */
};

/* The fronts' own colours, one a corner, RGB packed as the source
   holds them. */
static const uint32_t td_front_colour[TD_H_SITES] = {
	0xFF8000, 0xFF38B8, 0x3098FF, 0xFFE530, 0xFF2828,
	0x40FF40, 0x00F0E8, 0xB050FF, 0xC8FF40, 0x20D0A0
};

/* ------------------------------------------------------------------ */
/* the store: the catalogue, the coin of the horde                      */
/* ------------------------------------------------------------------ */

/* The store's own catalogue, the wire's own indices - the same 38
   cards the client's shelf reads, the skus its /buy words carry, the
   prices its pak words say. The server is the only place a Zedcred is
   counted, so the wire says the prices again: the shelf can never
   show another number than the one the buy charges. */
#define TD_STORE_ITEMS 38
#define TD_STORE_NONE 255
enum {
	TD_STORE_WEAPON = 0,      /* arg: the gun unlocked */
	TD_STORE_GUN_DAMAGE,      /* arg: the gun paid a damage band */
	TD_STORE_AMMO,
	TD_STORE_GRENADES,
	TD_STORE_HEALTH,
	TD_STORE_BLOCKS,
	TD_STORE_MAX_HP,          /* arg: the bonus, permanent */
	TD_STORE_SPEED,           /* arg: the percent, permanent */
	TD_STORE_CORE_REPAIR,     /* arg: the health mended */
	TD_STORE_CORE_MAX_HP,     /* arg: the plating, permanent */
	TD_STORE_TURRET,          /* arg: the level (a later stone) */
	TD_STORE_WEAPON_SKIN      /* arg: the gun dressed */
};
typedef struct {
	const char* sku;
	const char* label;
	int price;
	unsigned char category;
	unsigned char effect;
	unsigned char arg;
	unsigned char max_level; /* 255: a consumable, always another */
	unsigned char prereq;    /* TD_STORE_NONE: none */
} td_store_item;
static const td_store_item td_store_catalog[TD_STORE_ITEMS] = {
	{"rifle", "Rifle", 0, 0, TD_STORE_WEAPON, 0, 1, TD_STORE_NONE},
	{"smg", "SMG", 20, 0, TD_STORE_WEAPON, 1, 1, TD_STORE_NONE},
	{"shotgun", "Shotgun", 30, 0, TD_STORE_WEAPON, 2, 1, TD_STORE_NONE},
	{"rifle_dmg1", "Rifle: heavy round", 25, 1, TD_STORE_GUN_DAMAGE, 0, 1, 0},
	{"rifle_dmg2", "Rifle: heaviest", 40, 1, TD_STORE_GUN_DAMAGE, 0, 1, 3},
	{"smg_dmg1", "SMG: heavy round", 30, 1, TD_STORE_GUN_DAMAGE, 1, 1, 1},
	{"smg_dmg2", "SMG: heaviest", 45, 1, TD_STORE_GUN_DAMAGE, 1, 1, 5},
	{"shotgun_dmg1", "Shotgun: buck shot", 35, 1, TD_STORE_GUN_DAMAGE, 2, 1, 2},
	{"shotgun_dmg2", "Shotgun: slug", 50, 1, TD_STORE_GUN_DAMAGE, 2, 1, 7},
	{"ammo", "Ammo refill", 5, 1, TD_STORE_AMMO, 0, 255, TD_STORE_NONE},
	{"grenades", "Grenade", 6, 1, TD_STORE_GRENADES, 1, 255, TD_STORE_NONE},
	{"hp1", "Tough skin I", 15, 1, TD_STORE_MAX_HP, 25, 1, TD_STORE_NONE},
	{"hp2", "Tough skin II", 25, 1, TD_STORE_MAX_HP, 25, 1, 11},
	{"hp3", "Tough skin III", 40, 1, TD_STORE_MAX_HP, 25, 1, 12},
	{"speed1", "Light feet I", 20, 1, TD_STORE_SPEED, 10, 1, TD_STORE_NONE},
	{"speed2", "Light feet II", 35, 1, TD_STORE_SPEED, 10, 1, 14},
	{"health", "Field dressing", 8, 1, TD_STORE_HEALTH, 0, 255, TD_STORE_NONE},
	{"blocks", "Block bundle", 4, 1, TD_STORE_BLOCKS, 10, 255, TD_STORE_NONE},
	{"repair", "Patch the core", 12, 2, TD_STORE_CORE_REPAIR, 25, 255, TD_STORE_NONE},
	{"core_hp1", "Core plating I", 18, 2, TD_STORE_CORE_MAX_HP, 25, 1, TD_STORE_NONE},
	{"core_hp2", "Core plating II", 30, 2, TD_STORE_CORE_MAX_HP, 25, 1, 19},
	{"core_hp3", "Core plating III", 50, 2, TD_STORE_CORE_MAX_HP, 25, 1, 20},
	{"turret1", "Sentry: SMG", 5, 2, TD_STORE_TURRET, 1, 255, TD_STORE_NONE},
	{"turret2", "Sentry: MG", 10, 2, TD_STORE_TURRET, 2, 255, 22},
	{"turret3", "Sentry: Minigun", 30, 2, TD_STORE_TURRET, 3, 255, 23},
	{"rifle_lvl1", "M14 Battle Rifle", 0, 0, TD_STORE_WEAPON_SKIN, 0, 1, TD_STORE_NONE},
	{"rifle_lvl2", "Ballista", 100, 0, TD_STORE_WEAPON_SKIN, 0, 1, 25},
	{"rifle_lvl3", "Rifolver", 250, 0, TD_STORE_WEAPON_SKIN, 0, 1, 26},
	{"smg_lvl1", "MP5K", 0, 0, TD_STORE_WEAPON_SKIN, 1, 1, TD_STORE_NONE},
	{"smg_lvl2", "AK-47", 100, 0, TD_STORE_WEAPON_SKIN, 1, 1, 28},
	{"smg_lvl3", "M4 Magpul", 250, 0, TD_STORE_WEAPON_SKIN, 1, 1, 29},
	{"shotgun_lvl2", "SPAS-12", 100, 0, TD_STORE_WEAPON_SKIN, 2, 1, TD_STORE_NONE},
	{"shotgun_lvl3", "Remington", 300, 0, TD_STORE_WEAPON_SKIN, 2, 1, 31},
	{"spade_lvl2", "Bastard Sword", 300, 0, TD_STORE_WEAPON_SKIN, 3, 1, TD_STORE_NONE},
	{"spade_lvl3", "Lightsaber", 600, 0, TD_STORE_WEAPON_SKIN, 3, 1, 33},
	{"rpg", "RPG-7", 400, 0, TD_STORE_WEAPON_SKIN, 4, 1, TD_STORE_NONE},
	{"rifle_lvl4", "SV99 Forest Camo", 500, 0, TD_STORE_WEAPON_SKIN, 0, 1, 27},
	{"smg_lvl4", "M134 Minigun", 500, 0, TD_STORE_WEAPON_SKIN, 1, 1, 30}
};

/* The coin of the horde, the source's own numbers: a grunt's bounty,
   the purse a first rise opens, and the pay of a wave, the bonus plus
   the wave's own number. */
#define TD_STORE_PER_KILL 1
#define TD_STORE_START 24
#define TD_STORE_WAVE_BONUS 10

/* The sentries' own tables, the source's own numbers: how far the gun
   looks and how often, what its word costs and what taking it down
   returns. A pillar of two real blocks the server aims and fires -
   the entity only the play upon them. */
#define TD_TURRET_MAX 32
/* A sentry's own name on the wire starts above the seats: one to
   three are a fellow's own at the table, and a gun never answers to
   a defender's name. The td_turret_ids_above_seats guard breaks the
   build the day it stops holding. */
#define TD_TURRET_ID_FIRST 4
#define TD_TURRET_RANGE 48.0f
#define TD_TURRET_SCAN 0.25
#define TD_TURRET_PLACE_RANGE 8.0f
#define TD_TURRET_PRICE_BASE 5
#define TD_TURRET_PRICE_STEP 2
#define TD_TURRET_REFUND_PCT 70
static const int td_turret_damage[3] = {2, 5, 5};
static const double td_turret_interval[3] = {0.17, 0.17, 0.066};
/* the stand's own levers, the /difficulty word's: the guns' bite and
   the wave's pay, worn as asked - the tuning as written at normal */
#define TD_DIFFICULTY_EASY_TURRET 1.4f
#define TD_DIFFICULTY_EASY_WAVE 2.0f
#define TD_DIFFICULTY_HARD_TURRET 0.8f
#define TD_DIFFICULTY_HARD_WAVE 0.5f
/* the core's own gap: a breath between two of its mends */
#define TD_CORE_MEND_GAP 1.5
enum { TD_DIFFICULTY_NORMAL, TD_DIFFICULTY_EASY, TD_DIFFICULTY_HARD };
static int td_difficulty = TD_DIFFICULTY_NORMAL;
/* The difficulty's own two levers, read where the guns bite and the
   wave pays: the tuning as written, worn to the stand. */
static float td_difficulty_turret_scale(void) {
	if(td_difficulty == TD_DIFFICULTY_EASY)
		return TD_DIFFICULTY_EASY_TURRET;
	if(td_difficulty == TD_DIFFICULTY_HARD)
		return TD_DIFFICULTY_HARD_TURRET;
	return 1.0f;
}

static float td_difficulty_wave_pay(void) {
	if(td_difficulty == TD_DIFFICULTY_EASY)
		return TD_DIFFICULTY_EASY_WAVE;
	if(td_difficulty == TD_DIFFICULTY_HARD)
		return TD_DIFFICULTY_HARD_WAVE;
	return 1.0f;
}

/* One shot's hurt, the table's own number worn to the stand. */
static int td_difficulty_turret_damage(int level) {
	const int idx = level >= 1 && level <= 3 ? level - 1 : 0;
	return (int)((float)td_turret_damage[idx] * td_difficulty_turret_scale()
	             + 0.5f);
}

static const int td_turret_upgrade[2] = {10, 30};
static const unsigned td_turret_colour[3] = {0x00BE00u, 0x008C00u, 0x005000u};

static int td_zc = 0;              /* Zedcreds in hand */
static int td_zc_staked = 0;       /* the purse opens once, at the first rise */
static unsigned char td_store_level[TD_STORE_ITEMS];
static int td_gun_damage_bonus[3];/* a paid band, by gun */
static int td_max_hp_bonus = 0;
static int td_player_grenades = 3;
static int td_player_blocks = 50;
static double td_core_mend_last = -2.0; /* the core's own restock clock */
/* the store's sent state is kept per seat now, with the seat
   purses below: one purse, one shelf and one sent word a holder */

/* The person the mode hosts: one seat, the id the client already
   holds, its body the physics steps between its own reports. */
static struct {
	unsigned char team;
	unsigned char weapon;
	unsigned char blue, green, red;
	char name[TD_SERVER_MAX_NAME + 1];
	int spawned;
	int alive;
	int hp;
	int tool;
	int primary, secondary;
	double next_shot;
	td_physics_body body;
	td_physics_input input;
} td_player;

/* One walker: a body, its clocks, and the ring of prints its heels
   owe the line behind it. */
typedef struct {
	int used, alive, id, hp;
	td_physics_body body;
	td_physics_input input;
	int ahead_id;      /* the one it follows, -1 the head of its line */
	int spawn_corner;  /* the front it rose on, -1 a rover */
	int special;       /* the brute it is, -1 the plain tread */
	int off_ledger;    /* stood by a hand: the wave keeps no count of it */
	int outfit;        /* the face the wire knows it by, 0 the plain Zombie */
	int bounty;        /* Zedcreds above the grunt rate its fall pays */
	double next_spit;  /* the spitter's clock: when its next breath may leave */
	int spit_warned;   /* the plume lit for the spit about to fly */
	float spit_off;    /* how far the last breath fell from its aim */
	int hunts;         /* the leaper drawn a hunter of the living at its door */
	int leap_stage;    /* the leap's leg: 0 the ground, 1 the perch flight,
	                      2 the coil, 3 the pounce */
	double leap_until; /* when the leg it stands on ends */
	double leap_due;   /* how long it was meant to last */
	double leap_ready; /* the earliest the chase may ask for its perch again */
	float leap_to[3];  /* where a flight lands */
	double bomb_at;    /* the boomer's wick: -1 unlit, else the burst's moment */
	double bomb_beat_at; /* the next blink of the wick's own count */
	int bomb_red;      /* the shade the blink stands on */
	double hide_dust;  /* the tank's hide: the share of a hurt too small
	                       to land whole, kept until it gathers one */
	unsigned net_input;
	int swing_shown;
	double swing_until;
	double next_bite, spade_at, stuck_at, dig_watch_at, detour_at;
	double pounce_at, walk_ref_at, teleport_at, free_at, born_at;
	int dig_watch_dist;
	int foot_dist, stall_windows;
	td_physics_vec3 walk_ref, stuck_ref;
	float heel_x[TD_HEEL_N], heel_y[TD_HEEL_N];
	uint32_t heel_seq[TD_HEEL_N];
	int heel_head;
	float heel_ref_x, heel_ref_y;
} td_zombie;

static td_zombie td_zombies[TD_ZOMBIE_MAX];

/* One placed gun: a pillar of two real blocks the server aims and
   fires. The blocks are the game's own map - walked on, shot at, torn
   down like any wall - and the entity is only the server's own play
   upon them. */
typedef struct {
	int used;
	unsigned char id;   /* the wire's own name for it, above the seats */
	int level;         /* 1..3: an index of the tuning tables */
	int x, y;          /* the pillar's own column */
	int z;             /* the pillar's LOWER block; the upper is z - 1 */
	int aim;           /* the walker it is on, -1 none */
	int boss_aim;      /* the ball it turns to when no walker holds */
	int locked;
	unsigned char yaw_pack, pitch_pack;
	double next_scan, next_fire;
	int spent;         /* what its builder sank into it, for the refund */
} td_turret;
static td_turret td_turrets[TD_TURRET_MAX];
static unsigned char td_turret_next_id = TD_TURRET_ID_FIRST;
static double td_turret_resend_next = 0.0;
static int td_turret_dirty = 0;

/* the horde's clock: armed at the first rise of a person - a world
   nobody defends holds no waves */
static int td_horde_armed = 0;

/* The host's own dice, the source's xorshift: seeded at the start of
   the world, never mid game. */
static uint32_t td_rng_state = 1;

static uint32_t td_rng(void) {
	td_rng_state ^= td_rng_state << 13;
	td_rng_state ^= td_rng_state >> 17;
	td_rng_state ^= td_rng_state << 5;
	return td_rng_state;
}

/* The pack's tail a corner, so the wave walks single file: the last
   one standing of a front is the next one's ahead. */
static int td_pack_tail[TD_H_SITES];

/* The world clock, seconds, the host's own. */
static double td_world_time = 0.0;
static double td_tick_last = 0.0;
static double td_update_last = 0.0;

/* The fallen rise again on the host's own clock: the respawn the
   reference schedules server-side too, the word the client never
   sends. -1 stands for "nobody waits". */
static double td_respawn_at = -1.0;
#define TD_RESPAWN_SECONDS 5.0

/* The reload's own answer, on the host's clock: the client's hand
   fills the magazine alone (2.5 s the clip guns, 0.5 s a shell),
   and when the work is done the answer pays the reserve it spent
   back in full - the magazine is the field's only limit, the
   reserve never runs dry. -1 stands for "no hand is working". */
static double td_reload_reply_at = -1.0;
static unsigned char td_reload_reply_gun = 0;
#define TD_RELOAD_REPLY_MARGIN 0.25

static ENetHost* td_host = NULL;
/* Four seats at the table: the host's own client in the first, up to
   three fellow defenders behind it. A seat's number is the player id
   its StateData hands it, so every word a client speaks back already
   carries its own name - the table relays, it never rewrites. */
#define TD_COOP_MAX 4
static ENetPeer* td_seats[TD_COOP_MAX];
static unsigned char td_seat_alive[TD_COOP_MAX];
static unsigned char td_seat_blue[TD_COOP_MAX];
static unsigned char td_seat_green[TD_COOP_MAX];
static unsigned char td_seat_red[TD_COOP_MAX];
static char td_seat_name[TD_COOP_MAX][TD_SERVER_MAX_NAME + 1];

/* Every seat its own purse and shelf: the host's purse stays
   where it always was, a fellow's opens the same way at its own
   first rise. The smoke claim the store's word rides is kept per
   seat too, and the store's already-sent word with it. */
static int td_seat_zc[TD_COOP_MAX];
static int td_seat_zc_staked[TD_COOP_MAX];
static unsigned char td_seat_store_level[TD_COOP_MAX][TD_STORE_ITEMS];
static unsigned char td_seat_weapon[TD_COOP_MAX];
static unsigned char td_seat_tool[TD_COOP_MAX];
static unsigned char td_seat_primary[TD_COOP_MAX];
static double td_seat_next_shot[TD_COOP_MAX];
static int td_seat_ext_smoke[TD_COOP_MAX];
static int td_seat_ext_pie[TD_COOP_MAX];
static int td_seat_ext_teamplay[TD_COOP_MAX];
static int td_seat_ext_outfit[TD_COOP_MAX];
static unsigned char td_seat_team[TD_COOP_MAX];
static double td_seat_last_ping[TD_COOP_MAX];
static int td_store_seat_sent_any[TD_COOP_MAX];
static double td_store_seat_resend[TD_COOP_MAX];
static int td_store_seat_sent_zc[TD_COOP_MAX],
           td_store_seat_sent_wave[TD_COOP_MAX],
           td_store_seat_sent_phase[TD_COOP_MAX],
           td_store_seat_sent_core[TD_COOP_MAX],
           td_store_seat_sent_core_max[TD_COOP_MAX],
           td_store_seat_sent_weapon[TD_COOP_MAX],
           td_store_seat_sent_grenades[TD_COOP_MAX],
           td_store_seat_sent_blocks[TD_COOP_MAX];
static unsigned char td_store_seat_sent_level[TD_COOP_MAX][TD_STORE_ITEMS];

/* The rung a dress card climbs its class to: the word's own _lvl
   suffix, the catalogue's own tier column in the source. */
static int td_store_skin_tier(int index) {
	const char* sku = td_store_catalog[index].sku;
	const char* lvl = strrchr(sku, '_');
	int n = 0;
	if(!lvl || memcmp(lvl, "_lvl", 4) != 0)
		return 0;
	for(const char* p = lvl + 4; *p >= '0' && *p <= '9'; ++p)
		n = n * 10 + (*p - '0');
	return n;
}

/* The rung the store's word has the class climb to: the highest tier
   a held dress owns, the floor the ladder starts at for a class that
   owns none of them - the stock shape the shotgun and the spade
   fight with here, the class's own first dress for the rifle and
   the SMG. The dress cards name the gun they dress in their arg
   (the spade the third), and the source's own floor is the first
   rung: the mode's guns never fight the classic rung 0. */
static int td_store_tier(const unsigned char* owned, int gun) {
	int best = 1;
	int k;
	if(gun < 0 || gun > 3)
		return 0;
	for(k = 0; k < TD_STORE_ITEMS; ++k) {
		const td_store_item* it = &td_store_catalog[k];
		if(it->effect != TD_STORE_WEAPON_SKIN || (int)it->arg != gun)
			continue;
		if(owned[k]) {
			const int tier = td_store_skin_tier(k);
			if(tier > best)
				best = tier;
		}
	}
	return best;
}

static int td_gun_tier(void) {
	return td_store_tier(td_store_level, td_player.weapon % 3);
}

static int td_seat_gun_tier(int seat) {
	return td_store_tier(td_seat_store_level[seat],
	                    td_seat_weapon[seat] % 3);
}

static int td_spade_tier(void) {
	return td_store_tier(td_store_level, 3);
}

/* A fellow's own standing word: the step reports the teeth read and
   the world update says, the view it looks with, the hurt the teeth
   leave. The seats hold the ids under the walkers' own first, the
   wire's own promise, and the build breaks the day it stops
   holding. */
typedef char td_seat_ids_below_zombies[TD_COOP_MAX <= TD_ZOMBIE_ID_FIRST ? 1 : -1];
typedef char td_turret_ids_above_seats[TD_TURRET_ID_FIRST >= TD_COOP_MAX ? 1 : -1];
static int td_seat_hp[TD_COOP_MAX];
static float td_seat_pos[TD_COOP_MAX][3];
static float td_seat_ori[TD_COOP_MAX][3];
static int td_seat_pos_known[TD_COOP_MAX];
static pthread_t td_thread;
static volatile int td_running = 0;

/* The hosted map, twice: the live world - a libvxl copy of the file
   that carries the core's column and keeps every echoed build and
   dig, the ground the horde walks - and the zlib stream of that
   world, what the client's own loader expects on the wire. */
static struct libvxl_map td_world;
static int td_world_valid = 0;
static int td_world_w = 0, td_world_h = 0, td_world_d = 0;
static unsigned char* td_map_zlib = NULL;
static size_t td_map_zlib_size = 0;
static char td_map_path_current[512] = "";

/* The core: the column at the cell the map names. The z's are the
   wire's own, top-down. */
static int td_core_x = 256, td_core_y = 256;
static int td_core_ground_z = 0, td_core_top_z = 0;
static int td_core_height = 0;
static int td_core_valid = 0;
static int td_ext_smoke = 0;
static int td_ext_outfit = 0;
static int td_ext_pie = 0;
static int td_ext_teamplay = 0;
static time_t td_core_last_sent = 0;
static double td_core_alarm_at = 0.0;

/* The settings the map's own file names: the core's cell, up to ten
   spawn sites, each an x, a y and - when the file says three - the
   ground layer the site stands on. */
static int td_map_core_x = -1, td_map_core_y = -1, td_map_core_z = -1;
static int td_map_spawn_x[TD_H_SITES], td_map_spawn_y[TD_H_SITES], td_map_spawn_z[TD_H_SITES];
static int td_map_spawn_n = 0;

/* The horde's own telling, so each phase is said but once. */
static int td_horde_told = -1;
static int td_horde_wave_told = 0;
static double td_route_next = 0.0;
static double td_trail_resend_next = 0.0;
static int td_trail_sent_any[TD_H_SITES];

/* The trail's own points, a front, the last word the wire heard. */
#define TD_TRAIL_MAX 255
typedef struct {
	int x, y, z;
} td_trail_point;

static td_trail_point td_trail_sent[TD_H_SITES][TD_TRAIL_MAX];
static int td_trail_sent_n[TD_H_SITES];

/* ------------------------------------------------------------------ */
/* the wire's own little writers                                        */
/* ------------------------------------------------------------------ */

static void td_put_u32le(unsigned char* out, uint32_t v) {
	out[0] = (unsigned char)(v & 0xFF);
	out[1] = (unsigned char)((v >> 8) & 0xFF);
	out[2] = (unsigned char)((v >> 16) & 0xFF);
	out[3] = (unsigned char)((v >> 24) & 0xFF);
}

static void td_put_u16le(unsigned char* out, unsigned v) {
	out[0] = (unsigned char)(v & 0xFF);
	out[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void td_put_f32le(unsigned char* out, float v) {
	memcpy(out, &v, sizeof(v));
}

static void td_put_vec3(unsigned char* out, float x, float y, float z) {
	td_put_f32le(out, x);
	td_put_f32le(out + 4, y);
	td_put_f32le(out + 8, z);
}

/* Everything the handshake, the map and the word of the world ride:
   reliable. The walkers' breathing - input bits, world updates -
   rides plain: a lost packet is the next one's business. */
static void td_send_raw(const unsigned char* data, size_t len) {
	ENetPacket* packet;
	int seat;
	if(!data || !len)
		return;
	for(seat = 0; seat < TD_COOP_MAX; ++seat) {
		if(!td_seats[seat])
			continue;
		packet = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
		if(packet)
			enet_peer_send(td_seats[seat], 0, packet);
	}
}

static void td_send_raw_unreliable(const unsigned char* data, size_t len) {
	ENetPacket* packet;
	int seat;
	if(!data || !len)
		return;
	for(seat = 0; seat < TD_COOP_MAX; ++seat) {
		if(!td_seats[seat])
			continue;
		packet = enet_packet_create(data, len, 0);
		if(packet)
			enet_peer_send(td_seats[seat], 0, packet);
	}
}

/* One seat's own word: the map's ride and the answers owed to a
   single defender, never the whole table's. */
static void td_send_seat(int seat, const unsigned char* data, size_t len) {
	ENetPacket* packet;
	if(seat < 0 || seat >= TD_COOP_MAX || !td_seats[seat] || !data || !len)
		return;
	packet = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
	if(packet)
		enet_peer_send(td_seats[seat], 0, packet);
}

/* The table's own relay: one defender's word passed to every seat
   but their own. */
static void td_relay_others(int seat, const unsigned char* data, size_t len) {
	ENetPacket* packet;
	int s;
	if(!data || !len)
		return;
	for(s = 0; s < TD_COOP_MAX; ++s) {
		if(s == seat || !td_seats[s])
			continue;
		packet = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
		if(packet)
			enet_peer_send(td_seats[s], 0, packet);
	}
}

static void td_relay_others_unreliable(int seat, const unsigned char* data, size_t len) {
	ENetPacket* packet;
	int s;
	if(!data || !len)
		return;
	for(s = 0; s < TD_COOP_MAX; ++s) {
		if(s == seat || !td_seats[s])
			continue;
		packet = enet_packet_create(data, len, 0);
		if(packet)
			enet_peer_send(td_seats[s], 0, packet);
	}
}

/* Which seat a peer holds, or -1 when the word is nobody's at the
   table. */
static int td_seat_of(const ENetPeer* peer) {
	int s;
	if(!peer)
		return -1;
	for(s = 0; s < TD_COOP_MAX; ++s)
		if(td_seats[s] == peer)
			return s;
	return -1;
}

/* Whether any fellow sits at the table behind the host. */
static int td_seat_others(void) {
	int s;
	for(s = 1; s < TD_COOP_MAX; ++s)
		if(td_seats[s])
			return 1;
	return 0;
}

static void td_flush(void) {
	if(td_host)
		enet_host_flush(td_host);
}

/* The falls, both kinds. */
static void td_kill_player(int killer_id, int kill_type);

/* The sentries: placed by the store's cards and the builder's own
   word, fired on the host's clock. */
static void td_turret_place(int level);
static void td_turret_command(const char* line);
static void td_kill_zombie(td_zombie* z, int killer_id, int kill_type);
static void td_boom_blast(td_zombie* z);

/* The server's own line, the system chat the client centres. */
static void td_send_chat(const char* message) {	size_t len = message ? strlen(message) : 0;
	unsigned char buf[256];
	size_t pos = 0;
	if(len > 200)
		len = 200;
	buf[pos++] = PACKET_CHATMESSAGE_ID;
	buf[pos++] = PLAYER_ID_SERVER;
	buf[pos++] = CHAT_SYSTEM;
	if(len) {
		memcpy(buf + pos, message, len);
		pos += len;
	}
	td_send_raw(buf, pos);
}

/* The word that reaches one seat alone: the store's answers to a
   fellow's own commands, told to that holder only. */
static void td_send_seat_chat(int seat, const char* message) {
	size_t len = message ? strlen(message) : 0;
	unsigned char buf[256];
	size_t pos = 0;
	if(len > 200)
		len = 200;
	buf[pos++] = PACKET_CHATMESSAGE_ID;
	buf[pos++] = PLAYER_ID_SERVER;
	buf[pos++] = CHAT_SYSTEM;
	if(len) {
		memcpy(buf + pos, message, len);
		pos += len;
	}
	td_send_seat(seat, buf, pos);
}

/* ------------------------------------------------------------------ */
/* the settings file, python-lite, beside the map                       */
/* ------------------------------------------------------------------ */

static int td_is_blank(int c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* The numbers of one [x,y(,z)] row: trimmed, comma-cut, strtod'd. */
static int td_parse_row(const char* text, size_t from, size_t till, int* out, int max) {
	int n = 0;
	size_t at = from;
	while(at <= till && n < max) {
		size_t comma = at;
		while(comma <= till && text[comma] != ',')
			++comma;
		size_t a = at, e = comma > till ? till : comma - 1;
		while(a <= e && td_is_blank((unsigned char)text[a]))
			++a;
		while(e >= a && e > at && td_is_blank((unsigned char)text[e]))
			--e;
		if(a <= e) {
			char cut[32];
			size_t take = e - a + 1;
			if(take > sizeof(cut) - 1)
				take = sizeof(cut) - 1;
			memcpy(cut, text + a, take);
			cut[take] = 0;
			out[n++] = (int)strtod(cut, NULL);
		}
		if(comma > till)
			break;
		at = comma + 1;
	}
	return n;
}

/* The settings beside the map: the same name, .txt instead of .vxl.
   A python-lite dict, read the tolerant way the source reads it -
   keys by name, values bracketed or bare, whitespace everywhere, and
   nothing fatal when a line says less than it should. The core names
   its cell; the zombie sites name up to ten cells, a pair a cell and
   a triple a ground layer besides. */
static void td_load_settings(const char* map_path) {
	char path[512];
	char* text = NULL;
	size_t len = 0;
	size_t i = 0;
	int guard = 0;

	td_map_core_x = td_map_core_y = td_map_core_z = -1;
	td_map_spawn_n = 0;

	if(!map_path || !map_path[0])
		return;
	{
		size_t n = strlen(map_path);
		if(n < 5 || strcmp(map_path + n - 4, ".vxl") != 0)
			return;
		if(n + 1 > sizeof(path))
			return;
		memcpy(path, map_path, n);
		memcpy(path + n - 4, ".txt", 5);
	}
	text = (char*)file_load_sized(path, &len);
	if(!text || !len) {
		free(text);
		return;
	}

	while(i < len && guard++ < 4096) {
		/* the next key: a word, then a colon - the file may quote
		   the word and may space it away from its colon */
		size_t ks = i;
		while(i < len && text[i] != ':' && text[i] != '}' && !td_is_blank((unsigned char)text[i]))
			++i;
		if((i >= len || text[i] != ':') && i < len) {
			/* blanks may stand between the word and its colon */
			size_t probe = i;
			while(probe < len && td_is_blank((unsigned char)text[probe]))
				++probe;
			if(probe < len && text[probe] == ':')
				i = probe;
		}
		if(i >= len || text[i] != ':') {
			/* not a key: skip to the next word's edge - the edge
			   may be the dict's closing brace, and the walk must
			   always move, or the guard burns for nothing */
			while(i < len && text[i] != ',' && text[i] != '}' && td_is_blank((unsigned char)text[i]))
				++i;
			if(i < len)
				++i;
			continue;
		}
		{
			char key[64];
			size_t kn = i - ks;
			size_t k0 = 0;
			size_t kend;
			size_t vstart;
			if(kn > sizeof(key) - 1)
				kn = sizeof(key) - 1;
			memcpy(key, text + ks, kn);
			key[kn] = 0;
			/* the file quotes its keys and spaces them away from
			   their colon: 'core_position' : [x, y, z] */
			while(k0 < kn && (td_is_blank((unsigned char)key[k0]) || key[k0] == '\'' || key[k0] == '"'))
				++k0;
			kend = kn;
			while(kend > k0 && (td_is_blank((unsigned char)key[kend - 1]) || key[kend - 1] == '\'' || key[kend - 1] == '"'))
				--kend;
			memmove(key, key + k0, kend - k0);
			key[kend - k0] = 0;
			++i; /* the colon */
			while(i < len && td_is_blank((unsigned char)text[i]))
				++i;
			vstart = i;
			/* the value runs to the comma that ends it - a bracketed
			   value runs to its own closing bracket, commas and all */
			if(i < len && text[i] == '[') {
				int depth = 0;
				while(i < len) {
					if(text[i] == '[') {
						++depth;
					} else if(text[i] == ']') {
						--depth;
						if(depth == 0) {
							++i;
							break;
						}
					}
					++i;
				}
				while(i < len && text[i] != ',' && text[i] != '}' && td_is_blank((unsigned char)text[i]))
					++i;
			} else {
				while(i < len && text[i] != ',' && text[i] != '}')
					++i;
			}

			if(strcmp(key, "core_position") == 0 || strcmp(key, "core") == 0) {
				int v[3];
				/* the value's own brackets are its skin, not its
				   numbers: [52, 267, 56] parses as 52, 267, 56 */
				size_t a = vstart;
				size_t e = i > vstart ? i - 1 : vstart;
				int n;
				if(a <= e && text[a] == '[')
					++a;
				if(a <= e && text[e] == ']')
					--e;
				n = td_parse_row(text, a, e, v, 3);
				if(n >= 2) {
					td_map_core_x = v[0];
					td_map_core_y = v[1];
					td_map_core_z = n >= 3 ? v[2] : -1;
				}
			} else if(strcmp(key, "zombie_spawn_position") == 0) {
				/* the list of sites: [[x,y(,z)], ...] */
				size_t at = vstart;
				while(at < i && td_map_spawn_n < TD_H_SITES) {
					int v[3];
					int n;
					size_t open = at;
					while(open < i && text[open] != '[')
						++open;
					if(open >= i)
						break;
					{
						size_t shut = open + 1;
						while(shut < i && text[shut] != ']')
							++shut;
						if(shut >= i)
							break;
						n = td_parse_row(text, open + 1, shut - 1, v, 3);
						if(n >= 2) {
							td_map_spawn_x[td_map_spawn_n] = v[0];
							td_map_spawn_y[td_map_spawn_n] = v[1];
							td_map_spawn_z[td_map_spawn_n] = n >= 3 ? v[2] : -1;
							++td_map_spawn_n;
						}
						at = shut + 1;
					}
				}
			}
			/* past the value: the comma or the brace */
			if(i < len && text[i] == ',')
				++i;
		}
	}

	/* the cells the file names are held inside the map, the source's
	   own clamps - the border two blocks wide is nobody's ground */
	if(td_map_core_x >= 0) {
		if(td_map_core_x < 2) td_map_core_x = 2;
		if(td_map_core_x > 509) td_map_core_x = 509;
		if(td_map_core_y < 2) td_map_core_y = 2;
		if(td_map_core_y > 509) td_map_core_y = 509;
		if(td_map_core_z != -1 && (td_map_core_z < 1 || td_map_core_z > 62))
			td_map_core_z = -1;
	}
	for(int c = 0; c < td_map_spawn_n; ++c) {
		if(td_map_spawn_x[c] < 2) td_map_spawn_x[c] = 2;
		if(td_map_spawn_x[c] > 509) td_map_spawn_x[c] = 509;
		if(td_map_spawn_y[c] < 2) td_map_spawn_y[c] = 2;
		if(td_map_spawn_y[c] > 509) td_map_spawn_y[c] = 509;
		if(td_map_spawn_z[c] != -1 && (td_map_spawn_z[c] < 1 || td_map_spawn_z[c] > 62))
			td_map_spawn_z[c] = -1;
	}

	free(text);
}

/* ------------------------------------------------------------------ */
/* the record book: the best wave a map stood                          */
/* ------------------------------------------------------------------ */

/* The record book of the tower defense: the best wave each map has
   stood, one line a map in towerdefense_scores.txt, kept where the
   client scans the same book from and read whole again at every
   start of a world. A map owns its line by the name the map menu
   knows - the file sans folder and suffix - and a bare run keeps a
   word of its own, that no two pages share a line. */
#define TD_SCORE_SLOTS 64
#define TD_SCORE_NAME_MAX 48

static char td_score_book_name[TD_SCORE_SLOTS][TD_SCORE_NAME_MAX];
static int td_score_book_wave[TD_SCORE_SLOTS];
static int td_score_book_n = 0;
static char td_score_own[TD_SCORE_NAME_MAX] = ""; /* the name this page owns its line */
static int td_score_best = -1;
static int td_score_stand = -1; /* the best this run began against */
static int td_score_told = 0;   /* the fall of the old best, said once */
static int td_score_fouled = 0; /* the cheat words shut the run out */

/* The book's shelf: the tower defense folder the settings name, the
   same root the client scans, and the server's own side when the
   settings say nothing. */
static void td_score_path(char* path, size_t n) {
	if(settings.towerdefense_dir[0])
		snprintf(path, n, "%s/towerdefense_scores.txt",
		         settings.towerdefense_dir);
	else
		snprintf(path, n, "towerdefense_scores.txt");
}

/* The name this map owns its line by: the file sans folder and
   suffix, every mark a name cannot hold folded to an underscore, and
   a bare run a word of its own. */
static void td_score_name_of(char* out, size_t n) {
	const char* own = td_map_path_current;
	const char* slash = strrchr(own, '/');
	const char* dot = strrchr(own, '.');
	size_t from = slash ? (size_t)(slash - own) + 1 : 0;
	size_t till = strlen(own);
	size_t i;

	if(dot && (size_t)(dot - own) > from)
		till = (size_t)(dot - own);
	if(till <= from || till - from >= n) {
		snprintf(out, n, "%s", "TheCourse");
		return;
	}
	memcpy(out, own + from, till - from);
	out[till - from] = '\0';
	for(i = 0; out[i]; ++i) {
		const char c = out[i];
		if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
		     || (c >= '0' && c <= '9') || c == '_' || c == '-'))
			out[i] = '_';
	}
}

/* The book opens with the world: a line a map and its best wave, read
   plain - the first word the name, the second the count, and any line
   that holds less skipped without a word, a doubled name keeping the
   bigger of its counts. No book at all, or one the world cannot
   read, starts the page empty: a world with no record keeps none. */
static void td_load_score_book(void) {
	char path[512];
	unsigned char* data = NULL;
	size_t size = 0;
	int k;

	td_score_book_n = 0;
	td_score_best = -1;
	td_score_told = 0;
	td_score_fouled = 0;
	td_score_name_of(td_score_own, sizeof(td_score_own));
	td_score_path(path, sizeof(path));
	data = file_load_sized(path, &size);
	if(!data)
		return;
	{
		char* text = (char*)malloc(size + 1);
		char* line;
		if(!text) {
			free(data);
			return;
		}
		memcpy(text, data, size);
		text[size] = '\0';
		free(data);
		line = text;
		while(line) {
			char* end = strchr(line, '\n');
			char* mark;
			if(end)
				*end = '\0';
			for(mark = line; *mark; ++mark)
				if(*mark == '#' || *mark == ';') {
					*mark = '\0';
					break;
				}
			{
				char* at = line;
				char* name_till;
				while(*at == ' ' || *at == '\t' || *at == '\r')
					++at;
				if(*at) {
					name_till = at;
					while(*name_till && *name_till != ' '
					      && *name_till != '\t' && *name_till != '\r')
						++name_till;
					if(*name_till) {
						size_t name_len = (size_t)(name_till - at);
						char* wave_at = name_till;
						char name[TD_SCORE_NAME_MAX];
						long wave;
						int placed = 0;
						if(name_len >= sizeof(name))
							name_len = sizeof(name) - 1;
						memcpy(name, at, name_len);
						name[name_len] = '\0';
						while(*wave_at == ' ' || *wave_at == '\t'
						      || *wave_at == '\r')
							++wave_at;
						wave = strtol(wave_at, NULL, 10);
						if(wave > 0) {
							for(k = 0; k < td_score_book_n; ++k)
								if(strcmp(td_score_book_name[k], name) == 0) {
									placed = 1;
									if(wave > td_score_book_wave[k])
										td_score_book_wave[k] = (int)wave;
								}
							if(!placed && td_score_book_n < TD_SCORE_SLOTS) {
								snprintf(td_score_book_name[td_score_book_n],
								         sizeof(td_score_book_name[td_score_book_n]),
								         "%s", name);
								td_score_book_wave[td_score_book_n] = (int)wave;
								++td_score_book_n;
							}
						}
					}
				}
			}
			line = end ? end + 1 : NULL;
		}
		free(text);
	}
	for(k = 0; k < td_score_book_n; ++k)
		if(strcmp(td_score_book_name[k], td_score_own) == 0)
			td_score_best = td_score_book_wave[k];
	td_score_stand = td_score_best;
	if(td_score_best > 0)
		log_info("the record book holds wave %d on %s",
		         td_score_best, td_score_own);
}

/* The book is written whole, every line a map put back in it again.
   A book the world cannot write costs a line and nothing else: the
   run keeps its record in memory either way, and the next world
   reads whatever the last one left standing. */
static void td_save_score_book(void) {
	char path[512];
	FILE* out;
	int k;

	td_score_path(path, sizeof(path));
	out = fopen(path, "wb");
	if(!out) {
		log_info("the record book cannot be written");
		return;
	}
	fputs("# The tower defense record book: one line a map, its\n", out);
	fputs("# best wave, kept beside the server, the same place as\n", out);
	fputs("# the tuning file. A line here the game does not say may\n", out);
	fputs("# live here as well.\n", out);
	for(k = 0; k < td_score_book_n; ++k)
		fprintf(out, "%s %d\n", td_score_book_name[k], td_score_book_wave[k]);
	fclose(out);
}

/* A wave the run stands past the book is a record the moment it
   rises, and the page turns then and there - whatever end the run
   comes to later, the waves it won stay won. The fall of a best that
   stood before this run is reported to the world the first time this
   run alone, against the page as the run opened it; past it the book
   is left alone. */
static void td_note_score_wave(int wave) {
	int k;
	int placed = 0;

	if(td_score_fouled)
		return; /* the cheat words shut the run out */
	if(wave <= 0 || wave <= td_score_best)
		return;
	if(td_score_stand >= 0 && !td_score_told) {
		char text[96];
		snprintf(text, sizeof(text), "Wave %d: the record falls.", wave);
		td_send_chat(text);
		td_score_told = 1;
	}
	td_score_best = wave;
	for(k = 0; k < td_score_book_n; ++k)
		if(strcmp(td_score_book_name[k], td_score_own) == 0) {
			placed = 1;
			td_score_book_wave[k] = wave;
		}
	if(!placed && td_score_book_n < TD_SCORE_SLOTS) {
		snprintf(td_score_book_name[td_score_book_n],
		         sizeof(td_score_book_name[td_score_book_n]),
		         "%s", td_score_own);
		td_score_book_wave[td_score_book_n] = wave;
		++td_score_book_n;
	}
	td_save_score_book();
}

/* The cheat words, /dosh, /clearwave and /difficulty, buy their help
   at the price of the run: from the first of them the book records
   none of its waves, the page it opened with is stood back as it was,
   and a record that fell to the cheat is un-fallen with it. The word
   goes out once, and the rest of the run counts for nothing. */
static void td_foul_score(void) {
	int k;

	if(td_score_fouled)
		return;
	td_score_fouled = 1;
	if(td_score_stand >= 0) {
		/* the run opened on a page that held a best: it stands
		   back */
		int placed = 0;
		if(td_score_best > td_score_stand)
			td_score_best = td_score_stand;
		for(k = 0; k < td_score_book_n; ++k)
			if(strcmp(td_score_book_name[k], td_score_own) == 0) {
				placed = 1;
				td_score_book_wave[k] = td_score_stand;
			}
		if(!placed && td_score_book_n < TD_SCORE_SLOTS) {
			snprintf(td_score_book_name[td_score_book_n],
			         sizeof(td_score_book_name[td_score_book_n]),
			         "%s", td_score_own);
			td_score_book_wave[td_score_book_n] = td_score_stand;
			++td_score_book_n;
		}
		td_save_score_book();
	} else if(td_score_best >= 0) {
		/* the run opened on a page with no best of its own: the
		   blank it rose from takes the page back */
		for(k = 0; k < td_score_book_n; ) {
			if(strcmp(td_score_book_name[k], td_score_own) == 0) {
				const int last = td_score_book_n - 1;
				if(k != last) {
					snprintf(td_score_book_name[k],
					         sizeof(td_score_book_name[k]),
					         "%s", td_score_book_name[last]);
					td_score_book_wave[k] = td_score_book_wave[last];
				}
				td_score_book_n = last;
			} else
				++k;
		}
		td_score_best = -1;
		td_save_score_book();
	}
	td_send_chat("The book turns its back on this run.");
}

/* ------------------------------------------------------------------ */
/* the core: the column, its zone, and the words that carry it         */
/* ------------------------------------------------------------------ */

/* The core's own ground: a sphere of TD_CORE_ZONE_RADIUS voxels around
   the column, counted from the plane its top stands on. Builds and
   digs inside it are vetoed in silence - no echo, so no paint on the
   client either - exactly as the source vetoes them. */
static int td_core_zone_cell(int x, int y, int z) {
	if(!td_core_valid)
		return 0;
	{
		int dx = x - td_core_x;
		int dy = y - td_core_y;
		int dz = 0;
		if(z < td_core_top_z)
			dz = td_core_top_z - z;
		if(z > td_core_ground_z - 1)
			dz = z - (td_core_ground_z - 1);
		return dx * dx + dy * dy + dz * dz <= TD_CORE_ZONE_RADIUS * TD_CORE_ZONE_RADIUS;
	}
}

/* The core's own column: the one cell the marker stands on, and the
   whole height of it - the spade and the blast hold their hands. */
static int td_core_column_cell(int x, int y, int z) {
	if(!td_core_valid)
		return 0;
	if(x != td_core_x || y != td_core_y)
		return 0;
	return z > td_core_top_z && z < td_core_ground_z;
}

/* The smoke's fifth sub: the cell the column stands on and the plane
   of its top, so the flag a client draws from its StateData and the
   flag a client hears about mid game are the same flag. */
static void td_send_core(void) {
	unsigned char core[7];
	if(!td_core_valid)
		return;
	core[0] = SMOKE_PACKET_ID;
	core[1] = SMOKE_SUB_CORE;
	td_put_u16le(core + 2, (unsigned)td_core_x);
	td_put_u16le(core + 4, (unsigned)td_core_y);
	core[6] = (unsigned char)td_core_top_z;
	td_send_raw(core, sizeof(core));
}

/* The core's column, the source's own build: two violet blocks on a
   foot the settings name - the layer the word names is the core's own
   foot block, the rock below it its ground - or three on the top of
   unnamed ground, the nearest land ring by ring when the named cell
   is open air or water. The column is built into the world the
   client is served, so the map itself carries the objective. */
static void td_build_core(void) {
	uint32_t top[2];
	int found = 0;
	int ground = 0;
	int height;

	td_core_valid = 0;
	if(td_map_core_x >= 0) {
		td_core_x = td_map_core_x;
		td_core_y = td_map_core_y;
		if(td_map_core_z >= 1 && td_map_core_z <= 62) {
			/* the settings name the column's own foot block:
			   two violet blocks upon it, the rock below its
			   ground - the source's own build, no search */
			ground = td_map_core_z + 1;
			height = 2;
			for(int k = 1; k <= height; ++k)
				libvxl_map_set(&td_world, td_core_x, td_core_y, ground - k, 0x7F3080FFu);
			td_core_ground_z = ground;
			td_core_height = height;
			td_core_top_z = ground - height;
			td_core_valid = 1;
			return;
		}
	} else {
		td_core_x = 256;
		td_core_y = 256;
	}

	/* unnamed ground: the top of the column at the map's heart - the
	   nearest land, ring by ring, when the heart itself is open air or
	   water - and three blocks upon whatever fits of the shelf */
	found = libvxl_map_gettop(&td_world, td_core_x, td_core_y, top);
	for(int r = 1; !found && r <= 64; ++r) {
		for(int dx = -r; !found && dx <= r; ++dx) {
			for(int dy = -r; !found && dy <= r; ++dy) {
				if(dx > -r && dx < r && dy > -r && dy < r)
					continue; /* the ring alone */
				{
					int x = td_core_x + dx;
					int y = td_core_y + dy;
					if(x < 0 || y < 0 || x >= td_world_w || y >= td_world_h)
						continue;
					if(libvxl_map_gettop(&td_world, x, y, top)) {
						td_core_x = x;
						td_core_y = y;
						found = 1;
					}
				}
			}
		}
	}
	if(!found)
		return; /* an open map with no land: no core this start */
	ground = (int)top[1];
	height = 3;
	if(ground < height)
		height = ground; /* a shallow shelf: the column stands what fits */
	if(height < 1)
		return;
	for(int k = 1; k <= height; ++k)
		libvxl_map_set(&td_world, td_core_x, td_core_y, ground - k, 0x7F3080FFu);
	td_core_ground_z = ground;
	td_core_height = height;
	td_core_top_z = ground - height;
	td_core_valid = 1;
}

/* The land the core's word trusts: a column whose ground stands on the
   bedrock, layer 62 solid - never a perch over air, never a room's
   ceiling. The word's own nearest land, read the source's way: the ring
   alone, its every cell, the rows above and below first, the sides'
   ends after. */
static int td_core_land(int x, int y) {
	return td_world_valid && x >= 0 && x < td_world_w
	       && y >= 0 && y < td_world_h
	       && libvxl_map_get(&td_world, x, y, 62) != 0;
}

static void td_nearest_land(int* x, int* y) {
	int cx = *x < 2 ? 2 : (*x > 509 ? 509 : *x);
	int cy = *y < 2 ? 2 : (*y > 509 ? 509 : *y);
	*x = cx;
	*y = cy;
	if(td_core_land(cx, cy))
		return;
	for(int r = 1; r <= 509; ++r) {
		for(int dx = -r; dx <= r; ++dx) {
			const int px = cx + dx;
			if(px < 0 || px > 511)
				continue;
			if(cy - r >= 0 && td_core_land(px, cy - r)) {
				*x = px;
				*y = cy - r;
				return;
			}
			if(cy + r <= 511 && td_core_land(px, cy + r)) {
				*x = px;
				*y = cy + r;
				return;
			}
		}
		for(int dy = -r + 1; dy <= r - 1; ++dy) {
			const int py = cy + dy;
			if(py < 0 || py > 511)
				continue;
			if(cx - r >= 0 && td_core_land(cx - r, py)) {
				*x = cx - r;
				*y = py;
				return;
			}
			if(cx + r <= 511 && td_core_land(cx + r, py)) {
				*x = cx + r;
				*y = py;
				return;
			}
		}
	}
}

/* The column of the old column: whatever of it stands is taken down and
   the wire told, so a core that moved mid game leaves no stub behind.
   The where of a fresh one is named by the caller; this only erases. */
static void td_erase_core_column(void) {
	const int x = td_core_x, y = td_core_y;
	for(int k = 1; k <= td_core_height; ++k) {
		const int z = td_core_ground_z - k;
		if(!td_world_valid || x < 0 || x >= td_world_w
		   || y < 0 || y >= td_world_h || z < 0 || z >= td_world_d)
			continue;
		if(libvxl_map_get(&td_world, x, y, z)) {
			unsigned char buf[1 + 1 + 1 + 12];
			buf[0] = PACKET_BLOCKACTION_ID;
			buf[1] = TD_CORE_PAINTER;
			buf[2] = TD_DESTROY_BLOCK;
			td_put_u32le(buf + 3, (uint32_t)x);
			td_put_u32le(buf + 7, (uint32_t)y);
			td_put_u32le(buf + 11, (uint32_t)z);
			td_send_raw(buf, sizeof(buf));
			libvxl_map_setair(&td_world, x, y, z);
			td_horde_map_edit(x, y, z, 0);
		}
	}
}

/* The column itself, built the start's own way: where the foot is named
   - the word's third number, or the map's own cell - two violet blocks
   upon it, the rock below its ground; where it is not, three upon the
   real ground at the cell the word walked to. */
static void td_build_core_column(int foot_z) {
	uint32_t top[2];
	int ground = 0;
	if(foot_z >= 1 && foot_z <= 62)
		ground = foot_z + 1;
	else if(td_core_x == td_map_core_x && td_core_y == td_map_core_y
	        && td_map_core_z >= 1 && td_map_core_z <= 62)
		ground = td_map_core_z + 1;
	td_core_height = ground ? 2 : 3;
	if(!ground) {
		if(!libvxl_map_gettop(&td_world, td_core_x, td_core_y, top))
			return; /* open air or water: nothing stands */
		ground = (int)top[1];
	}
	td_core_ground_z = ground;
	td_core_top_z = ground - td_core_height;
	td_core_valid = 1;
	for(int k = 1; k <= td_core_height; ++k) {
		const int z = td_core_ground_z - k;
		if(z < 0 || z >= td_world_d)
			continue;
		libvxl_map_set(&td_world, td_core_x, td_core_y, z, 0x7F3080FFu);
	}
}

/* The same, said on the wire: the blocks the column is, worn in the
   core's colour, the works placed as the guns are placed - in front of
   the eyes a SetColor, so the colour is said before the blocks that
   wear it, and a client still loading keeps both. */
static void td_air_core_column(void) {
	unsigned char colour[1 + 1 + 3];
	unsigned char buf[1 + 1 + 1 + 12];
	colour[0] = PACKET_SETCOLOR_ID;
	colour[1] = TD_CORE_PAINTER;
	colour[2] = 0xFF; /* blue */
	colour[3] = 0x80; /* green */
	colour[4] = 0x30; /* red */
	td_send_raw(colour, sizeof(colour));
	for(int k = 1; k <= td_core_height; ++k) {
		const int z = td_core_ground_z - k;
		if(!td_world_valid || z < 0 || z >= td_world_d)
			continue;
		if(!libvxl_map_get(&td_world, td_core_x, td_core_y, z))
			continue;
		buf[0] = PACKET_BLOCKACTION_ID;
		buf[1] = TD_CORE_PAINTER;
		buf[2] = TD_BUILD_BLOCK;
		td_put_u32le(buf + 3, (uint32_t)td_core_x);
		td_put_u32le(buf + 7, (uint32_t)td_core_y);
		td_put_u32le(buf + 11, (uint32_t)z);
		td_send_raw(buf, sizeof(buf));
		td_horde_map_edit(td_core_x, td_core_y, z, 1);
	}
}

/* The core's own word: /core x y [z] stands it at a new cell, however
   the game runs - the old column goes, the fresh one is read off the
   ground there the same way the first was, and everything that follows
   the core follows at once: the zombies' field walks to it at its own
   next reading (the same debounce an edit of the map has), the flag the
   clients draw moves on the smoke's fifth word, and the dig and blast
   vetoes keep whatever the column is now. A third number names the
   layer the core's foot block stands in - 61, say, on the bedrock of a
   cave - and with it the column stands two blocks tall, the same
   reading the map's own z has; without it, the walk to land decides. */
static void td_core_command(int seat, const char* line) {
	double ns[16];
	int nn = 0;
	const char* p = line + 5;
	char* end;
	int x, y, foot_z = 0;
	char text[96];

	if(!td_horde_running()) {
		td_send_seat_chat(seat,
		                  "The core only stands in a tower defense world.");
		return;
	}
	for(;;) {
		double v;
		while(*p == ' ' || *p == '\t')
			++p;
		if(!*p)
			break;
		v = strtod(p, &end);
		if(end == p) {
			v = 0.0; /* the source's strtod wears a word as nought */
			while(*p && *p != ' ' && *p != '\t')
				++p;
		} else {
			p = end;
		}
		if(nn < 16)
			ns[nn++] = v;
	}
	if(nn < 2 || isnan(ns[0]) || isnan(ns[1])) {
		td_send_seat_chat(seat,
		                  "usage: /core x y [z] (the cell; z, the layer its foot stands in)");
		return;
	}
	x = (int)ns[0];
	y = (int)ns[1];
	if(nn >= 3 && ns[2] >= 1.0 && ns[2] <= 62.0)
		foot_z = (int)ns[2];
	if(foot_z) {
		/* A named layer is trusted where it stands; the walk to land
		   reads the surface, and the foot of a core in a room is not
		   sitting on it. */
		if(x < 2)
			x = 2;
		if(x > 509)
			x = 509;
		if(y < 2)
			y = 2;
		if(y > 509)
			y = 509;
	} else {
		td_nearest_land(&x, &y);
	}
	if(x == td_core_x && y == td_core_y) {
		snprintf(text, sizeof(text),
		         "The core already stands at %d, %d.", x, y);
		td_send_seat_chat(seat, text);
		return;
	}
	td_erase_core_column();
	td_core_x = x;
	td_core_y = y;
	td_core_valid = 0;
	td_build_core_column(foot_z);
	td_air_core_column();
	td_horde_move_core(td_core_x, td_core_y,
	                   td_core_valid ? td_core_top_z : -1);
	td_send_core();
	snprintf(text, sizeof(text), "The core stands at %d, %d.", x, y);
	td_send_chat(text);
	log_info("the core moved to %d, %d by %s's word", x, y,
	         seat == 0 ? td_player.name : td_seat_name[seat]);
}

/* The map advance hook: the roster of the course's maps is the client's
   own, so the server's /va word asks the client through this hand. The
   hand reads the roster, moves the menu's selection to the map after
   the one hosted, and returns that map's own display name - or NULL,
   when no other map stands beside the course in the game files. */
static const char* (*td_map_advance_hook)(void);

void td_server_set_map_advance_hook(const char* (*hook)(void)) {
	td_map_advance_hook = hook;
}

/* The map the embedded host serves, the roster's own key: the path the
   host was started with, held for the hook to find the next of. */
const char* td_server_map_path(void) {
	return td_map_path_current;
}

/* The map after this one, of those the game files carry. A world cannot
   swap its own ground under the feet of a client mid-game, so the word
   only moves the menu's selection - the flag read when the mode starts
   again - and says which map to pick then; leaving and pressing Tower
   Defense plays it. */
static void td_map_advance_command(int seat) {
	const char* name = td_map_advance_hook ? td_map_advance_hook() : NULL;
	char text[192];
	if(!name || !name[0]) {
		td_send_seat_chat(seat,
		                  "Map advance: no other map stands beside the course in the game files.");
		return;
	}
	snprintf(text, sizeof(text),
	         "Map advance: %s stands next - leave and press Tower Defense to play it.",
	         name);
	td_send_seat_chat(seat, text);
}

/* ------------------------------------------------------------------ */
/* the map transfer and the state that ends it                          */
/* ------------------------------------------------------------------ */

/* The whole map transfer plus the state that ends it, in the order
   the client's readers accept. StateData, CTF flavour: the source's
