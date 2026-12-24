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
   - the defenders' own shots read the client's own word (the Hit it
     sends), the reference's own truth: the walker and the band the
     shooter's screen reports, the number the band owes, the spade's
     reach as melee, and the TD rule that nobody runs dry - the
     magazine refills behind every answer;
   - the ways in said as paths (smoke sub 2), a front a colour, the
     reading blinked at the source's own beat;
   - the veto: the sphere around the core in silence, and the field's
     own word - "That block would seal the last way in." - on every
     build and line that would close the last door;
   - the specials walk with the pack and behave as the source has
     them: the spitter breathes its plume and its pool, the leaper
     hunts or walks as its roll decides, the tank keeps a share of
     itself through every hurt, the healer lays its bed of blue under
     the walkers in its reach and mends the worst hurt among them,
     and the boomer bursts in the end, taking its own with it;
   - the hunt field: the walkers that smell the living and go for
     them rather than the core;
   - the grenades and their craters: the client's own throw is read
     and shelved, and the burst is spoken by the host - the hole, the
     bite, the fall, the announcement;
   - the sentry guns: the store's cards place them, the builder's own
     word places them, and they fire on the host's clock - the pillar
     they stand on is asked about a quarter second apart, and a gun
     whose support no longer reaches the map's floor falls with it;
   - the store: the host's own purse and every guest's own purse, the
     cards bought on the body's own account, the guns and the ammo
     and the blocks and the grenades each seat keeps to itself;
   - the ping of a streaming spawn: the walkers are raised as the
     waves come, and the field is told of each one as it appears;
   - the record book: the wave each run reached, and the best wave
     each map has ever seen.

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

/* NaN and infinity by their bits: the build's own maths may fold the
   library's word away, the bits never lie. Every word a client speaks
   is read through these, so a number that is not a number never
   becomes one. */
static int td_is_nan_double(double v) {
	unsigned long long bits;
	memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7fffffffffffffffULL) > 0x7ff0000000000000ULL;
}

static int td_is_finite_double(double v) {
	unsigned long long bits;
	memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7fffffffffffffffULL) <= 0x7ff0000000000000ULL;
}

static int td_is_finite_float(float v) {
	unsigned int bits;
	memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7fffffffu) <= 0x7f800000u;
}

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
	int hunts;         /* the hunter's own flag: the spitter at its door,
	                      the leaper by the roll the spawner draws */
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
/* A guest's own body: its pouch, its blocks and the ceiling the tough
   skin cards raise for it. The host's body keeps its own counts; a
   guest's cards are carried out on the guest's own body. */
static int td_seat_grenades[TD_COOP_MAX];
static int td_seat_blocks[TD_COOP_MAX];
static int td_seat_max_hp_bonus[TD_COOP_MAX];
static int td_seat_gun_damage_bonus[TD_COOP_MAX][3];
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
/* The service thread and the thread that stops it both look at this
   flag. It is read and written through the atomic builtins: a plain
   volatile only promises that the compiler will not cache the read,
   not that the other thread ever sees it. */
static int td_running = 0;
#define TD_RUNNING() __atomic_load_n(&td_running, __ATOMIC_ACQUIRE)
#define TD_SET_RUNNING(v) __atomic_store_n(&td_running, (v), __ATOMIC_RELEASE)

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
static void td_boom_blast_one(td_zombie* z);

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
			/* The number is checked before it becomes an int: a
			   setting that says 1e300 or "nan" would otherwise turn
			   into an undefined conversion. */
			double value = strtod(cut, NULL);
			if(!(value >= -1e9 && value <= 1e9))
				value = 0.0;
			out[n++] = (int)value;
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
					/* A nested list starts with the outer bracket; the first
					   row begins at the bracket immediately after it. */
					if(open + 1 < i && text[open + 1] == '[')
						++open;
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
	td_score_stand = -1;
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

/* A cell's own number, held in a wide hand on the way in: the line
   tool's span can be a whole map long, and a number that cannot fit an
   int is no cell at all - it is folded into the world's own range,
   where the bounds check turns it away. */
static int td_line_coord(long long v) {
	if(v < -1000000)
		return -1000000;
	if(v > 1000000)
		return 1000000;
	return (int)v;
}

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
	if(nn < 2 || !td_is_finite_double(ns[0]) || !td_is_finite_double(ns[1])) {
		td_send_seat_chat(seat,
		                  "usage: /core x y [z] (the cell; z, the layer its foot stands in)");
		return;
	}
	/* the cell is read in a bounded hand: a word of a million would
	   not fit the int the core stands on */
	if(ns[0] < -1e6 || ns[0] > 1e6 || ns[1] < -1e6 || ns[1] > 1e6) {
		td_send_seat_chat(seat, "That cell is not on the map.");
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
	/* The menu's thread publishes the hand; the server thread calls it.
	   The pointer is handed over through the atomic builtins so the
	   server thread never reads a half-written pointer. */
	__atomic_store_n(&td_map_advance_hook, hook, __ATOMIC_RELEASE);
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
	const char* (*hook)(void) = __atomic_load_n(&td_map_advance_hook, __ATOMIC_ACQUIRE);
	const char* name = hook ? hook() : NULL;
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
   own plates - fog 0x80E8FF, the builders Blue 0x0000C4, the horde
   Zombies 0x1B5E20 - and the union that points the client's own
   intel and tent drawings at the core. */
static void td_send_map_and_state(int seat) {
	unsigned char handshake[5];
	unsigned char version_get[1] = {PACKET_VERSIONGET_ID};
	unsigned char map_start[5];
	unsigned char chunk[1 + TD_SERVER_MAP_CHUNK];
	unsigned char state[1 + 31 + 52];
	size_t pos = 0;
	size_t offset = 0;

	handshake[0] = PACKET_HANDSHAKEINIT_ID;
	td_put_u32le(handshake + 1, 0);
	td_send_seat(seat, handshake, sizeof(handshake));
	td_send_seat(seat, version_get, sizeof(version_get));

	map_start[0] = PACKET_MAPSTART_ID;
	td_put_u32le(map_start + 1, (uint32_t)td_map_zlib_size);
	td_send_seat(seat, map_start, sizeof(map_start));

	while(offset < td_map_zlib_size) {
		size_t take = td_map_zlib_size - offset;
		if(take > TD_SERVER_MAP_CHUNK)
			take = TD_SERVER_MAP_CHUNK;
		chunk[0] = PACKET_MAPCHUNK_ID;
		memcpy(chunk + 1, td_map_zlib + offset, take);
		td_send_seat(seat, chunk, 1 + take);
		offset += take;
	}

	state[pos++] = PACKET_STATEDATA_ID;
	state[pos++] = (unsigned char)seat; /* the seat's own name at the table */
	state[pos++] = 0xFF; /* fog 0x80E8FF: blue, green, red */
	state[pos++] = 0xE8;
	state[pos++] = 0x80;
	state[pos++] = 0xC4; /* team 1 "Blue": the wire's blue is the byte's first */
	state[pos++] = 0x00;
	state[pos++] = 0x00;
	state[pos++] = 0x20; /* team 2 "Zombies": 0x1B5E20 */
	state[pos++] = 0x5E;
	state[pos++] = 0x1B;
	memset(state + pos, 0, 10);
	memcpy(state + pos, "Blue", 4);
	pos += 10;
	memset(state + pos, 0, 10);
	memcpy(state + pos, "Zombies", 7);
	pos += 10;
	state[pos++] = GAMEMODE_CTF;
	/* the CTF book, 52 bytes: nothing scored, ten captures no one
	   reaches, nobody holding an intel. The builders' intel stands
	   on the column's top plane and their tent one plank above it,
	   so the client draws the objective at the core itself; the
	   horde's intel and base stay buried under the bedrock. */
	state[pos++] = 0; /* team 1's score */
	state[pos++] = 0; /* team 2's score */
	state[pos++] = 10; /* the capture limit, never reached */
	state[pos++] = 0; /* nobody holds an intel */
	if(td_core_valid) {
		td_put_f32le(state + pos, (float)td_core_x + 0.5F);
		td_put_f32le(state + pos + 4, (float)td_core_y + 0.5F);
		td_put_f32le(state + pos + 8, (float)td_core_top_z);
		td_put_f32le(state + pos + 12, (float)td_core_x + 0.5F);
		td_put_f32le(state + pos + 16, (float)td_core_y + 0.5F);
		td_put_f32le(state + pos + 20, 62.9F);
		td_put_f32le(state + pos + 24, (float)td_core_x + 0.5F);
		td_put_f32le(state + pos + 28, (float)td_core_y + 0.5F);
		td_put_f32le(state + pos + 32, (float)td_core_top_z + 1.0F);
		td_put_f32le(state + pos + 36, (float)td_core_x + 0.5F);
		td_put_f32le(state + pos + 40, (float)td_core_y + 0.5F);
		td_put_f32le(state + pos + 44, 62.9F);
	} else {
		memset(state + pos, 0, 48);
	}
	pos += 48;
	td_send_seat(seat, state, pos);

	td_flush();
}

/* ------------------------------------------------------------------ */
/* the person: spawn, state, and the word of the world to it            */
/* ------------------------------------------------------------------ */

/* pyspades get_random_location: a land column in the box, on its
   top. The source's own VoxelMap::random_point - a column whose
   layer 62 stands solid is land, and a box without any still
   hands a roll out. */
#define TD_LAND_GRID 512
#define TD_LAND_ROW_WORDS (TD_LAND_GRID / 64)
#define TD_LAND_WORDS (TD_LAND_ROW_WORDS * TD_LAND_GRID)
#define TD_LAND_Z 62

/* The land index: which columns stand solid on the layer the spawner
   looks at. The spawner picks a column at random, and the old way
   asked the map itself for every cell of the ring's box - again and
   again, for every roll of every ring - which a horde at the core
   turned into seconds of frozen host. The index answers the same
   question with a bit read, and the map's own counter tells the index
   when the world has changed under it. */
static uint64_t td_land_bits[TD_LAND_WORDS];
static size_t td_land_modified = (size_t)-1;
static int td_land_ready = 0;

static int td_popcount64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_popcountll((unsigned long long)v);
#else
	int n = 0;
	while(v) {
		v &= v - 1;
		++n;
	}
	return n;
#endif
}

/* the bits from lo to hi, both ends in */
static uint64_t td_land_mask(int lo, int hi) {
	uint64_t m = ~(uint64_t)0;
	if(lo > 0)
		m &= ~(((uint64_t)1 << lo) - 1);
	if(hi < 63)
		m &= ((uint64_t)1 << (hi + 1)) - 1;
	return m;
}

/* the land of one row of the box */
static int td_land_row_count(const uint64_t* row, int x1, int x2) {
	const int w1 = x1 >> 6;
	const int w2 = (x2 - 1) >> 6;
	if(w1 == w2)
		return td_popcount64(row[w1] & td_land_mask(x1 & 63, (x2 - 1) & 63));
	{
		int n = td_popcount64(row[w1] & (~(uint64_t)0 << (x1 & 63)));
		for(int w = w1 + 1; w < w2; ++w)
			n += td_popcount64(row[w]);
		n += td_popcount64(row[w2] & td_land_mask(0, (x2 - 1) & 63));
		return n;
	}
}

/* The index's own truth: the world's, read afresh whenever the world
   has changed since the last read. */
static void td_land_sync(void) {
	if(td_land_ready && td_land_modified == td_world.modified)
		return;
	if(!td_world_valid
	   || !libvxl_map_fill_solid_columns(&td_world, TD_LAND_Z, td_land_bits,
	                                     TD_LAND_GRID, TD_LAND_GRID,
	                                     TD_LAND_ROW_WORDS)) {
		memset(td_land_bits, 0, sizeof(td_land_bits));
		td_land_ready = 0;
		td_land_modified = (size_t)-1;
		return;
	}
	td_land_modified = td_world.modified;
	td_land_ready = 1;
}

/* how many columns of the box stand solid */
static int td_land_count(int x1, int y1, int x2, int y2) {
	int n = 0;
	for(int y = y1; y < y2; ++y)
		n += td_land_row_count(td_land_bits + (size_t)y * TD_LAND_ROW_WORDS,
		                        x1, x2);
	return n;
}

/* the index-th land column of the box, in the index's own order */
static int td_land_pick(int x1, int y1, int x2, int y2, int index,
                        int* ox, int* oy) {
	for(int y = y1; y < y2; ++y) {
		const uint64_t* row = td_land_bits + (size_t)y * TD_LAND_ROW_WORDS;
		const int row_n = td_land_row_count(row, x1, x2);
		if(index < row_n) {
			for(int x = x1; x < x2; ++x) {
				if(!((row[x >> 6] >> (x & 63)) & 1))
					continue;
				if(index-- == 0) {
					*ox = x;
					*oy = y;
					return 1;
				}
			}
			return 0;
		}
		index -= row_n;
	}
	return 0;
}

static void td_random_location(int x1, int y1, int x2, int y2, int* ox, int* oy) {
	int land = 0;
	int i, j;
	int pick;

	if(x1 < 0) x1 = 0;
	if(y1 < 0) y1 = 0;
	if(x2 > 511) x2 = 511;
	if(y2 > 511) y2 = 511;
	if(x2 <= x1) x2 = x1 + 1;
	if(y2 <= y1) y2 = y1 + 1;
	/* The land of the box, read from the index: the count and the pick
	   come from the same walk, and the walk is a bit read rather than
	   a map lookup. */
	td_land_sync();
	land = td_land_count(x1, y1, x2, y2);
	if(land == 0) {
		*ox = x1 + (int)(td_rng() % (unsigned)(x2 - x1));
		*oy = y1 + (int)(td_rng() % (unsigned)(y2 - y1));
		return;
	}
	pick = (int)(td_rng() % (unsigned)land);
	if(td_land_pick(x1, y1, x2, y2, pick, ox, oy))
		return;
	/* the index and the world disagreed: the map itself has the last
	   word, walked the old way */
	for(i = x1; i < x2; ++i)
		for(j = y1; j < y2; ++j)
			if(libvxl_map_issolid(&td_world, i, j, TD_LAND_Z)) {
				if(pick-- == 0) {
					*ox = i;
					*oy = j;
					return;
				}
			}
	*ox = x1;
	*oy = y1;
}

/* A defender's rise: a random column in a ring around the core,
   rerolled every respawn, kept 30 blocks off every standing zombie
   where the map allows. The ring widens until a clean column is
   found; a map pressed on every side stands the last roll anyway.
   The source's own defender_spawn, to the letter. */
static void td_defender_spawn(float* ox, float* oy, float* oz) {
	const float keep = 30.0F;  /* blocks off a standing zombie */
	const int first_ring = 50; /* blocks out from the core */
	const int ring_rolls = 16; /* rolls a ring, then it widens */
	uint32_t top[2] = {0, 0};
	int x = 0, y = 0;
	int radius;

	for(radius = first_ring; radius < 600; radius += 25) {
		const int reach = radius;
		int x1 = td_core_x - reach, y1 = td_core_y - reach;
		int x2 = td_core_x + reach, y2 = td_core_y + reach;
		int roll;

		if(x1 < 0) x1 = 0;
		if(y1 < 0) y1 = 0;
		if(x2 > 511) x2 = 511;
		if(y2 > 511) y2 = 511;
		for(roll = 0; roll < ring_rolls; ++roll) {
			int clean = 1;
			int k;

			td_random_location(x1, y1, x2, y2, &x, &y);
			(void)libvxl_map_gettop(&td_world, x, y, top);
			for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
				const td_zombie* z = &td_zombies[k];
				float dx, dy;

				if(!z->used || !z->alive)
					continue;
				dx = z->body.pos.x - (float)x;
				dy = z->body.pos.y - (float)y;
				if(dx * dx + dy * dy < keep * keep) {
					clean = 0;
					break;
				}
			}
			if(clean) {
				*ox = (float)x + 0.5F;
				*oy = (float)y + 0.5F;
				*oz = (float)top[1] - 2.4F;
				return;
			}
		}
	}
	/* the whole map pressed: the core's own ground stands in */
	td_random_location(td_core_x - 2, td_core_y - 2, td_core_x + 3, td_core_y + 3, &x, &y);
	(void)libvxl_map_gettop(&td_world, x, y, top);
	*ox = (float)x + 0.5F;
	*oy = (float)y + 0.5F;
	*oz = (float)top[1] - 2.4F;
}

/* The join answered: the colour first, then the spawn. A person
   stands where the source's own reroll plants a defender, and the
   horde is armed at the first of them - the walkers' clock
   starts when there is somebody to walk at. */
static void td_spawn_player(void) {
	unsigned char color[5];
	unsigned char create[1 + 3 + 12 + TD_SERVER_MAX_NAME + 1];
	size_t pos = 0;
	float x = 256.0F, y = 256.0F, z = 3.0F;
	/* the bench: the word the person wore (255) seats them - the
	   body does not rise, the CreatePlayer carries the word and a
	   place to watch from (the reference parks its bench at the
	   map's corner; the seat the person last stood in sees the
	   field they defended) */
	const int bench = td_player.team == TD_TEAM_SPECTATOR;

	if(bench && td_player.spawned) {
		x = td_player.body.pos.x;
		y = td_player.body.pos.y;
		z = td_player.body.pos.z;
	}
	if(!bench && td_core_valid)
		td_defender_spawn(&x, &y, &z);

	color[0] = PACKET_SETCOLOR_ID;
	color[1] = 0;
	color[2] = td_player.blue;
	color[3] = td_player.green;
	color[4] = td_player.red;
	td_send_raw(color, sizeof(color));

	create[pos++] = PACKET_CREATEPLAYER_ID;
	create[pos++] = 0; /* the person's own id */
	create[pos++] = td_player.weapon;
	create[pos++] = td_player.team;
	td_put_vec3(create + pos, x, y, z);
	pos += 12;
	{
		size_t name_len = strlen(td_player.name);
		memcpy(create + pos, td_player.name, name_len);
		pos += name_len;
		create[pos++] = 0;
	}
	td_send_raw(create, pos);

	td_player.spawned = 1;
	if(bench) {
		td_player.alive = 0;
		/* a rise the clock still owed is owed no more: the bench
		   is not a respawn countdown away from the field */
		td_respawn_at = -1.0;
		td_physics_input_clear(&td_player.input);
		td_flush();
		return;
	}
	td_player.alive = 1;
	td_player.hp = 100 + td_max_hp_bonus;
	td_player.tool = TD_TOOL_WEAPON;
	memset(&td_player.body, 0, sizeof(td_player.body));
	td_player.body.pos.x = x;
	td_player.body.pos.y = y;
	td_player.body.pos.z = z;
	td_player.body.eye = td_player.body.pos;
	td_player.body.ori.x = 1.0F;
	td_player.body.ori.y = 0.0F;
	td_player.body.ori.z = 0.0F;
	td_player.body.since_climb = 1e9f;
	td_physics_input_clear(&td_player.input);
	td_flush();

	/* the horde's clock: armed at the first rise of a person, never
	   before - a world nobody defends holds no waves */
	if(td_horde_running() && !td_horde_armed) {
		td_horde_armed = 1;
		td_horde_restart(td_world_time);
	}

	/* the purse opens once, at the first rise: the opening hand of
	   the economy, and the ladder's free rungs with it - the dresses
	   that cost nothing are owned by all, so a defender who never
	   opens the store still wears one */
	if(!td_zc_staked) {
		char text[96];
		td_zc_staked = 1;
		td_zc = TD_STORE_START;
		td_store_level[25] = 1; /* rifle_lvl1: the rifle's own first dress */
		td_store_level[28] = 1; /* smg_lvl1: the SMG's own first dress */
		snprintf(text, sizeof(text), "%d Zedcreds in hand.", td_zc);
		td_send_chat(text);
	}
}

/* The person's own fall and hurts: SetHP, the word the client takes
   as its own health's echo. A source position tells it; nothing
   here does unless the world itself did the hurt. */
static void td_set_player_hp(int value, int kill_type, float sx, float sy, float sz) {
	unsigned char buf[1 + 1 + 1 + 12];
	if(value < 0)
		value = 0;
	/* the store's own plating: the ceiling the tough skin cards raise */
	if(value > 100 + td_max_hp_bonus)
		value = 100 + td_max_hp_bonus;
	td_player.hp = value;
	if(td_player.hp <= 0) {
		td_kill_player(-1, kill_type);
		return;
	}
	buf[0] = PACKET_SETHP_ID;
	buf[1] = (unsigned char)td_player.hp;
	buf[2] = kill_type == TD_KILL_FALL ? 0 : 1;
	td_put_vec3(buf + 3, sx, sy, sz);
	td_send_raw(buf, sizeof(buf));
}

/* ------------------------------------------------------------------ */
/* the walkers: their slots, their spawn, their fall                    */
/* ------------------------------------------------------------------ */

/* The number of the next heel print: from one, so a zero marks an
   empty slot and never a print. */
static uint32_t td_heel_stamp(void) {
	static uint32_t n = 0;
	if(++n == 0)
		n = 1;
	return n;
}

static td_zombie* td_zombie_by_id(int id) {
	if(id < TD_ZOMBIE_ID_FIRST || id > TD_ZOMBIE_ID_LAST)
		return NULL;
	if(!td_zombies[id - TD_ZOMBIE_ID_FIRST].used)
		return NULL;
	return &td_zombies[id - TD_ZOMBIE_ID_FIRST];
}

static td_zombie* td_zombie_slot(void) {
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k)
		if(!td_zombies[k].used)
			return &td_zombies[k];
	return NULL;
}

/* The xray's words stand further down the file, beside the seat's own
   claims: the flares and the marks the walkers and the wick speak. */
static unsigned td_special_flare(int special);
static int td_seat_ext_teamplay_of(int seat);
static void td_send_mark_seat(int seat, int id, unsigned rgb,
                              unsigned char flags);
static void td_send_mark(int id, unsigned rgb, unsigned char flags);

/* A zombie wears its face: told at once to a client that claimed the
   outfits, the plain Zombie the aosprotocol's fourteenth theme
   numbers 64 - the client draws ZombieGrunt1 to 3 by player id, so a
   horde has three faces. */
static void td_dress_zombie(int id, int outfit) {
	unsigned char outfit_buf[4];
	outfit_buf[0] = TD_PACKET_SETOUTFIT_ID;
	outfit_buf[1] = 0; /* Set Outfit */
	outfit_buf[2] = (unsigned char)id;
	outfit_buf[3] = (unsigned char)(outfit ? outfit : TD_OUTFIT_ZOMBIE);
	if(td_ext_outfit) {
		td_send_raw(outfit_buf, sizeof(outfit_buf));
		return;
	}
	/* the host did not claim the faces, but a guest that did is still
	   owed them: the word goes to the seats that asked for it alone */
	for(int seat = 1; seat < TD_COOP_MAX; ++seat)
		if(td_seats[seat] && td_seat_ext_outfit[seat])
			td_send_seat(seat, outfit_buf, sizeof(outfit_buf));
}

/* The horde's own word again for a client that stands back at the
   table: the walkers already on the field, whole - the CreatePlayer
   the clients read as the undead, the spade their hands are drawn
   by, and their faces for the clients that know faces. Nothing
   rises anew: the world the returner walks into is the world they
   left, and the standing is only said again, the same whole the
   claim is owed the balls in. */
static void td_zombie_full_send_seat(int seat, int outfits) {
	int k;
	for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
		const td_zombie* z = &td_zombies[k];
		unsigned char create[1 + 3 + 12 + 16];
		unsigned char tool[3];
		const char* name =
			(z->special >= 0 && z->special < TD_SPECIAL_COUNT)
			? td_specials[z->special].name : "Zombie";
		size_t name_n;
		size_t pos = 0;
		if(!z->used || !z->alive)
			continue;
		create[pos++] = PACKET_CREATEPLAYER_ID;
		create[pos++] = (unsigned char)z->id;
		create[pos++] = 0; /* no gun in the dead's hands */
		create[pos++] = 1; /* the horde's own team */
		td_put_vec3(create + pos, z->body.pos.x, z->body.pos.y,
		            z->body.pos.z);
		pos += 12;
		name_n = strlen(name);
		memcpy(create + pos, name, name_n);
		pos += name_n;
		create[pos++] = 0;
		td_send_seat(seat, create, pos);
		tool[0] = PACKET_SETTOOL_ID;
		tool[1] = (unsigned char)z->id;
		tool[2] = TD_TOOL_SPADE;
		td_send_seat(seat, tool, sizeof(tool));
		if(outfits) {
			unsigned char outfit[4];
			outfit[0] = TD_PACKET_SETOUTFIT_ID;
			outfit[1] = 0; /* Set Outfit */
			outfit[2] = (unsigned char)z->id;
			outfit[3] = (unsigned char)(z->outfit ? z->outfit
			                                      : TD_OUTFIT_ZOMBIE);
			td_send_seat(seat, outfit, sizeof(outfit));
		}
		/* A brute stands out of the crowd from the door, its
		   silhouette flared the colour of its own skin: the mark
		   the joiner is owed, the same the walker carried out. */
		if(z->special >= 0 && z->special < TD_SPECIAL_COUNT
		   && td_seat_ext_teamplay_of(seat))
			td_send_mark_seat(seat, z->id,
			                  td_special_flare(z->special), 1);
	}
}

/* The walker's rise: the wire's own whole word - the CreatePlayer
   with the team the clients read as the undead, the spade its hands
   are drawn by, its face for the clients that know faces - and the
   body the physics seats where the wave placed it. Its line: the
   tail of its corner, single file the source keeps. */
static void td_spawn_zombie(const td_horde_spawn_at* at, int special,
                            int off_ledger) {
	unsigned char create[1 + 3 + 12 + 16];
	unsigned char tool[3];
	td_zombie* z = td_zombie_slot();
	const td_special_tuning* st =
		(special >= 0 && special < TD_SPECIAL_COUNT)
		? &td_specials[special] : NULL;
	const char* name = st ? st->name : "Zombie";
	size_t name_n = strlen(name);
	size_t pos = 0;
	td_zombie* tail = NULL;
	float x = (float)at->x + 0.5F;
	float y = (float)at->y + 0.5F;
	float zpos = (float)at->z - 2.4F;

	if(!z)
		return;
	memset(z, 0, sizeof(*z));
	z->used = 1;
	z->alive = 1;
	z->hp = 100;
	z->id = TD_ZOMBIE_ID_FIRST + (int)(z - td_zombies);
	z->special = st ? special : -1;
	z->off_ledger = off_ledger ? 1 : 0;
	z->outfit = st ? st->outfit : 0;
	z->bounty = st ? st->bounty : 0;
	/* The leaper picks its behaviour at the door: the walk with the
	   pack like any grunt, or the hunt of the living on its own -
	   which one it is, the spawner draws at the turn of the roll. A
	   hunter spawned at the door takes a breath before its first arc:
	   the person earns their eye on the chase. */
	if(special == TD_SPECIAL_LEAPER) {
		z->hunts = (int)(td_rng() % 100u) < TD_LEAPER_HUNT_CHANCE ? 1 : 0;
		z->leap_ready = td_world_time + 2.0;
	}
	/* The spitter hunts from the door itself: no roll holds its
	   stand back, for a hunt with no other name to it still owes
	   the hunt a name - its press begins with its own vote. */
	if(special == TD_SPECIAL_SPITTER)
		z->hunts = 1;
	z->spawn_corner = at->corner >= 0 ? at->corner : -1;
	if(z->spawn_corner >= 0 && z->spawn_corner < TD_H_SITES) {
		if(td_pack_tail[z->spawn_corner] >= 0) {
			td_zombie* t = td_zombie_by_id(td_pack_tail[z->spawn_corner]);
			if(t && t->alive)
				tail = t;
		}
		td_pack_tail[z->spawn_corner] = z->id;
	}
	z->ahead_id = tail ? tail->id : -1;
	z->spade_at = -1e9;
	z->stuck_at = -1.0;
	z->bomb_at = -1.0;   /* the boomer's wick starts unlit */
	z->bomb_beat_at = 0.0;
	z->dig_watch_at = -1.0;
	z->detour_at = -1.0;
	z->pounce_at = -1e9;
	z->teleport_at = -1e9;
	z->foot_dist = -1;
	z->born_at = td_world_time;
	z->body.pos.x = x;
	z->body.pos.y = y;
	z->body.pos.z = zpos;
	z->body.eye = z->body.pos;
	z->body.ori.x = -1.0F; /* the horde faces the builders */
	z->body.ori.y = 0.0F;
	z->body.ori.z = 0.0F;
	z->body.since_climb = 1e9f;
	z->walk_ref = z->body.pos;
	z->walk_ref_at = td_world_time;
	z->stuck_ref = z->body.pos;

	pos = 0;
	create[pos++] = PACKET_CREATEPLAYER_ID;
	create[pos++] = (unsigned char)z->id;
	create[pos++] = 0; /* no gun in the dead's hands */
	create[pos++] = 1; /* the horde's own team */
	td_put_vec3(create + pos, x, y, zpos);
	pos += 12;
	memcpy(create + pos, name, name_n);
	pos += name_n;
	create[pos++] = 0;
	td_send_raw(create, pos);

	tool[0] = PACKET_SETTOOL_ID;
	tool[1] = (unsigned char)z->id;
	tool[2] = TD_TOOL_SPADE;
	td_send_raw(tool, sizeof(tool));

	td_dress_zombie(z->id, z->outfit);
	/* The brute's own flare, told with its face: the mark the
	   silhouettes stand the walker in, its colour the skin's own. */
	if(st)
		td_send_mark(z->id, td_special_flare(z->special), 1);
	td_flush();
}

/* The swing the clients animate: the teeth and the spade's stroke,
   shown as the WeaponInput the walker's own client would send. */
static void td_show_swing(td_zombie* z, double span) {
	unsigned char buf[3];
	if(z->swing_shown)
		return;
	z->swing_shown = 1;
	z->swing_until = td_world_time + span;
	buf[0] = PACKET_WEAPONINPUT_ID;
	buf[1] = (unsigned char)z->id;
	buf[2] = 1;
	td_send_raw_unreliable(buf, sizeof(buf));
}

/* A walker down: the wire's KillAction - its slot freed, never a
   respawn - and the pack's line handed over the source's way: whoever
   followed it follows whoever it followed. */
static void td_kill_zombie(td_zombie* z, int killer_id, int kill_type) {
	unsigned char buf[5];
	double delay = 2.0;
	if(!z->used || !z->alive)
		return;
	if(!z->off_ledger)
		td_horde_on_zombie_killed();
	/* a walker down pays its bounty to the hand that felled it, and
	   nothing to a fall of its own */
	if(killer_id >= 0) {
		/* the hand is the seat that felled it: the host's own purse
		   for the host's hand, the guest's own purse for a guest's
		   hand - the bounty never travels to another seat */
		if(killer_id > 0 && killer_id < TD_COOP_MAX)
			td_seat_zc[killer_id] += TD_STORE_PER_KILL + z->bounty;
		else
			td_zc += TD_STORE_PER_KILL + z->bounty;
	}
	{
		const int fallen_ahead = z->ahead_id;
		for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
			td_zombie* q = &td_zombies[k];
			if(q->used && q->alive && q->ahead_id == z->id)
				q->ahead_id = fallen_ahead;
		}
		z->ahead_id = -1;
	}
	z->alive = 0;
	buf[0] = PACKET_KILLACTION_ID;
	buf[1] = (unsigned char)z->id;
	buf[2] = (unsigned char)(killer_id >= 0 ? killer_id : z->id);
	buf[3] = (unsigned char)kill_type;
	buf[4] = (unsigned char)((int)delay + 1);
	td_send_raw(buf, sizeof(buf));
	z->free_at = td_world_time + delay;
	/* A boomer always bursts in the end: any road out of the world
	   ends in the burst, the shot as much as the wick. */
	if(z->special == TD_SPECIAL_BOOMER && td_world_valid)
		td_boom_blast(z);
}

/* The person down: the wire's KillAction, the respawn three seconds
   the client counts itself, and the world holds the seat until its
   EXISTINGPLAYER says the client sat back down. */
static void td_kill_player(int killer_id, int kill_type) {
	unsigned char buf[5];
	if(!td_player.alive)
		return;
	td_player.alive = 0;
	td_player.hp = 0;
	buf[0] = PACKET_KILLACTION_ID;
	buf[1] = 0;
	buf[2] = (unsigned char)(killer_id >= 0 ? killer_id : 0);
	buf[3] = (unsigned char)kill_type;
	buf[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
	td_send_raw(buf, sizeof(buf));
	td_flush();
	/* the seat rises again on the host's own clock, the reference's
	   own way: the client counts the coin, the server keeps the word */
	td_respawn_at = td_world_time + TD_RESPAWN_SECONDS;
}

/* The /kill word: one's own hand on one's own coin, a fall the wire
   tells the same way the acid's tells. Nothing is said - the dead owe
   no words. */
static void td_kill_command(int seat) {
	if(seat == 0) {
		if(td_player.alive)
			td_kill_player(-1, TD_KILL_FALL);
		return;
	}
	if(!td_seats[seat] || !td_seat_alive[seat])
		return;
	{
		unsigned char kill[5];
		td_seat_alive[seat] = 0;
		td_seat_hp[seat] = 0;
		kill[0] = PACKET_KILLACTION_ID;
		kill[1] = (unsigned char)seat;
		kill[2] = 0;
		kill[3] = TD_KILL_FALL;
		kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
		td_send_raw(kill, sizeof(kill));
		td_flush();
	}
}

/* A fellow's own hurts: the same teeth the host feels, told to that
   seat's HUD alone; the bite that empties it is told to the whole
   table, and the seat's own client counts its coin and sits back
   down with its own EXISTINGPLAYER. */
static void td_seat_bite(int seat, td_zombie* z) {
	unsigned char buf[1 + 1 + 1 + 12];
	td_seat_hp[seat] -= 34;
	if(td_seat_hp[seat] <= 0) {
		unsigned char kill[5];
		td_seat_alive[seat] = 0;
		td_seat_hp[seat] = 0;
		kill[0] = PACKET_KILLACTION_ID;
		kill[1] = (unsigned char)seat;
		kill[2] = (unsigned char)z->id;
		kill[3] = TD_KILL_MELEE;
		kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
		td_send_raw(kill, sizeof(kill));
		td_flush();
		return;
	}
	buf[0] = PACKET_SETHP_ID;
	buf[1] = (unsigned char)td_seat_hp[seat];
	buf[2] = 1;
	td_put_vec3(buf + 3, z->body.pos.x, z->body.pos.y, z->body.pos.z);
	td_send_seat(seat, buf, sizeof(buf));
}

/* The fallen keep their slot a moment so their fall is seen, then
   the rest of the wave may have it. */
static void td_free_dead_zombies(void) {
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		if(z->used && !z->alive && td_world_time >= z->free_at)
			memset(z, 0, sizeof(*z));
	}
}

/* The person's position, as told by the client's own report: taken
   as sent, at any rate - there is no internet between the client
   and here. */
static void td_on_position(const unsigned char* body, size_t len) {
	float v[3];
	if(len < 12 || !td_player.alive)
		return;
	memcpy(v, body, sizeof(v));
	if(!td_is_finite_float(v[0]) || !td_is_finite_float(v[1])
	   || !td_is_finite_float(v[2]))
		return;
	td_player.body.pos.x = v[0];
	td_player.body.pos.y = v[1];
	td_player.body.pos.z = v[2];
	td_player.body.eye = td_player.body.pos;
}

static void td_on_orientation(const unsigned char* body, size_t len) {
	float v[3];
	float l;
	if(len < 12)
		return;
	memcpy(v, body, sizeof(v));
	if(!td_is_finite_float(v[0]) || !td_is_finite_float(v[1])
	   || !td_is_finite_float(v[2]))
		return;
	l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if(!td_is_finite_float(l) || l < 1e-4f)
		return;
	td_player.body.ori.x = v[0] / l;
	td_player.body.ori.y = v[1] / l;
	td_player.body.ori.z = v[2] / l;
}

/* ------------------------------------------------------------------ */
/* the walkers' memory: the prints of the heels                         */
/* ------------------------------------------------------------------ */

/* A print stepped past at this width of its side is trodden too. The
   plane is drawn between the print's neighbours in the walk, as far
   as the ring still holds either. */
static int td_trodden_beside(const td_zombie* a, int slot, float x, float y) {
	static const float kPrintShoulder = 1.0F;
	const uint32_t s = a->heel_seq[slot];
	const int before = (slot + TD_HEEL_N - 1) % TD_HEEL_N;
	const int after = (slot + 1) % TD_HEEL_N;
	int has_before = a->heel_seq[before] != 0 && a->heel_seq[before] < s;
	int has_after = a->heel_seq[after] != 0 && a->heel_seq[after] > s;
	float ax, ay, bx, by, dx, dy, n, rx, ry, lat;
	if(!has_before && !has_after)
		return 0;
	ax = a->heel_x[slot];
	ay = a->heel_y[slot];
	bx = ax;
	by = ay;
	if(has_before) {
		ax = a->heel_x[before];
		ay = a->heel_y[before];
	}
	if(has_after) {
		bx = a->heel_x[after];
		by = a->heel_y[after];
	}
	dx = bx - ax;
	dy = by - ay;
	n = sqrtf(dx * dx + dy * dy);
	if(n < 1e-3F)
		return 0;
	rx = x - a->heel_x[slot];
	ry = y - a->heel_y[slot];
	if(rx * dx + ry * dy <= 0.0F)
		return 0; /* not past it yet */
	lat = fabsf(rx * dy - ry * dx) / n;
	return lat < kPrintShoulder;
}

/* The next print the follower owes a step to: the oldest print of the
   one ahead its own feet have not stood on yet, -1 nothing owed. */
static int td_ahead_print(const td_zombie* a, float x, float y) {
	static const float kPrintTouch = 0.7F;
	int chosen = -1;
	float nearer_later = -1.0F;
	for(int k = 0; k < TD_HEEL_N; ++k) {
		const int slot = (a->heel_head + TD_HEEL_N - 1 - k) % TD_HEEL_N;
		const uint32_t s = a->heel_seq[slot];
		float ddx, ddy, d2;
		if(s == 0)
			continue; /* an empty slot is no print */
		ddx = a->heel_x[slot] - x;
		ddy = a->heel_y[slot] - y;
		d2 = ddx * ddx + ddy * ddy;
		if(d2 >= kPrintTouch * kPrintTouch && !td_trodden_beside(a, slot, x, y) &&
		   (nearer_later < 0.0F || nearer_later >= d2))
			chosen = slot; /* nothing later lies nearer: still owed */
		nearer_later = nearer_later < 0.0F ? d2 : (d2 < nearer_later ? d2 : nearer_later);
	}
	return chosen;
}

/* A walker that walks out of the pack hands its line over, so the
   single file of the waves keeps both its shape and its road. */
static void td_hand_pack_over(td_zombie* p) {
	const int hand = p->ahead_id;
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* q = &td_zombies[k];
		if(!q->used || !q->alive)
			continue;
		if(q->ahead_id != p->id)
			continue;
		q->ahead_id = hand;
	}
	if(p->spawn_corner >= 0 && p->spawn_corner < TD_H_SITES &&
	   td_pack_tail[p->spawn_corner] == p->id)
		td_pack_tail[p->spawn_corner] = hand;
	p->ahead_id = -1;
}

/* The crossing the field prices one jump is taken as one jump: the
   plain hop with a walk behind it mounts the lip of two the way any
   player mounts it, tick after tick, the flight its own cadence. */
static void td_vault_crossing(td_zombie* p, int fz, int tz, float gap) {
	static const float kVaultReach = 1.5F;
	if(fz - tz != TD_H_WALK_CLIMB)
		return;
	if(gap > kVaultReach)
		return;
	if(p->body.airborne)
		return;
	p->input.jump = 1;
}

/* ------------------------------------------------------------------ */
/* the spade's lead: the dig walk's advice for the pinned              */
/* ------------------------------------------------------------------ */

/* One stroke of the spade: the cell comes off the map, the wire and
   the horde's field both told, the world kept true. */
static void td_spade_cell(td_zombie* z, int x, int y, int zz) {
	unsigned char buf[1 + 1 + 1 + 12];
	buf[0] = PACKET_BLOCKACTION_ID;
	buf[1] = (unsigned char)z->id;
	buf[2] = TD_DESTROY_BLOCK;
	td_put_u32le(buf + 3, (uint32_t)x);
	td_put_u32le(buf + 7, (uint32_t)y);
	td_put_u32le(buf + 11, (uint32_t)zz);
	td_send_raw(buf, sizeof(buf));
	if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h && zz >= 0 && zz < td_world_d)
		libvxl_map_setair(&td_world, x, y, zz);
	td_horde_map_edit(x, y, zz, 0);
}

/* The spade's lead, the source's own: the dig walk's advice, for a
   walker the legs' walk has no honest word for - `leg_led` is that
   word. THE ROAD IS THE ROAD: the spade is a rescue and only that -
   the licence of the pinned, the watch of the milling, the weighing
   of the detour, and the grip of work a stroke already begun holds.
   The lane the stroke cuts runs three wide, the flight a stair of
   rooms the dead walk under and hop two more over, and the core's
   own column and ground are never touched. */
static int td_dig_lead(td_zombie* p, int leg_led) {
	static const double kStuckDigWindup = 2.0;
	static const double kDigWatchSeconds = 8.0;
	static const double kDigDetourSeconds = 2.0;
	static const double kDigStaySeconds = 2.0;
	static const int kDigDetour = 50;
	static const int kDigLaneMargin = 3;
	static const int kDigFlightDepth = 3;

	int cx, cy, fz, tx, ty, tz;
	float ox, oy, dx, dy, dl;
	int climb, spade_z = -1, flight = 0;
	int fx, fy, along_x, lx, ly;
	int took = 0;
	const double now = td_world_time;

	if(!td_horde_running() || !td_horde_dig_enabled() || p->body.airborne)
		return 0;
	cx = (int)floorf(p->body.pos.x);
	cy = (int)floorf(p->body.pos.y);
	fz = (int)floorf(p->body.pos.z + 2.25F);

	/* the three licences: the stuck head past its windup, the miller
	   the watch has caught, the detour the weighing owes */
	{
		const int stuck_licence = p->stuck_at >= 0.0 && !leg_led &&
		                         now - p->stuck_at >= kStuckDigWindup &&
		                         now - p->spade_at >= td_horde_dig_seconds();
		const int watch_licence = p->dig_watch_at >= 0.0 &&
		                          now - p->dig_watch_at >= kDigWatchSeconds &&
		                          now - p->spade_at >= td_horde_dig_seconds();
		const int detour_licence = leg_led && p->stuck_at >= 0.0 &&
		                          p->detour_at >= 0.0 &&
		                          now - p->detour_at >= kDigDetourSeconds &&
		                          now - p->spade_at >= td_horde_dig_seconds();
		const int licensed = stuck_licence || watch_licence || detour_licence;
		const int working = now - p->spade_at < kDigStaySeconds;
		if(leg_led && !licensed && !working)
			return 0;

		tx = cx;
		ty = cy;
		tz = fz;
		if(!td_horde_next_dig_step(cx, cy, fz, &tx, &ty, &tz)) {
			/* the licensed head reads the one column it faces
			   straight off the map: solid at its own foot level,
			   up to the run's own top, chipped from the top */
			int sx = 0, sy = 0;
			if(!licensed && !working)
				return 0;
			ox = fabsf(p->body.ori.x);
			oy = fabsf(p->body.ori.y);
			if(ox > oy)
				sx = p->body.ori.x > 0.0F ? 1 : -1;
			else if(oy > 1e-3F)
				sy = p->body.ori.y > 0.0F ? 1 : -1;
			else
				return 0; /* facing nowhere in particular */
			tx = cx + sx;
			ty = cy + sy;
			{
				/* a face may hang as well as stand: a lip riding
				   over a passage corners the walker the same */
				const int hanging = !td_horde_solid(tx, ty, fz - 1) &&
				                    td_horde_solid(tx, ty, fz - 2);
				int z0;
				if(!hanging && !td_horde_solid(tx, ty, fz - 1))
					return 0; /* nothing to stand against at the feet */
				z0 = hanging ? fz - 2 : fz - 1;
				while(z0 > 0 && td_horde_solid(tx, ty, z0 - 1))
					--z0;
				tz = z0;
			}
		}
	}

	dx = (float)tx + 0.5F - p->body.pos.x;
	dy = (float)ty + 0.5F - p->body.pos.y;
	dl = sqrtf(dx * dx + dy * dy);
	if(dl > 1e-3F) {
		p->body.ori.x = dx / dl;
		p->body.ori.y = dy / dl;
		p->body.ori.z = 0.0F;
	}

	/* the crossing against the jump: a climb the legs cannot make is
	   the column to come down, from its own top */
	climb = tz < fz ? fz - tz : 0;
	if(climb > TD_H_WALK_CLIMB) {
		/* THE FRONTAL OATH: of the four neighbours, the face is the
		   one solid at the standing head whose run stands the
		   tallest, and the stair is cut entrance-first INTO it */
		int wx = cx, wy = cy, wz = -1, best = -1;
		static const int kFx[4] = {1, -1, 0, 0};
		static const int kFy[4] = {0, 0, 1, -1};
		for(int n = 0; n < 4; ++n) {
			const int nx = cx + kFx[n], ny = cy + kFy[n];
			const int hanging = !td_horde_solid(nx, ny, fz - 1) &&
			                    td_horde_solid(nx, ny, fz - 2);
			int z0, c0;
			if(!hanging && !td_horde_solid(nx, ny, fz - 1))
				continue;
			z0 = hanging ? fz - 2 : fz - 1;
			while(z0 > 0 && td_horde_solid(nx, ny, z0 - 1))
				--z0;
			c0 = fz - z0;
			if(c0 > best) {
				best = c0;
				wx = nx;
				wy = ny;
				wz = z0;
			}
		}
		if(best > 0) {
			tx = wx;
			ty = wy;
			tz = wz;
			spade_z = wz;
		} else {
			spade_z = tz;
		}
		flight = 1;
	} else if(tz > fz) {
		for(int z = fz; z < tz; ++z) {
			if(td_horde_solid(tx, ty, z)) {
				spade_z = z;
				break;
			}
		}
	}

	/* the lane the stroke cuts runs three wide, on the axis the walk
	   does not step along */
	fx = tx - cx;
	fy = ty - cy;
	along_x = fx * fx >= fy * fy;
	lx = along_x ? 0 : 1;
	ly = along_x ? 1 : 0;

	if(spade_z >= 0) {
		p->input.mf = 0; /* it works standing, not pressed at its wall */
		/* the heel never swings: the breach it waits for is its
		   head's work, not a follower's */
		if(p->ahead_id >= 0 && p->stuck_at < 0.0)
			return 1;
		if(now < p->spade_at + td_horde_dig_seconds())
			return 1;
		if(!td_horde_solid(tx, ty, spade_z))
			return 1; /* the field has not caught up yet */
		if(td_core_column_cell(tx, ty, spade_z))
			return 1;
		if(td_core_zone_cell(tx, ty, spade_z))
			return 1; /* the marker's ground holds the marker's word */
		if(flight) {
			/* the staircase cut whole flights at a stroke: the
			   strips run into the face a block a strip, each
			   strip's room a step higher, the tread never touched,
			   THE ROOM STANDS kStandHead AND HOPS TWO MORE */
			for(int i = 0; i < kDigFlightDepth; ++i) {
				const int sx = tx + fx * i;
				const int sy = ty + fy * i;
				for(int j = -1 - kDigLaneMargin; j <= 1 + kDigLaneMargin; ++j) {
					const int bx = sx + lx * j;
					const int by = sy + ly * j;
					for(int k = 0; k < TD_H_STAND_HEAD + 2; ++k) {
						const int bz = fz - i - k;
						if(bz < 0)
							continue;
						if(!td_horde_solid(bx, by, bz))
							continue;
						if(td_core_column_cell(bx, by, bz))
							continue;
						if(td_core_zone_cell(bx, by, bz))
							continue;
						td_spade_cell(p, bx, by, bz);
						took = 1;
					}
				}
			}
		} else {
			for(int i = -1; i <= 1; ++i) {
				const int bx = tx + lx * i;
				const int by = ty + ly * i;
				if(i != 0 && !td_horde_solid(bx, by, spade_z))
					continue; /* a mate rides along only onto rock */
				if(td_core_column_cell(bx, by, spade_z))
					continue;
				if(td_core_zone_cell(bx, by, spade_z))
					continue;
				td_spade_cell(p, bx, by, spade_z);
				took = 1;
			}
		}
		if(took) {
			p->spade_at = now;
			td_show_swing(p, td_horde_dig_seconds());
			return 1;
		}
		return 0; /* a stroke that moved nothing is no work */
	}
	/* a step, or a drop of honest air: walked, not spaded */
	p->input.mf = 1;
	return 1;
}

/* ------------------------------------------------------------------ */
/* the mercy of the road                                                */
/* ------------------------------------------------------------------ */

/* The pack the terrain pinned, carried down its own road: the last
   resort, the spade's trace of the way home, kTeleportAhead treads
   down the first floor the legs count under the clearing a wave is
   born in - the whole line rides, their scores wiped, their order
   kept. No road the spade walk holds: the ring instead, the first
   counted ground around the stuck spot. */
static void td_teleport_pinned(td_zombie* p) {
	static const int kTeleportAhead = 12;
	static const double kTeleportAgain = 20.0;
	td_horde_cell route[4096];
	int cx, cy, n, i;
	const double now = td_world_time;

	if(p->body.airborne)
		return;
	if(now - p->teleport_at < kTeleportAgain)
		return;
	cx = (int)floorf(p->body.pos.x);
	cy = (int)floorf(p->body.pos.y);

	n = td_horde_trace_dig(cx, cy, route, (int)(sizeof(route) / sizeof(route[0])));
	if(n > kTeleportAhead) {
		for(i = kTeleportAhead; i < n; ++i) {
			const int zl = td_horde_stand_floor(route[i].x, route[i].y);
			float dx, dy, dz;
			if(zl < 0)
				continue; /* no legs-counted floor the born clear above */
			dx = (float)route[i].x + 0.5F;
			dy = (float)route[i].y + 0.5F;
			dz = (float)zl - 2.4F;
			{
				/* the whole line of it rides */
				int line[TD_ZOMBIE_MAX];
				int ln = 0;
				line[ln++] = p->id;
				for(int k = 0; k < ln && ln < TD_ZOMBIE_MAX; ++k) {
					td_zombie* head = td_zombie_by_id(line[k]);
					if(!head)
						continue;
					for(int q = 0; q < TD_ZOMBIE_MAX; ++q) {
						td_zombie* qq = &td_zombies[q];
						if(qq->used && qq->alive && qq->ahead_id == head->id && ln < TD_ZOMBIE_MAX) {
							int dup = 0;
							for(int m = 0; m < ln; ++m)
								if(line[m] == qq->id)
									dup = 1;
							if(!dup)
								line[ln++] = qq->id;
						}
					}
				}
				for(int k = 0; k < ln; ++k) {
					td_zombie* q = td_zombie_by_id(line[k]);
					if(!q)
						continue;
					memset(&q->body, 0, sizeof(q->body));
					q->body.pos.x = dx;
					q->body.pos.y = dy;
					q->body.pos.z = dz;
					q->body.eye = q->body.pos;
					q->body.since_climb = 1e9f;
					td_physics_input_clear(&q->input);
					q->foot_dist = -1;
					q->stall_windows = 0;
					q->stuck_at = -1.0;
					q->dig_watch_at = -1.0;
					q->detour_at = -1.0;
					q->walk_ref = q->body.pos;
					q->walk_ref_at = now;
					q->teleport_at = now;
					q->spade_at = -1e9;
				}
			}
			return;
		}
	}

	/* the ring: the first counted ground around the stuck spot */
	{
		int bx = -1, by = 0, bz = 0;
		for(int r = 2; bx < 0 && r <= 32; ++r) {
			for(int ddx = -r; ddx <= r && bx < 0; ++ddx) {
				const int ex = r - (ddx < 0 ? -ddx : ddx);
				for(int ddy = -ex; ddy <= ex; ++ddy) {
					if((ddy < 0 ? -ddy : ddy) != ex && (ddx < 0 ? -ddx : ddx) != r)
						continue; /* the ring alone */
					{
						const int qx = cx + ddx, qy = cy + ddy;
						int zl;
						if(qx < 0 || qy < 0 || qx > 511 || qy > 511)
							continue;
						zl = td_horde_stand_floor(qx, qy);
						if(zl < 0)
							continue;
						if(td_horde_distance_at(qx, qy, zl) < 0 &&
						   td_horde_distance_at(qx, qy, zl - 1) < 0 &&
						   td_horde_dig_distance_at(qx, qy, zl) < 0 &&
						   td_horde_dig_distance_at(qx, qy, zl - 1) < 0)
							continue; /* neither walk counts it */
						bx = qx;
						by = qy;
						bz = zl;
						break;
					}
				}
			}
		}
		if(bx < 0)
			return; /* no counted ground around: it stands */
		{
			int line[TD_ZOMBIE_MAX];
			int ln = 0;
			const float dx = (float)bx + 0.5F, dy = (float)by + 0.5F, dz = (float)bz - 2.4F;
			line[ln++] = p->id;
			for(int k = 0; k < ln && ln < TD_ZOMBIE_MAX; ++k) {
				td_zombie* head = td_zombie_by_id(line[k]);
				if(!head)
					continue;
				for(int q = 0; q < TD_ZOMBIE_MAX; ++q) {
					td_zombie* qq = &td_zombies[q];
					if(qq->used && qq->alive && qq->ahead_id == head->id && ln < TD_ZOMBIE_MAX) {
						int dup = 0;
						for(int m = 0; m < ln; ++m)
							if(line[m] == qq->id)
								dup = 1;
						if(!dup)
							line[ln++] = qq->id;
					}
				}
			}
			for(int k = 0; k < ln; ++k) {
				td_zombie* q = td_zombie_by_id(line[k]);
				if(!q)
					continue;
				memset(&q->body, 0, sizeof(q->body));
				q->body.pos.x = dx;
				q->body.pos.y = dy;
				q->body.pos.z = dz;
				q->body.eye = q->body.pos;
				q->body.since_climb = 1e9f;
				td_physics_input_clear(&q->input);
				q->foot_dist = -1;
				q->stall_windows = 0;
				q->stuck_at = -1.0;
				q->dig_watch_at = -1.0;
				q->detour_at = -1.0;
				q->walk_ref = q->body.pos;
				q->walk_ref_at = now;
				q->teleport_at = now;
				q->spade_at = -1e9;
			}
		}
	}
}

/* ------------------------------------------------------------------ */
/* the teeth's reach to the core                                       */
/* ------------------------------------------------------------------ */

static int td_zombie_at_core(int cx, int cy, int fz) {
	return td_horde_near_core(cx, cy, 2) && fz > td_core_ground_z - 3 &&
	       fz <= td_core_ground_z + 1;
}

static int td_zombie_hp(const td_zombie* z) {
	return z->hp;
}

/* The walkers' own hide: the hurt lands, the fall follows, and the
   wire needs no SetHP for the dead - the clients read their deaths
   from the KillAction alone. The killer is the seat that felled it,
   or -1 when nobody's hand did: the fall's own bounty then belongs to
   nobody. */
static void td_hurt_zombie(td_zombie* z, int hp_value, int kill_type,
                           int killer) {
	if(!z->used || !z->alive)
		return;
	/* The tank's hide: each hurt leaves it standing a share of
	   itself, and the rounds a volley pays whole come a tenth at a
	   time, gathering on the hide until a whole rounds off. A heal
	   reads the other way and passes through untouched. */
	if(z->special == TD_SPECIAL_TANK && hp_value < z->hp) {
		const double owed = z->hide_dust
		    + (double)(z->hp - hp_value)
		      * (double)td_specials[TD_SPECIAL_TANK].keeps / 100.0;
		const int whole = (int)owed;
		z->hide_dust = owed - (double)whole;
		hp_value = z->hp - whole;
	}
	if(hp_value <= 0) {
		td_kill_zombie(z, killer, kill_type);
		return;
	}
	if(hp_value > 100)
		hp_value = 100;
	z->hp = hp_value;
}

/* Teeth: the core first, any person in reach second. A bite a 0.8 s,
   ten off the core, the alarm once every four. */
static void td_zombie_bite(td_zombie* p) {
	const double now = td_world_time;
	int cx, cy, fz, bit = 0;

	if(now < p->next_bite)
		return;
	cx = (int)floorf(p->body.pos.x);
	cy = (int)floorf(p->body.pos.y);
	fz = (int)floorf(p->body.pos.z + 2.25F);

	if(td_zombie_at_core(cx, cy, fz)) {
		/* the teeth stay off a spent core: the run is already lost */
		if(td_horde_core_hp() > 0) {
			td_horde_on_core_damaged(10);
			bit = 1;
			if(now >= td_core_alarm_at) {
				char text[96];
				td_core_alarm_at = now + 4.0;
				snprintf(text, sizeof(text), "The core is under attack! Core %d", td_horde_core_hp());
				td_send_chat(text);
			}
		}
	}
	if(!bit && td_player.alive && td_player.spawned) {
		const float dx = td_player.body.pos.x - p->body.pos.x;
		const float dy = td_player.body.pos.y - p->body.pos.y;
		const float dz = td_player.body.pos.z - p->body.pos.z;
		if(dx * dx + dy * dy + dz * dz <= 3.0F * 3.0F) {
			td_set_player_hp(td_player.hp - 34, TD_KILL_MELEE,
			                 p->body.pos.x, p->body.pos.y, p->body.pos.z);
			bit = 1;
		}
	}
	if(!bit) {
		/* the teeth try every seated fellow too: their own step
		   reports are the only word of where they stand, and
		   that word is enough for the teeth */
		int seat;
		for(seat = 1; seat < TD_COOP_MAX; ++seat) {
			float dx, dy, dz;
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat])
				continue;
			dx = td_seat_pos[seat][0] - p->body.pos.x;
			dy = td_seat_pos[seat][1] - p->body.pos.y;
			dz = td_seat_pos[seat][2] - p->body.pos.z;
			if(dx * dx + dy * dy + dz * dz > 3.0F * 3.0F)
				continue;
			td_seat_bite(seat, p);
			bit = 1;
		}
	}
	if(bit) {
		p->next_bite = now + 0.8;
		td_show_swing(p, 0.4); /* the teeth the clients animate */
	}
}

/* ------------------------------------------------------------------ */
/* the steer: the walk of the walking dead                              */
/* ------------------------------------------------------------------ */

/* The person the hunt names, the horde's own vote: every hunter picks
   the living one nearest it, and the name with the most votes is the
   one the whole hunt chases - read fresh every tick, so nobody
   hunting or nobody living means no name, and the hunt stands down. */
static int td_hunt_focus = -1;

/* Whether a seat's person stands living in the world. */
static int td_person_alive(int seat) {
	if(seat < 0)
		return 0;
	if(seat == 0)
		return td_player.spawned && td_player.alive;
	return td_seats[seat] && td_seat_alive[seat];
}

/* The place a seat's person stands at, when they stand living. */
static int td_person_pos(int seat, float* pos) {
	if(!td_person_alive(seat))
		return 0;
	if(seat == 0) {
		pos[0] = td_player.body.pos.x;
		pos[1] = td_player.body.pos.y;
		pos[2] = td_player.body.pos.z;
		return 1;
	}
	if(!td_seat_pos_known[seat])
		return 0;
	pos[0] = td_seat_pos[seat][0];
	pos[1] = td_seat_pos[seat][1];
	pos[2] = td_seat_pos[seat][2];
	return 1;
}

/* The pace a seat's person moves at, blocks a 32nd of a second: the
   host's own body answers; a guest's steps are the only word of
   where they stand, and no word of how fast - their aim reads a
   body standing still (the source leads its pounce by the person's
   pace; a guest the port owes no pace to is pounced as standing). */
static void td_person_vel(int seat, float* vel) {
	vel[0] = 0.0f;
	vel[1] = 0.0f;
	vel[2] = 0.0f;
	if(seat == 0) {
		vel[0] = td_player.body.vel.x;
		vel[1] = td_player.body.vel.y;
		vel[2] = td_player.body.vel.z;
	}
}

/* The vote itself, a fresh name every tick. */
static void td_hunt_vote(void) {
	int votes[TD_COOP_MAX];
	int seat;
	memset(votes, 0, sizeof(votes));
	td_hunt_focus = -1;
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		int best = -1;
		float bd = 0.0f;
		if(!z->used || !z->alive)
			continue;
		/* the hunters of the living vote, and the boomer with them -
		   but it votes only inside the reach of its chase, for a
		   person it cannot press holds none of its mind */
		if(!z->hunts && z->special != TD_SPECIAL_BOOMER)
			continue;
		for(seat = 0; seat < TD_COOP_MAX; ++seat) {
			float pos[3];
			float dx, dy;
			if(!td_person_pos(seat, pos))
				continue;
			dx = pos[0] - z->body.pos.x;
			dy = pos[1] - z->body.pos.y;
			if(best < 0 || dx * dx + dy * dy < bd) {
				bd = dx * dx + dy * dy;
				best = seat;
			}
		}
		if(best >= 0
		   && (z->special != TD_SPECIAL_BOOMER
		       || bd <= TD_BOOMER_CHASE * TD_BOOMER_CHASE))
			++votes[best];
	}
	{
		int top = 0;
		for(seat = 0; seat < TD_COOP_MAX; ++seat)
			if(votes[seat] > top) {
				top = votes[seat];
				td_hunt_focus = seat;
			}
	}
}

/* The leap pattern a hunting leaper rides, defined below the boss's
   own smoke (its two takeoffs announce themselves by it); the steer
   asks for it once the press is set. */
static void td_leap_tick(td_zombie* z, const float* pos, const float* vel);

/* The person the stand names: the nearest living one, host or guest,
   their place in the world and their distance out flat. The band the
   caller asks of them, none stands further than it. */
static int td_spitter_nearest(const td_zombie* z, float* pos, float* od,
                              float max_d) {
	int found = 0;
	int seat;
	if(td_player.spawned && td_player.alive) {
		const float dx = td_player.body.pos.x - z->body.pos.x;
		const float dy = td_player.body.pos.y - z->body.pos.y;
		const float d = sqrtf(dx * dx + dy * dy);
		if(d <= max_d) {
			found = 1;
			pos[0] = td_player.body.pos.x;
			pos[1] = td_player.body.pos.y;
			pos[2] = td_player.body.pos.z;
			*od = d;
		}
	}
	for(seat = 1; seat < TD_COOP_MAX; ++seat) {
		float dx, dy, d;
		if(!td_seats[seat] || !td_seat_alive[seat]
		   || !td_seat_pos_known[seat])
			continue;
		dx = td_seat_pos[seat][0] - z->body.pos.x;
		dy = td_seat_pos[seat][1] - z->body.pos.y;
		d = sqrtf(dx * dx + dy * dy);
		if(d <= max_d && (!found || d < *od)) {
			found = 1;
			pos[0] = td_seat_pos[seat][0];
			pos[1] = td_seat_pos[seat][1];
			pos[2] = td_seat_pos[seat][2];
			*od = d;
		}
	}
	return found;
}

/* The healer never leads: with nobody to follow it takes its place
   behind the walker nearest it, inside the span a shadow keeps - or,
   alone on the field with nothing to shadow, it walks the field
   itself, a leader of nobody for as long as it stands alone. The
   pack it sheds finds a different head, so no walker ever walks
   behind a healer. */
static int td_follow_the_near(td_zombie* p) {
	td_zombie* shadow = NULL;
	float best = -1.0f;
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* q = &td_zombies[k];
		float dx, dy, d2;
		if(!q->used || !q->alive || q == p)
			continue;
		dx = q->body.pos.x - p->body.pos.x;
		dy = q->body.pos.y - p->body.pos.y;
		d2 = dx * dx + dy * dy;
		if(!shadow || d2 < best) {
			best = d2;
			shadow = q;
		}
	}
	if(!shadow || best > TD_HEAL_JOIN * TD_HEAL_JOIN)
		return 0;
	p->ahead_id = shadow->id;
	return 1;
}

/* The Breaker: the core is the road entire, and the line between is
   walked as straight as the map allows the aim - no field, no advice,
   no detour a cliff asks for, and falls are walked honestly off every
   edge on the way. What stands on the line comes down: all of it
   alike, the stair of one as much as the wall, carved at the face,
   the focus column and its two mates, a cut four high at the walker's
   own pace of stroke, onto rock only - the air is left untouched and
   the core holds against every cell, for the teeth answer the core
   standing on its own ground, as they do for any walker that arrives.
   The charge sprints while the march is long, and walks the line in
   close. */
static void td_breaker_tick(td_zombie* p, int cx, int cy, int fz) {
	const double now = td_world_time;
	const float dx = (float)td_core_x + 0.5f - p->body.pos.x;
	const float dy = (float)td_core_y + 0.5f - p->body.pos.y;
	const float d = sqrtf(dx * dx + dy * dy);
	int fx = 0, fy = 0;
	int foot = 0, head = 0, sky = 0, crown = 0;
	if(d > 1e-3F) {
		p->body.ori.x = dx / d;
		p->body.ori.y = dy / d;
		p->body.ori.z = 0.0F;
	}
	p->input.mf = 1;
	p->input.sprint = d > TD_BREAKER_CHARGE;
	if(p->body.airborne)
		return;
	/* the facing column, cast on the map at the foot, the head,
	   the crown and the sky over it: a face may hang as well as
	   stand, and a lip riding over a passage corners the walker
	   the same */
	{
		int sx = 0, sy = 0;
		if(fabsf(p->body.ori.x) >= fabsf(p->body.ori.y))
			sx = p->body.ori.x > 0.0F ? 1 : -1;
		else
			sy = p->body.ori.y > 0.0F ? 1 : -1;
		fx = cx + sx;
		fy = cy + sy;
		foot = td_horde_solid(fx, fy, fz - 1);
		head = td_horde_solid(fx, fy, fz);
		crown = td_horde_solid(fx, fy, fz - 2);
		sky = td_horde_solid(fx, fy, fz + 1);
	}
	if(!foot && !head && !crown)
		return;   /* the line is open: walk it */
	/* only when there is no licence to dig at all does the old
	   stair-hop mercy stand in its place */
	if(!td_horde_dig_enabled()) {
		if(!sky)
			p->input.jump = 1;   /* no licence to dig: the stair-hop */
		return;
	}
	if(now < p->spade_at + TD_BREAKER_STROKE)
		return;
	/* the stroke, standing at the face: the walker stops pressing
	   and works, mates onto rock only, never the core column, and
	   every voxel that comes off carries its own word to the wire */
	p->input.mf = 0;
	{
		const int lx = fx - cx != 0 ? 0 : 1;
		const int ly = fx - cx != 0 ? 1 : 0;
		int stroked = 0;
		/* THE CORE ABOVE THE FEET: the line this walker walks is
		   flat, and a core stood over its head has no flat road to
		   it - so when the core's ground stands more than a jump
		   over the feet and the face ahead is a run taller than the
		   jump, the stroke climbs instead of flattening: the flight
		   the dig walk's oath cuts into a wall goes in
		   entrance-first, over the crest of whatever it meets, and
		   the crest it tops out at is the road on, for the line is
		   aimed at the core and the core is up. A face the jump
		   could take keeps the flat road it always had. */
		const int core_above =
			fz + 1 - td_core_ground_z > TD_H_WALK_CLIMB;
		int climb = 0;
		if(core_above && foot) {
			int z0 = fz - 1;
			while(z0 > 0 && td_horde_solid(fx, fy, z0 - 1))
				--z0;
			climb = fz - z0 + 1;
		}
		if(climb > TD_H_WALK_CLIMB) {
			/* the flight: the same strips and the same lane the
			   dig walk's oath cuts, and the same guards - the core
			   holds every cell of its column */
			const int gx = fx - cx, gy = fy - cy;
			for(int i = 0; i < TD_BREAKER_FLIGHT_DEPTH; ++i) {
				const int sx = fx + gx * i;
				const int sy = fy + gy * i;
				for(int j = -1 - TD_BREAKER_LANE_MARGIN;
				    j <= 1 + TD_BREAKER_LANE_MARGIN; ++j) {
					const int bx = sx + lx * j;
					const int by = sy + ly * j;
					for(int k = 0; k < TD_H_STAND_HEAD + 2; ++k) {
						const int bz = fz - i - k;
						if(bz < 0 || !td_horde_solid(bx, by, bz))
							continue;
						if(td_core_column_cell(bx, by, bz)
						   || td_core_zone_cell(bx, by, bz))
							continue;
						td_spade_cell(p, bx, by, bz);
						stroked = 1;
					}
				}
			}
		} else {
			/* the cut stands four high over the ground it walks,
			   three mates wide: its own way through, and what the
			   wave behind it makes of the breach is the business
			   of the wave */
			for(int i = -1; i <= 1; ++i) {
				const int bx = fx + lx * i;
				const int by = fy + ly * i;
				for(int z = fz - 3; z <= fz; ++z) {
					if(!td_horde_solid(bx, by, z))
						continue;
					if(td_core_column_cell(bx, by, z)
					   || td_core_zone_cell(bx, by, z))
						continue;
					td_spade_cell(p, bx, by, z);
					stroked = 1;
				}
			}
		}
		if(stroked) {
			p->spade_at = now;
			td_show_swing(p, TD_BREAKER_STROKE);
		}
	}
}

/* The facing column, cast on the map at the foot, the head and the sky
   over it - the one question any walk's own hop asks of the way ahead. */
static void td_face_ahead(td_zombie* p, int cx, int cy, int fz,
                          int* fx, int* fy, int* foot, int* head, int* sky) {
	int sx = 0, sy = 0;
	if(fabsf(p->body.ori.x) >= fabsf(p->body.ori.y))
		sx = p->body.ori.x > 0.0F ? 1 : -1;
	else
		sy = p->body.ori.y > 0.0F ? 1 : -1;
	*fx = cx + sx;
	*fy = cy + sy;
	*foot = td_horde_solid(*fx, *fy, fz - 1);
	*head = td_horde_solid(*fx, *fy, fz);
	*sky = td_horde_solid(*fx, *fy, fz + 1);
}

/* The hop the way ahead asks of any walker: a stair of one block or two
   under an open sky is taken the moment the face reads it, never held
   back for a stuck clock - the hunt never drew the spade and never used
   the stuck rescue, but the common answers hold, and the hop is one. */
static void td_hop_step(td_zombie* p, int cx, int cy, int fz) {
	int fx = 0, fy = 0;
	int foot = 0, head = 0, sky = 0;
	td_face_ahead(p, cx, cy, fz, &fx, &fy, &foot, &head, &sky);
	if(!foot && !head)
		return;
	if(!sky)
		p->input.jump = 1;
}

/* The hunt of the spitter and the leaper (and the boomer its chase
   handed the same press): the person the horde names is the
   destination, and the walk to them is the same walk the horde walks
   to the core - a field of this hunt, flooded from the person it names
   and refreshed while they hold it - so the way past a wall is the way
   of the field, around and over and never through, as it never was for
   the pack. The field steers first; the straight press at the person is
   what a walker falls back to where the field has no data. The leaper
   presses the whole way, to melee range; a boomer handed the chase
   presses the same, for its burst needs the contact; the spitter holds
   its own ground inside the reach of the spit and lets the acid close.
   A stair either way is hopped where the face reads it. */
static void td_hunt_tick(td_zombie* p, int cx, int cy, int fz) {
	float pos[3];
	int hx = cx, hy = cy;
	int stepped;
	float band_stand, breath;
	if(!td_person_pos(td_hunt_focus, pos))
		return; /* nobody: the hunt stands */
	{
		const float pdx = pos[0] - p->body.pos.x;
		const float pdy = pos[1] - p->body.pos.y;
		const float pd = sqrtf(pdx * pdx + pdy * pdy);
		stepped = td_horde_hunt_step(cx, cy, &hx, &hy);
		if(stepped) {
			const float ax = (float)hx + 0.5F - p->body.pos.x;
			const float ay = (float)hy + 0.5F - p->body.pos.y;
			const float al = sqrtf(ax * ax + ay * ay);
			if(al > 1e-3F) {
				p->body.ori.x = ax / al;
				p->body.ori.y = ay / al;
				p->body.ori.z = 0.0F;
			}
		} else if(pd > 1e-3F) {
			p->body.ori.x = pdx / pd;
			p->body.ori.y = pdy / pd;
			p->body.ori.z = 0.0F;
		}
		/* the stand, kept inside the band the tuning draws: no nearer
		   than the band's own edge lets stand, and a breath the walls
		   shut out hands the walker back to the road */
		band_stand = 1.0F;
		if(TD_SPIT_HOLD < (float)TD_SPIT_RANGE)
			band_stand = TD_SPIT_HOLD;
		else
			band_stand = (float)TD_SPIT_RANGE;
		if(band_stand < 1.0F)
			band_stand = 1.0F;
		breath = p->special != TD_SPECIAL_SPITTER ||
		         p->spit_off <= TD_SPIT_OFF_SHUT;
		if(p->special == TD_SPECIAL_SPITTER && breath && pd > 1e-3F &&
		   pd < band_stand) {
			/* the person walked the band in, the line holds, and the
			   stand keeps the distance it was made to keep */
			p->body.ori.x = -pdx / pd;
			p->body.ori.y = -pdy / pd;
			p->body.ori.z = 0.0F;
			p->input.mf = 1;
			p->input.sprint = 0;
		} else {
			p->input.mf = p->special == TD_SPECIAL_LEAPER ||
			              p->special == TD_SPECIAL_BOOMER ||
			              pd > band_stand || !breath;
			p->input.sprint = pd > TD_HUNT_SPRINT;
		}
	}
	if(!p->body.airborne)
		td_hop_step(p, cx, cy, fz);
}

/* One walker's mind for one tick, the source's own steer with the
   brute minds left for their own stone: the prints of the heels, the
   pack's single file, the strayed read, the unstick's clocks, the
   fling, the mercy of the road. */
static void td_steer_zombie(td_zombie* p) {
	static const double kZombieSettle = 2.0;
	static const float kPackCatch = 0.8F;
	static const float kPrintAside = 0.5F;
	static const float kHeelSight = 3.0F;
	static const double kStuckHeadDisband = 6.0;
	static const double kStuckTeleport = 15.0;
	static const double kPounceWindup = 1.0;
	static const double kPounceAgain = 1.2;
	static const float kDeadPounce = -0.45F;
	static const float kStuckRadius = 6.0F;
	static const int kZombieYoyoWindows = 6;
	static const int kDigWatchGain = 3;

	const double now = td_world_time;
	int cx, cy, fz;
	float sepx = 0.0F, sepy = 0.0F;
	td_zombie* ahead = NULL;
	int hunts_mind = 0, person_live = 0, hunt_blind = 0, hunt_handled = 0;

	td_physics_input_clear(&p->input);
	cx = (int)floorf(p->body.pos.x);
	cy = (int)floorf(p->body.pos.y);
	fz = (int)floorf(p->body.pos.z + 2.25F);

	/* the print of the heel: every half-pace of ground truly stood on
	   is set into the ring, in the order it was walked - nothing is
	   printed in the air */
	if(!p->body.airborne) {
		const float prx = p->body.pos.x - p->heel_ref_x;
		const float pry = p->body.pos.y - p->heel_ref_y;
		if(prx * prx + pry * pry >= 0.25F) {
			p->heel_x[p->heel_head] = p->body.pos.x;
			p->heel_y[p->heel_head] = p->body.pos.y;
			p->heel_seq[p->heel_head] = td_heel_stamp();
			p->heel_ref_x = p->body.pos.x;
			p->heel_ref_y = p->body.pos.y;
			p->heel_head = (p->heel_head + 1) % TD_HEEL_N;
		}
	}

	/* the crowd: a soft push off any of its own inside one block of
	   reach, the weight fading with the room between them - a fresh
	   one spared its first seconds, the pack's own head never a
	   source of the push, for the head is the very door the line
	   pours through */
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		const td_zombie* q = &td_zombies[k];
		float dx, dy, d2;
		if(q == p || !q->used || !q->alive)
			continue;
		if(q->ahead_id < 0)
			continue; /* the head is the door */
		if(now - q->born_at < kZombieSettle)
			continue;
		dx = p->body.pos.x - q->body.pos.x;
		dy = p->body.pos.y - q->body.pos.y;
		d2 = dx * dx + dy * dy;
		if(d2 < 1e-6F) {
			/* stood in the same skin: part by number */
			sepx += (p->id & 1) ? 0.5F : -0.5F;
			sepy += (p->id & 2) ? 0.5F : -0.5F;
			continue;
		}
		if(d2 >= 1.0F)
			continue;
		{
			const float d = sqrtf(d2);
			const float w = 1.0F - d;
			sepx += dx / d * w;
			sepy += dy / d * w;
		}
	}

	if(td_zombie_at_core(cx, cy, fz)) {
		/* it bites, it does not walk - but it still shuffles its
		   neighbours out of its skin */
		const float sl = sqrtf(sepx * sepx + sepy * sepy);
		if(sl > 0.15F) {
			p->body.ori.x = sepx / sl;
			p->body.ori.y = sepy / sl;
			p->body.ori.z = 0.0F;
			p->input.mf = 1;
		}
		return;
	}

	/* The hunt owns its hunter: a spitter, or a leaper drawn a hunter
	   at its door, never walks the pack's road - it hands its line over
	   and presses the person the horde's vote named, the field of the
	   hunt steering first and the straight line the fallback it falls
	   to. The leap pattern rides on top of the press. The hunt owns its
	   hunter only while the field of it reads at the feet: flooded from
	   the person, over ground the legs themselves can walk, it holds no
	   data about a perch, a tower, a town the person climbed or sealed
	   beyond the reach of the walk. And silence is not a standstill the
	   hunt answers: a hunt gone silent hands its hunter to the road the
	   whole pack walks - to the core, with the clocks, the spade and
	   the stuck rescue that road has always kept - and takes the hunter
	   back the moment the field reads again. A spitter keeps its stand
	   even so while its line flies, and a leaper mid pattern keeps its
	   two flights: the pattern owns its own air. */
	{
		hunts_mind =
			p->special == TD_SPECIAL_SPITTER ||
			(p->special == TD_SPECIAL_LEAPER && p->hunts);
		person_live =
			td_hunt_focus >= 0 && td_person_alive(td_hunt_focus);
		hunt_blind = hunts_mind &&
			(!person_live ||
			 (p->leap_stage == 0 &&
			  td_horde_hunt_reach(cx, cy) < 0 &&
			  (p->special == TD_SPECIAL_LEAPER ||
			   p->spit_off > TD_SPIT_OFF_SHUT)));
		if(hunts_mind && !hunt_blind) {
			float hpos[3];
			td_hand_pack_over(p);
			td_hunt_tick(p, cx, cy, fz);
			if(p->special == TD_SPECIAL_LEAPER &&
			   td_person_pos(td_hunt_focus, hpos)) {
				float hvel[3];
				td_person_vel(td_hunt_focus, hvel);
				td_leap_tick(p, hpos, hvel);
			}
			hunt_handled = 1;
		} else if(hunts_mind) {
			/* the road walks a hunter the hunt stands down or
			   cannot read, and takes it back the moment the
			   field reads again */
			td_hand_pack_over(p);
		}
	}

	/* The Boomer's short chase: inside the reach the tuning draws, the
	   person's own ground is its road - the burst needs the contact,
	   and neither the pack's prints nor the road to the core hold it
	   out of the wick's way. Outside that reach it walks the pack's
	   road like any walker of the ramp. The press the hunt lends steers
	   it the same way: the field first, the straight line the
	   fallback. */
	if(p->special == TD_SPECIAL_BOOMER && td_hunt_focus >= 0
	   && td_person_alive(td_hunt_focus)) {
		float pos[3];
		if(td_person_pos(td_hunt_focus, pos)) {
			const float dx = pos[0] - p->body.pos.x;
			const float dy = pos[1] - p->body.pos.y;
			if(dx * dx + dy * dy
			   <= TD_BOOMER_CHASE * TD_BOOMER_CHASE) {
				td_hand_pack_over(p);
				td_hunt_tick(p, cx, cy, fz);
				hunt_handled = 1;
			}
		}
	}

	/* The breaker's siege is the last stretch only: out past
	   TD_BREAKER_DIG_RANGE blocks of the core it walks the road the
	   whole horde walks, and its straight line begins at the edge of
	   that band - a tunnel is a tool of the siege, and the siege
	   begins where the core stands within its reach. */
	if(p->special == TD_SPECIAL_BREAKER) {
		const float cdx = (float)td_core_x + 0.5f - p->body.pos.x;
		const float cdy = (float)td_core_y + 0.5f - p->body.pos.y;
		if(cdx * cdx + cdy * cdy
		   <= TD_BREAKER_DIG_RANGE * TD_BREAKER_DIG_RANGE) {
			td_hand_pack_over(p);
			td_breaker_tick(p, cx, cy, fz);
			return;
		}
	}

	/* The healer never leads here either: a shadow found, the pack it
	   gathered is shed and the follower branch holds it at a heel from
	   the next tick on; alone it walks the field itself below. */
	if(p->special == TD_SPECIAL_HEALER && td_follow_the_near(p)) {
		td_hand_pack_over(p);
	}

	/* the breaker and the hunt's own minds owe the pack's prints
	   nothing: in or out of their bands, the field leads them, never
	   a leader's heels - and a boomer handed the chase the same */
	ahead = (p->special == TD_SPECIAL_BREAKER ||
	         p->special == TD_SPECIAL_SPITTER ||
	         (p->special == TD_SPECIAL_LEAPER && p->hunts) ||
	         (p->special == TD_SPECIAL_BOOMER && hunt_handled))
	        ? NULL
	        : (p->ahead_id >= 0 ? td_zombie_by_id(p->ahead_id) : NULL);
	if(ahead && !ahead->alive)
		ahead = NULL;

	/* the grunt walk: a hunter the hunt handled walks its own press,
	   never the road to the core - the stuck rescue follows the walk
	   to the core, and the hunt never does */
	if(!hunt_handled) {
	if(ahead) {
		/* the heel held in the footsteps of the one ahead */
		const float adx = ahead->body.pos.x - p->body.pos.x;
		const float ady = ahead->body.pos.y - p->body.pos.y;
		const float l = sqrtf(adx * adx + ady * ady);
		const float leash = now - p->born_at < kZombieSettle ? 1.0F : 1.6F;
		const int print = td_ahead_print(ahead, p->body.pos.x, p->body.pos.y);
		const int head_disbanded =
			ahead->stuck_at >= 0.0 && now - ahead->stuck_at >= kStuckHeadDisband &&
			now - ahead->spade_at >= kStuckHeadDisband;
		int strayed = (print < 0 && l > leash) || head_disbanded;

		if(print >= 0 && !strayed) {
			const float dx = ahead->heel_x[print] - p->body.pos.x;
			const float dy = ahead->heel_y[print] - p->body.pos.y;
			const float dl = sqrtf(dx * dx + dy * dy);
			if(dl > 1e-3F &&
			   (l <= 1e-3F || (dx * adx + dy * ady) / (dl * l) >= kPrintAside)) {
				p->body.ori.x = dx / dl;
				p->body.ori.y = dy / dl;
				p->body.ori.z = 0.0F;
				p->input.mf = 1;
				/* the caught line climbs the treads of its own
				   trail as well */
				{
					int gx = cx, gy = cy, gz = fz;
					if(!p->body.airborne &&
					   td_horde_next_step_foot(cx, cy, fz, &gx, &gy, &gz)) {
						const float ex = (float)gx + 0.5F - p->body.pos.x;
						const float ey = (float)gy + 0.5F - p->body.pos.y;
						const float el = sqrtf(ex * ex + ey * ey);
						if(el > 1e-3F && (ex * dx + ey * dy) / (el * dl) >= kPrintAside)
							td_vault_crossing(p, fz, gz, el);
					}
				}
				p->input.sprint = l > kPackCatch &&
				                  fabsf(ahead->body.pos.z - p->body.pos.z) < 0.5F;
			} else {
				strayed = 1;
			}
		}
		if(strayed) {
			int tx = cx, ty = cy, tz = fz;
			const int from_footing = !p->body.airborne &&
			                         td_horde_next_step_foot(cx, cy, fz, &tx, &ty, &tz);
			const int led = from_footing || td_horde_next_step(cx, cy, &tx, &ty);
			if(led) {
				const float tdx = (float)tx + 0.5F - p->body.pos.x;
				const float tdy = (float)ty + 0.5F - p->body.pos.y;
				const float tdl = sqrtf(tdx * tdx + tdy * tdy);
				if(tdl > 1e-3F) {
					p->body.ori.x = tdx / tdl;
					p->body.ori.y = tdy / tdl;
					p->body.ori.z = 0.0F;
					p->input.mf = 1;
					p->input.sprint = l > kPackCatch &&
					                  fabsf(ahead->body.pos.z - p->body.pos.z) < 0.5F;
				}
				if(from_footing)
					td_vault_crossing(p, fz, tz, tdl);
			} else if(td_dig_lead(p, 0)) {
				/* the field had nothing and the spade's walk had a
				   way: the heel waits at the wall */
			} else if(print >= 0) {
				const float dx = ahead->heel_x[print] - p->body.pos.x;
				const float dy = ahead->heel_y[print] - p->body.pos.y;
				const float dl = sqrtf(dx * dx + dy * dy);
				if(dl > 1e-3F) {
					p->body.ori.x = dx / dl;
					p->body.ori.y = dy / dl;
					p->body.ori.z = 0.0F;
					p->input.mf = 1;
					p->input.sprint = l > kPackCatch &&
					                  fabsf(ahead->body.pos.z - p->body.pos.z) < 0.5F;
				}
			} else if(l > leash) {
				p->body.ori.x = adx / l;
				p->body.ori.y = ady / l;
				p->body.ori.z = 0.0F;
				p->input.mf = 1;
				p->input.sprint = l > kPackCatch &&
				                  fabsf(ahead->body.pos.z - p->body.pos.z) < 0.5F;
			} else {
				p->body.ori = ahead->body.ori;
			}
		} else if(print < 0) {
			p->body.ori = ahead->body.ori;
		}
	} else {
		/* alone on the field with nothing to shadow, the healer sheds
		   the pack it gathered all the same: no walker ever walks
		   behind a healer */
		if(p->special == TD_SPECIAL_HEALER)
			td_hand_pack_over(p);
		/* nobody to follow: it is the pack's leader, and the field
		   leads it - around the cliffs, when it can */
		int tx = cx, ty = cy, tz = fz;
		const int from_footing = !p->body.airborne &&
		                         td_horde_next_step_foot(cx, cy, fz, &tx, &ty, &tz);
		const int led = from_footing || td_horde_next_step(cx, cy, &tx, &ty);
		const int on_legs = !p->body.airborne && td_horde_distance_at(cx, cy, fz) >= 0;
		const int digs = td_dig_lead(p, on_legs);
		if(led && !digs) {
			/* the cell handed back is a square the legs are steered
			   into, so it is its CENTRE they make for */
			const float dx = (float)tx + 0.5F - p->body.pos.x;
			const float dy = (float)ty + 0.5F - p->body.pos.y;
			const float l = sqrtf(dx * dx + dy * dy);
			if(l > 1e-3F) {
				p->body.ori.x = dx / l;
				p->body.ori.y = dy / l;
				p->body.ori.z = 0.0F;
				p->input.mf = 1;
			}
			if(from_footing)
				td_vault_crossing(p, fz, tz, l);
		}
	}
	}

	/* the shuffle apart, folded into the facing: a walker veers a
	   step out of a knot, a standstill in reach of its own becomes
	   the shuffle outright - never for a stuck walker, never for the
	   pack's head, never for a fresh one */
	{
		const float sl = sqrtf(sepx * sepx + sepy * sepy);
		if(p->ahead_id >= 0 && now - p->born_at >= kZombieSettle &&
		   sl > 0.15F && p->stuck_at < 0.0) {
			const float ox = p->body.ori.x + sepx * 0.7F;
			const float oy = p->body.ori.y + sepy * 0.7F;
			const float ol = sqrtf(ox * ox + oy * oy);
			if(ol > 1e-3F) {
				p->body.ori.x = ox / ol;
				p->body.ori.y = oy / ol;
				p->body.ori.z = 0.0F;
				p->input.mf = 1;
			}
		}
	}

	/* the unstick. Progress is measured flat, window by window; the
	   pin is a place, not a pace; and the leader is scored by the
	   field itself, the yo-yo's own windows counted */
	if(now - p->walk_ref_at >= 0.5 && now - p->spade_at >= td_horde_dig_seconds()) {
		const float moved = fabsf(p->body.pos.x - p->walk_ref.x) +
		                    fabsf(p->body.pos.y - p->walk_ref.y);
		p->walk_ref = p->body.pos;
		p->walk_ref_at = now;
		if(p->stuck_at >= 0.0) {
			const float sdx = fabsf(p->body.pos.x - p->stuck_ref.x) +
			                  fabsf(p->body.pos.y - p->stuck_ref.y);
			if(sdx > kStuckRadius)
				p->stuck_at = -1.0;
		}
		{
			const int fd = p->body.airborne ? -1 : td_horde_distance_at(cx, cy, fz);
			int score = fd >= 0 ? fd : td_horde_dig_distance_at(cx, cy, fz);
			/* a hunter's standstill is by design only while the design
			   itself stands: the hold of a spitter with a line in
			   flight inside its band, and the coil and the flights of
			   a leaper mid pattern. Every other step a hunter takes
			   is walking ground, owed the clocks of any walker - and
			   scored on the hunt while the hunt reads, on the road
			   while the hunter walks it blind */
			int hunts_on_own = 0;
			if(hunts_mind && person_live) {
				if(p->special == TD_SPECIAL_LEAPER) {
					hunts_on_own = p->leap_stage != 0;
				} else {
					float hpos[3];
					if(td_person_pos(td_hunt_focus, hpos)) {
						const float hdx = hpos[0] - p->body.pos.x;
						const float hdy = hpos[1] - p->body.pos.y;
						const float hdd = sqrtf(hdx * hdx + hdy * hdy);
						float band = TD_SPIT_HOLD < (float)TD_SPIT_RANGE
						             ? TD_SPIT_HOLD : (float)TD_SPIT_RANGE;
						if(band < 1.0F)
							band = 1.0F;
						hunts_on_own = p->spit_off <= TD_SPIT_OFF_SHUT &&
						              hdd <= band + 0.5F;
					}
				}
			}
			if(hunts_on_own)
				p->stuck_at = -1.0;
			if(hunts_mind && !hunts_on_own && !hunt_blind) {
				const int hunt_own = td_horde_hunt_reach(cx, cy);
				if(hunt_own >= 0)
					score = hunt_own;
			}
			/* the dig watch, leader only: the milestone a reading
			   kDigWatchGain lower, and that alone winds it */
			if(p->ahead_id < 0 && score >= 0) {
				if(p->dig_watch_at < 0.0 || score <= p->dig_watch_dist - kDigWatchGain) {
					p->dig_watch_at = now;
					p->dig_watch_dist = score;
				}
			} else if(p->ahead_id < 0 && score < 0 && p->dig_watch_at >= 0.0) {
				p->dig_watch_at = -1.0; /* nowhere either walk reads */
			}
			/* the detour clock, leader only: the two walks weighed
			   at the feet, window by window */
			if(p->ahead_id < 0 && fd >= 0) {
				const int dd = td_horde_dig_distance_at(cx, cy, fz);
				if(dd >= 0 && fd >= dd + 50) {
					if(p->detour_at < 0.0)
						p->detour_at = now;
				} else {
					p->detour_at = -1.0;
				}
			} else if(p->detour_at >= 0.0) {
				p->detour_at = -1.0;
			}
			if(p->ahead_id >= 0 || p->body.airborne) {
				p->foot_dist = -1; /* off the walk or a step in line */
				p->stall_windows = 0;
			} else if(score < 0) {
				p->foot_dist = -1; /* pacing: nowhere either walk counts */
				++p->stall_windows;
			} else if(p->foot_dist < 0 || score < p->foot_dist) {
				p->foot_dist = score; /* a lower floor reached: it walks */
				p->stall_windows = 0;
			} else {
				++p->stall_windows; /* moving, maybe - nearer, never */
			}
		}
		if(moved < 0.35F || p->stall_windows >= kZombieYoyoWindows) {
			/* a heel held is a place kept, not a standstill: within
			   the sight of the one ahead on LEVEL ground the window
			   is shelved - a heel one step down the stair holds no
			   place at all */
			if(ahead) {
				const float sdx = ahead->body.pos.x - p->body.pos.x;
				const float sdy = ahead->body.pos.y - p->body.pos.y;
				if(sdx * sdx + sdy * sdy < kHeelSight * kHeelSight &&
				   fabsf(ahead->body.pos.z - p->body.pos.z) < 1.0F) {
					p->stuck_at = -1.0;
					return;
				}
			}
			if(p->stuck_at < 0.0) {
				p->stuck_at = now;
				p->stuck_ref = p->body.pos; /* the pin itself */
			}
			/* the fling: thrown clear of what it faces, high
			   enough to land standing on it; the fling is the
			   whole jump of its tick */
			{
				int flung = 0;
				if(now - p->stuck_at >= kPounceWindup &&
				   now - p->pounce_at >= kPounceAgain && !p->body.airborne) {
					p->body.vel.z = kDeadPounce;
					p->body.vel.x += p->body.ori.x * 0.15F;
					p->body.vel.y += p->body.ori.y * 0.15F;
					p->pounce_at = now;
					flung = 1;
				}
				if(!flung)
					p->input.jump = 1;
			}
		}
		/* a heel the windows have caught as long as the mercy waits
		   on a head hands its line over */
		if(p->ahead_id >= 0 && p->stuck_at >= 0.0 &&
		   now - p->stuck_at >= kStuckTeleport) {
			td_zombie* gone_ahead = td_zombie_by_id(p->ahead_id);
			if(!gone_ahead || !gone_ahead->alive ||
			   now - gone_ahead->spade_at >= kStuckTeleport) {
				td_hand_pack_over(p);
				p->stuck_at = now;
				p->stuck_ref = p->body.pos;
			}
		}
		/* the last resort: the pinned line rides its road down */
		if(p->ahead_id < 0 && p->stuck_at >= 0.0 &&
		   now - p->stuck_at >= kStuckTeleport &&
		   now - p->spade_at >= kStuckTeleport)
			td_teleport_pinned(p);
	}
}

/* ------------------------------------------------------------------ */
/* the defenders' own shots: the client's own eye is the ray           */
/* ------------------------------------------------------------------ */

/* The shooter's own word, the reference's own truth: the hurt lands
   where the shooter's screen says it lands, on the model the client
   itself draws, and the wire carries the walker and the band. The
   band's number reads the table the rung wears, the store's paid band
   rides on the round, the swing reads the reach of the row the rung
   carries, and the magazine stays the client's own count - the honest
   hand spends before it speaks. */
static void td_hit_word(int seat, const unsigned char* data, size_t len) {
	td_zombie* z;
	int tool, value, dmg, kill_type;
	if(len < 1 + 1 + 1)
		return;
	/* a fellow on the bench, or one that has fallen, hits nothing */
	if(seat && !td_seat_alive[seat])
		return;
	value = data[2];
	if(value > HITTYPE_SPADE)
		return;
	z = td_zombie_by_id(data[1]);
	if(!z || !z->alive)
		return;
	tool = seat ? td_seat_tool[seat] : td_player.tool;
	if(value == HITTYPE_SPADE) {
		/* the swing: the reach the rung's own row carries and
		   the hurt the same row pays, the word refused a hand
		   that holds neither the spade nor the gun */
		const td_spade_spec* spade;
		float reach, dx, dy, dz;
		if(tool != TD_TOOL_SPADE && tool != TD_TOOL_WEAPON)
			return;
		spade = seat
		    ? &td_spades[td_store_tier(td_seat_store_level[seat], 3)]
		    : &td_spades[td_spade_tier()];
		reach = 3.0F * spade->range;
		dx = z->body.pos.x
		    - (seat ? td_seat_pos[seat][0] : td_player.body.pos.x);
		dy = z->body.pos.y
		    - (seat ? td_seat_pos[seat][1] : td_player.body.pos.y);
		dz = z->body.pos.z
		    - (seat ? td_seat_pos[seat][2] : td_player.body.pos.z);
		if(dx * dx + dy * dy + dz * dz > reach * reach)
			return;
		dmg = spade->melee_damage;
		kill_type = TD_KILL_MELEE;
	} else {
		/* the round: the band the client's ray read - the head
		   above the shoulders, the arms the outer lateral edge,
		   the legs below the hip's sway, the torso the rest */
		const td_gun_spec* gun;
		if(tool != TD_TOOL_WEAPON)
			return;
		gun = seat
		    ? &td_guns[td_seat_weapon[seat] % 3]
		              [td_seat_gun_tier(seat)]
		    : &td_guns[td_player.weapon % 3][td_gun_tier()];
		dmg = gun->damage[value]
		    + (seat ? td_seat_gun_damage_bonus[seat][td_seat_weapon[seat] % 3]
		            : td_gun_damage_bonus[td_player.weapon % 3]);
		kill_type = value == HITTYPE_HEAD ? TD_KILL_HEADSHOT
		                                 : TD_KILL_WEAPON;
	}
	/* the hand that spoke the word is the hand the fall belongs to */
	td_hurt_zombie(z, td_zombie_hp(z) - dmg, kill_type, seat);
}

/* The store's own word, the rise's own hand, and the reload's own
   answer: a new gun arrives with its magazine, the ammo card tops
   the reserve, a finished reload is paid its reserve back in full.
   The trigger itself spends no restock - the magazine the client
   counts is its own to spend and to reload. */
static void td_restock_player(void) {
	unsigned char buf[4];
	unsigned char restock[2];
	const td_gun_spec* gun =
		&td_guns[td_player.weapon % 3][td_gun_tier()];
	buf[0] = PACKET_WEAPONRELOAD_ID;
	buf[1] = 0;
	buf[2] = (unsigned char)gun->clip;
	buf[3] = (unsigned char)(gun->stock > 255 ? 255 : gun->stock);
	td_send_raw_unreliable(buf, sizeof(buf));
	/* The reference's own refill word beside the magazine's: the
	   hand's own count of grenades and blocks, and its health, is
	   the client's own to hold - the wire's word resets them
	   whole, the switch's own sound the sign of it. The magazine
	   alone was never enough: a hand that never hears the word
	   keeps its empty pouch however full the server's own count */
	restock[0] = PACKET_RESTOCK_ID;
	restock[1] = 0;
	td_send_raw(restock, sizeof(restock));
}

/* A guest's own refill: the same two words the host's hand gets, said
   to that seat alone. The guest's magazine is its own count, and the
   word resets its pouch and its blocks whole. */
static void td_restock_seat(int seat) {
	unsigned char buf[4];
	unsigned char restock[2];
	const td_gun_spec* gun;
	if(seat <= 0 || seat >= TD_COOP_MAX || !td_seats[seat])
		return;
	gun = &td_guns[td_seat_weapon[seat] % 3][td_seat_gun_tier(seat)];
	buf[0] = PACKET_WEAPONRELOAD_ID;
	buf[1] = (unsigned char)seat;
	buf[2] = (unsigned char)gun->clip;
	buf[3] = (unsigned char)(gun->stock > 255 ? 255 : gun->stock);
	td_send_seat(seat, buf, sizeof(buf));
	restock[0] = PACKET_RESTOCK_ID;
	restock[1] = (unsigned char)seat;
	td_send_seat(seat, restock, sizeof(restock));
}

/* A guest's own health, told to that seat alone: the same word the
   host's hand gets, with the ceiling the tough skin cards raised for
   that guest standing over it. */
static void td_set_seat_hp(int seat, int value) {
	unsigned char buf[1 + 1 + 1 + 12];
	if(seat <= 0 || seat >= TD_COOP_MAX)
		return;
	if(value < 0)
		value = 0;
	if(value > 100 + td_seat_max_hp_bonus[seat])
		value = 100 + td_seat_max_hp_bonus[seat];
	if(value > 255)
		value = 255;
	td_seat_hp[seat] = value;
	buf[0] = PACKET_SETHP_ID;
	buf[1] = (unsigned char)td_seat_hp[seat];
	buf[2] = 0;
	td_put_vec3(buf + 3, td_seat_pos[seat][0], td_seat_pos[seat][1],
	            td_seat_pos[seat][2]);
	td_send_seat(seat, buf, sizeof(buf));
}

/* ------------------------------------------------------------------ */
/* the store: the word that buys, the purse it charges                   */
/* ------------------------------------------------------------------ */

/* The sku the word carries, matched whole and in its own case (the
   word is lowered before it arrives here). */
static int td_store_find(const char* sku, size_t len) {
	for(int k = 0; k < TD_STORE_ITEMS; ++k)
		if(strlen(td_store_catalog[k].sku) == len
		   && memcmp(td_store_catalog[k].sku, sku, len) == 0)
			return k;
	return -1;
}

/* The core's own mender: a person standing at its ground holds a hand
   on it, and the hand gives the whole of what a restock holds -
   health, grenades, blocks and the gun's reserve, the same word the
   store's own restock uses, the moment they stand there wanting it.
   The rocket's own pouch is the wider one, the way the range reads
   it; the seats stand apart, their hand the host's and not the
   core's; a reload in flight carries on with what it had, and the
   range's own gap keeps the word from landing twice in a breath. */
static void td_core_mend_tick(void) {
	const int rpg = td_store_find("rpg", 3);
	const int allowance = rpg >= 0 && td_store_level[rpg] >= 1 ? 5 : 3;
	int cx, cy, fz;
	if(!td_horde_running() || !td_player.spawned || !td_player.alive)
		return;
	if(td_reload_reply_at >= 0.0)
		return; /* the magazine fills with what the reload had */
	cx = (int)floorf(td_player.body.pos.x);
	cy = (int)floorf(td_player.body.pos.y);
	fz = (int)floorf(td_player.body.pos.z + 2.25f);
	if(!td_horde_near_core(cx, cy, 3) || fz <= td_core_ground_z - 3 ||
	   fz > td_core_ground_z + 1)
		return;
	if(td_player.hp >= 100 + td_max_hp_bonus &&
	   td_player_grenades >= allowance && td_player_blocks >= 50)
		return; /* the whole of it held: the mend wants for nothing */
	if(td_world_time - td_core_mend_last < TD_CORE_MEND_GAP)
		return;
	td_core_mend_last = td_world_time;
	if(td_player_grenades < allowance)
		td_player_grenades = allowance;
	td_player_blocks = 50;
	td_restock_player();
	/* after the refill's own word, so a health the cards raised
	   stands over the word's plain hundred; and a fall's own
	   silence, not the gun's bell - a mend is no hurt, and the
	   wire's hurt word rang on every breath at a full chest */
	td_set_player_hp(100 + td_max_hp_bonus, TD_KILL_FALL,
	                 0.0F, 0.0F, 0.0F);
}

/* The core's own cards: the core stands for the whole table, so these
   two cards are the same card for the host's hand and a guest's. True
   when the card was carried out, false when it cannot stand, -1 when
   the card is not a core's card at all. */
static int td_store_apply_core(const td_store_item* item) {
	switch(item->effect) {
		case TD_STORE_CORE_REPAIR: {
			int max, hp, heal;
			if(!td_horde_running() || td_horde_phase() == TD_HORDE_DEFEAT)
				return 0;
			max = td_horde_core_max_hp();
			hp = td_horde_core_hp();
			if(hp >= max)
				return 0;
			heal = (int)item->arg;
			if(heal > max - hp)
				heal = max - hp;
			td_horde_on_core_damaged(-heal);
			return 1;
		}
		case TD_STORE_CORE_MAX_HP:
			if(!td_horde_running())
				return 0;
			td_horde_add_core_max_hp((int)item->arg);
			return 1;
		default:
			return -1;
	}
}

/* The effect carried out. False when it cannot stand - a core at full
   health asks for no patch, a hand full of grenades for no tenth - and
   the caller refuses the buy without a word of it. */
static int td_store_apply(int index) {
	const td_store_item* item = &td_store_catalog[index];
	switch(item->effect) {
		case TD_STORE_WEAPON:
			if(item->arg > 2)
				return 0;
			/* the gun goes straight to the hands that bought it */
			td_player.weapon = (unsigned char)item->arg;
			td_restock_player();
			return 1;
		case TD_STORE_GUN_DAMAGE:
			if(item->arg > 2)
				return 0;
			++td_gun_damage_bonus[item->arg];
			return 1;
		case TD_STORE_AMMO:
			td_restock_player();
			return 1;
		case TD_STORE_GRENADES:
			if(td_player_grenades >= 8)
				return 0;
			++td_player_grenades;
			return 1;
		case TD_STORE_HEALTH:
			if(!td_player.alive || !td_player.spawned)
				return 0;
			if(td_player.hp >= 100 + td_max_hp_bonus)
				return 0;
			td_set_player_hp(100 + td_max_hp_bonus, TD_KILL_FALL, 0.0F, 0.0F, 0.0F);
			return 1;
		case TD_STORE_BLOCKS:
			if(td_player_blocks >= 50)
				return 0;
			td_player_blocks += (int)item->arg;
			if(td_player_blocks > 50)
				td_player_blocks = 50;
			return 1;
		case TD_STORE_MAX_HP:
			td_max_hp_bonus += (int)item->arg;
			return 1;
		case TD_STORE_SPEED:
			/* the feet are the client's own to move; the card's rung
			   is the whole of the server's word here */
			return 1;
		case TD_STORE_CORE_REPAIR:
		case TD_STORE_CORE_MAX_HP:
			return td_store_apply_core(item) == 1;
		case TD_STORE_TURRET:
			/* the sentries are a stone still to come; the word is
			   answered, the purse pays nothing */
			td_send_chat("The sentries stand with a later stone.");
			return 0;
		case TD_STORE_WEAPON_SKIN:
			/* a dress is worn and fought with: the ownership is the
			   whole of the server's effect here, the client reads
			   the rung and dresses alone, and the numbers the rung
			   fights with are its own row's (the buy hands the held
			   gun its new magazine at once) */
			if(item->arg > 4)
				return 0;
			return 1;
		default:
			return 0;
	}
}

/* A guest's own hand: the cards that belong to a body are carried out
   on that guest's own body - its gun, its pouch, its blocks and its
   health - and the core's own cards stand for the whole table. The
   host's body is never touched by a guest's buy, and a guest's buy
   never touches another guest's body. */
static int td_store_apply_seat(int seat, int index) {
	const td_store_item* item = &td_store_catalog[index];
	if(seat <= 0 || seat >= TD_COOP_MAX)
		return 0;
	switch(item->effect) {
		case TD_STORE_WEAPON:
			if(item->arg > 2)
				return 0;
			/* the gun goes straight to the hands that bought it */
			td_seat_weapon[seat] = (unsigned char)item->arg;
			td_restock_seat(seat);
			return 1;
		case TD_STORE_GUN_DAMAGE:
			if(item->arg > 2)
				return 0;
			/* the guest's own rounds: the bonus is the guest's own,
			   the host's hands never feel it */
			++td_seat_gun_damage_bonus[seat][item->arg];
			return 1;
		case TD_STORE_AMMO:
			td_restock_seat(seat);
			return 1;
		case TD_STORE_GRENADES:
			if(td_seat_grenades[seat] >= 8)
				return 0;
			++td_seat_grenades[seat];
			return 1;
		case TD_STORE_HEALTH:
			if(!td_seat_alive[seat])
				return 0;
			if(td_seat_hp[seat] >= 100 + td_seat_max_hp_bonus[seat])
				return 0;
			td_set_seat_hp(seat, 100 + td_seat_max_hp_bonus[seat]);
			return 1;
		case TD_STORE_BLOCKS:
			if(td_seat_blocks[seat] >= 50)
				return 0;
			td_seat_blocks[seat] += (int)item->arg;
			if(td_seat_blocks[seat] > 50)
				td_seat_blocks[seat] = 50;
			return 1;
		case TD_STORE_MAX_HP:
			td_seat_max_hp_bonus[seat] += (int)item->arg;
			return 1;
		case TD_STORE_SPEED:
			/* the feet are the client's own to move; the card's rung
			   is the whole of the server's word here */
			return 1;
		case TD_STORE_CORE_REPAIR:
		case TD_STORE_CORE_MAX_HP:
			/* the core stands for the whole table: a guest's patch
			   patches it for everyone */
			return td_store_apply_core(item) == 1;
		case TD_STORE_WEAPON_SKIN:
			/* a dress is worn and fought with: the ownership is the
			   whole of the server's effect here, the client reads
			   the rung and dresses alone */
			if(item->arg > 4)
				return 0;
			return 1;
		default:
			return 0;
	}
}

static void td_store_reply(int seat, const char* text) {
	if(seat)
		td_send_seat_chat(seat, text);
	else
		td_send_chat(text);
}

/* The words for what stands in the store: the three shelves, and what
   each of them carries. */
static void td_store_shelf_words(int seat) {
	static const char* names[3] = {"Weapons", "Perks", "Core"};
	char text[1024];
	size_t pos = 0;
	pos += (size_t)snprintf(text + pos, sizeof(text) - pos, "The store's shelves: ");
	for(int cat = 0; cat < 3; ++cat) {
		int first = 1;
		int wrote = snprintf(text + pos, sizeof(text) - pos, "%s%s (", cat ? ", " : "", names[cat]);
		if(wrote < 0) { text[pos] = 0; break; }
		pos += (size_t)wrote;
		if(pos >= sizeof(text)) { pos = sizeof(text) - 1; break; }
		for(int k = 0; k < TD_STORE_ITEMS && pos < sizeof(text) - 2; ++k) {
			if(td_store_catalog[k].category != cat)
				continue;
			wrote = snprintf(text + pos, sizeof(text) - pos, "%s%s", first ? "" : " ", td_store_catalog[k].sku);
			if(wrote < 0) break;
			pos += (size_t)wrote;
			if(pos >= sizeof(text)) { pos = sizeof(text) - 1; break; }
			first = 0;
		}
		if(pos < sizeof(text) - 1) {
			wrote = snprintf(text + pos, sizeof(text) - pos, ")");
			if(wrote > 0) pos += (size_t)wrote;
		}
	}
	snprintf(text + pos, sizeof(text) - pos, ". Say /buy <name> for one; a class wears the best dress owned.");
	td_store_reply(seat, text);
}

/* The word that buys: /buy <sku> charges the purse, and the answer is
   the purse's own. The server is the only place a Zedcred is counted,
   so a client's window is a view - what it asks for is asked here. */
static void td_store_command(const char* line, int seat) {
	const char* rest = line + 4;
	char sku[32];
	size_t n = 0;
	int index;
	const td_store_item* item;
	unsigned char* owned = seat ? td_seat_store_level[seat] : td_store_level;
	int* purse = seat ? &td_seat_zc[seat] : &td_zc;

	if(seat ? !td_seat_alive[seat]
	        : (!td_player.alive || !td_player.spawned)) {
		td_store_reply(seat, "Spawn in before you buy.");
		return;
	}
	while(*rest == ' ' || *rest == '\t')
		++rest;
	if(!rest[0] || strcmp(rest, "help") == 0) {
		td_store_shelf_words(seat);
		return;
	}
	while(rest[n] && rest[n] != ' ' && rest[n] != '\t' && n < sizeof(sku) - 1) {
		sku[n] = rest[n];
		++n;
	}
	sku[n] = '\0';
	index = td_store_find(sku, n);
	if(index < 0) {
		char text[96];
		snprintf(text, sizeof(text), "No such thing: /buy %s", sku);
		td_store_reply(seat, text);
		return;
	}
	item = &td_store_catalog[index];
	/* a sentry is not a card to buy but a word to say at a block: the
	   pillar's own price and verdict take over here, and a take that
	   fails costs nothing */
	if(item->effect == TD_STORE_TURRET) {
		if(seat) {
			/* the pillar still answers the host's hand alone */
			td_send_seat_chat(seat,
				"The sentries answer the host's hand only for now.");
			return;
		}
		td_turret_place(item->arg);
		return;
	}
	/* already bought to its cap? a consumable at the cap is a card
	   that may always be bought another of */
	if(item->max_level != TD_STORE_NONE && (int)owned[index] >= (int)item->max_level) {
		char text[96];
		snprintf(text, sizeof(text), "Already bought: %s", item->label);
		td_store_reply(seat, text);
		return;
	}
	if(item->prereq != TD_STORE_NONE && owned[item->prereq] < 1) {
		char text[96];
		snprintf(text, sizeof(text), "It needs %s first.", td_store_catalog[item->prereq].label);
		td_store_reply(seat, text);
		return;
	}
	if(*purse < item->price) {
		char text[96];
		snprintf(text, sizeof(text), "Not enough Zedcreds: %d asked, %d in hand.",
		         item->price, *purse);
		td_store_reply(seat, text);
		return;
	}
	/* the card is owned the moment the verdict speaks, so the effects
	   read the new rung there; one that cannot be carried out is
	   refused, the ownership taken back, the purse paying nothing.
	   A fellow's own hand carries its cards out on its own body, and
	   the dress it wears is its own alone */
	{
		const int rung_before = seat ? td_seat_gun_tier(seat) : td_gun_tier();
		++owned[index];
		/* the card is carried out on the buyer's own body - the
		   host's for the host's hand, the guest's own for a guest's
		   hand - and a card that cannot stand is refused without
		   the purse paying for it */
		const int applied = seat ? td_store_apply_seat(seat, index)
		                         : td_store_apply(index);
		if(!applied) {
			--owned[index];
			return;
		}
		*purse -= item->price;
		/* a dress that moved the held gun's rung hands it over
		   loaded: the new magazine is filled and announced at once,
		   without a reload asked */
		if(seat) {
			if(td_seat_gun_tier(seat) != rung_before)
				td_restock_seat(seat);
		} else if(td_gun_tier() != rung_before) {
			td_restock_player();
		}
	}
	{
		char text[128];
		snprintf(text, sizeof(text), "%s bought for %d Zedcreds; %d in hand.",
		         item->label, item->price, *purse);
		td_store_reply(seat, text);
	}
}

/* The cheat's own fistful: Zedcreds out of thin air, the store's own
   testing purse. The reference sells its dosh at the price of the
   run's book, and this seat keeps the same book: the word fouls the
   run all the same. */
static void td_dosh_command(const char* line, int seat) {
	const char* rest = line + 5;
	int give = 0;
	int* purse = seat ? &td_seat_zc[seat] : &td_zc;
	while(*rest == ' ' || *rest == '\t')
		++rest;
	while(*rest >= '0' && *rest <= '9') {
		if(give <= 100000)
			give = give * 10 + (*rest - '0');
		++rest;
	}
	if(give <= 0 || give > 100000) {
		td_send_chat("The dosh reads nothing: /dosh 50");
		return;
	}
	*purse += give;
	{
		char text[96];
		snprintf(text, sizeof(text), "%d more Zedcreds in hand.", give);
		td_send_chat(text);
	}
	td_foul_score();
}

/* ------------------------------------------------------------------ */
/* the sentries: the builder's word made good                          */
/* ------------------------------------------------------------------ */

/* The aim, quantized for the wire: 128 steps around the circle (0 =
   wire +Y, positive toward +X) and 127 steps over the -80 climb..+80
   descent, the same words the client decodes. */
static unsigned char td_turret_yaw_pack(float dx, float dy) {
	double deg = atan2((double)dx, (double)dy) * (180.0 / 3.14159265358979323846);
	long q = (long)floor((deg + 180.0) * 128.0 / 360.0 + 0.5);
	return (unsigned char)((unsigned long)q & 127UL);
}

static unsigned char td_turret_pitch_pack(float dx, float dy, float dz) {
	const double ground = sqrt((double)dx * dx + (double)dy * dy);
	double deg = atan2((double)dz, ground) * (180.0 / 3.14159265358979323846);
	long q = (long)floor((deg + 80.0) * 127.0 / 160.0 + 0.5);
	if(q < 0)
		q = 0;
	if(q > 127)
		q = 127;
	return (unsigned char)q;
}

/* The muzzle: the pillar's top block's own heart, a block and a half
   over the ground its feet stand on. */
static void td_turret_muzzle(const td_turret* t, float* x, float* y, float* z) {
	*x = (float)t->x + 0.5F;
	*y = (float)t->y + 0.5F;
	*z = (float)t->z - 1.0F;
}

/* The gun a pillar cell belongs to: both its blocks carry its name. */
static int td_turret_at(int x, int y, int z) {
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used || t->x != x || t->y != y)
			continue;
		if(z == t->z || z == t->z - 1)
			return k;
	}
	return -1;
}

/* The ground a standing sentry leans on: its pillar's own two blocks
   and the one cell they stand on. The zone holds its hand over the
   core's ground, but a sentry's own ground is the builder's own work:
   a dig that takes it lands like any dig, and the gun falls with it,
   wherever it was raised - the zone's silence would otherwise keep
   the pillar's own cells standing forever, the model over them none
   the wiser, a pillar raised beside the core no hand could take down. */
static int td_turret_ground_at(int x, int y, int z) {
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used || t->x != x || t->y != y)
			continue;
		if(z == t->z + 1 || z == t->z || z == t->z - 1)
			return k;
	}
	return -1;
}

/* The ground's own truth. The horde's field is a copy the walkers
   keep, and a copy can miss a dig the world already took; the live
   world is the word the wire itself lands in, so a standing sentry's
   ground is asked of the world first, the field only where the
   world holds no word at all. No stale copy can keep a robbed
   pillar in the air. */
static int td_turret_ground_solid(int x, int y, int z) {
	if(td_world_valid && x >= 0 && x < td_world_w
	   && y >= 0 && y < td_world_h && z >= 0 && z < td_world_d)
		return libvxl_map_issolid(&td_world, x, y, z);
	return td_horde_solid(x, y, z);
}

/* The support's own word. The client tears a connected whole loose the
   moment its blocks no longer reach the map's indestructible floor:
   dig the bottom block out of a column and everything above falls
   with it, the sentry's own pillar among the rest - while the
   server's world, which keeps what the dig never touched, would hold
   the gun standing over the wreck on the strength of three solid
   cells alone. The beat asks the same question of the block the
   pillar stands on: held while its own connected word still reaches
   the floor, fallen the moment the diggers cut it loose, whatever
   the cells themselves still say - the client's own anchor, the
   indestructible rows at the map's bottom, decides. The word is
   asked a quarter second apart, and a whole too big to hear out is
   held rather than hanged: the diggers' own hands, not the pillar's,
   decide. */
#define TD_TURRET_CHAIN_BUDGET 4096

static double td_turret_chain_at[TD_TURRET_MAX];

/* The walk's own book of where it has been. The book used to be a
   list, and every neighbour the walk met was looked for in that whole
   list: the walk of a four-thousand-cell whole cost sixteen million
   comparisons to say the same word. The book is a hash set now, so a
   neighbour costs a probe. The stamp beside each slot says which walk
   the slot belongs to, so the book empties itself without a walk of
   its own. */
#define TD_TURRET_CHAIN_HASH_BITS 13
#define TD_TURRET_CHAIN_HASH_SIZE (1 << TD_TURRET_CHAIN_HASH_BITS)
#define TD_TURRET_CHAIN_HASH_MASK (TD_TURRET_CHAIN_HASH_SIZE - 1)

static unsigned int chain_hash_key[TD_TURRET_CHAIN_HASH_SIZE];
static unsigned int chain_hash_stamp[TD_TURRET_CHAIN_HASH_SIZE];
static unsigned int chain_hash_gen = 0;

static void chain_hash_begin(void) {
	++chain_hash_gen;
	if(chain_hash_gen == 0) {
		/* the stamp has come round: the book is emptied by hand and
		   the walk starts its first turn again */
		memset(chain_hash_stamp, 0, sizeof(chain_hash_stamp));
		chain_hash_gen = 1;
	}
}

/* true when the cell is new to this walk */
static int chain_hash_add(unsigned int key) {
	unsigned int h = key * 2654435761u;
	unsigned int idx;
	h ^= h >> 15;
	h *= 2246822519u;
	h ^= h >> 13;
	idx = h & TD_TURRET_CHAIN_HASH_MASK;
	for(unsigned int probe = 0; probe < TD_TURRET_CHAIN_HASH_SIZE; ++probe) {
		if(chain_hash_stamp[idx] != chain_hash_gen) {
			chain_hash_stamp[idx] = chain_hash_gen;
			chain_hash_key[idx] = key;
			return 1;
		}
		if(chain_hash_key[idx] == key)
			return 0;
		idx = (idx + 1) & TD_TURRET_CHAIN_HASH_MASK;
	}
	return 1; /* the book is full: the cell counts as new to the walk */
}

static int td_turret_chain_held(int x, int y, int z) {
	static int chain_qx[TD_TURRET_CHAIN_BUDGET];
	static int chain_qy[TD_TURRET_CHAIN_BUDGET];
	static int chain_qz[TD_TURRET_CHAIN_BUDGET];
	static const int chain_dirs[6][3] = {
		{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}
	};
	int head = 0;
	int tail = 0;
	if(!td_world_valid || td_world_d < 3)
		return 1; /* no world to walk: the old word holds the hand still */
	if(!td_turret_ground_solid(x, y, z))
		return 0;
	chain_hash_begin();
	chain_qx[tail] = x; chain_qy[tail] = y; chain_qz[tail] = z; ++tail;
	chain_hash_add(((unsigned int)x << 15)
	               | ((unsigned int)y << 6) | (unsigned int)z);
	while(head < tail) {
		int cx = chain_qx[head];
		int cy = chain_qy[head];
		int cz = chain_qz[head];
		++head;
		if(cz >= td_world_d - 2)
			return 1; /* the indestructible floor: the client's own anchor */
		for(int d = 0; d < 6; ++d) {
			int nx = cx + chain_dirs[d][0];
			int ny = cy + chain_dirs[d][1];
			int nz = cz + chain_dirs[d][2];
			unsigned int key;
			if(nx < 0 || nx >= td_world_w || ny < 0 || ny >= td_world_h
			   || nz < 0 || nz >= td_world_d)
				continue;
			if(!td_turret_ground_solid(nx, ny, nz))
				continue;
			key = ((unsigned int)nx << 15)
			      | ((unsigned int)ny << 6) | (unsigned int)nz;
			if(!chain_hash_add(key))
				continue;
			if(tail >= TD_TURRET_CHAIN_BUDGET)
				return 1; /* a whole too big to hear out: the hand holds */
			chain_qx[tail] = nx; chain_qy[tail] = ny; chain_qz[tail] = nz;
			++tail;
		}
	}
	return 0; /* an island: the client tears it loose, the gun falls with it */
}

/* One of the pillar's own blocks, stood by the world's own hand: the
   wire told, the live map kept true, the horde's field told too. */
static void td_turret_block_cell(int x, int y, int z, unsigned rgb) {
	unsigned char buf[1 + 1 + 1 + 12];
	buf[0] = PACKET_BLOCKACTION_ID;
	buf[1] = 0; /* the world's own hand */
	buf[2] = TD_BUILD_BLOCK;
	td_put_u32le(buf + 3, (uint32_t)x);
	td_put_u32le(buf + 7, (uint32_t)y);
	td_put_u32le(buf + 11, (uint32_t)z);
	td_send_raw(buf, sizeof(buf));
	if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h
	   && z >= 0 && z < td_world_d)
		libvxl_map_set(&td_world, x, y, z, 0xFF000000u | rgb);
	td_horde_map_edit(x, y, z, 1);
}

/* A pillar taken down: its blocks come off the way any dig takes them,
   the world kept true and told. */
static void td_turret_erase(int index) {
	const td_turret* t = &td_turrets[index];
	for(int j = 0; j < 2; ++j) {
		const int z = t->z - j;
		unsigned char buf[1 + 1 + 1 + 12];
		if(!td_horde_solid(t->x, t->y, z))
			continue;
		buf[0] = PACKET_BLOCKACTION_ID;
		buf[1] = 0;
		buf[2] = TD_DESTROY_BLOCK;
		td_put_u32le(buf + 3, (uint32_t)t->x);
		td_put_u32le(buf + 7, (uint32_t)t->y);
		td_put_u32le(buf + 11, (uint32_t)z);
		td_send_raw(buf, sizeof(buf));
		if(td_world_valid && t->x >= 0 && t->x < td_world_w && t->y >= 0
		   && t->y < td_world_h && z >= 0 && z < td_world_d)
			libvxl_map_setair(&td_world, t->x, t->y, z);
		td_horde_map_edit(t->x, t->y, z, 0);
	}
	/* the gun stands down whole: nothing of the old pillar's own aim,
	   its lock on a walker or its lock on a ball may live on in the
	   ground the next pillar stands in */
	memset(&td_turrets[index], 0, sizeof(td_turrets[index]));
	td_turret_dirty = 1;
	td_turret_resend_next = 0.0;
}

/* A pillar said at a new level: the same blocks, wearing the new
   tier's colour. A build aired over a standing block repaints it. */
static void td_turret_repaint(td_turret* t) {
	const unsigned rgb = td_turret_colour[t->level >= 1 && t->level <= 3 ? t->level - 1 : 0];
	for(int j = 0; j < 2; ++j) {
		const int z = t->z - j;
		if(!td_horde_solid(t->x, t->y, z))
			continue;
		if(td_world_valid && t->x >= 0 && t->x < td_world_w && t->y >= 0
		   && t->y < td_world_h && z >= 0 && z < td_world_d)
			libvxl_map_set(&td_world, t->x, t->y, z, 0xFF000000u | rgb);
		td_turret_block_cell(t->x, t->y, z, rgb);
	}
}

/* What a pillar at `level` asks of this builder: the base and the step
   by each gun they already stand for a fresh one, or the fixed
   raisings for one already standing. The store and /turret both ask
   here, so a gun is one price however the word for it arrives. */
static int td_turret_price_for(int level, int standing) {
	int price = 0;
	int owned = 0;
	if(level < 1)
		level = 1;
	if(level > 3)
		level = 3;
	if(standing >= 0) {
		const td_turret* t = &td_turrets[standing];
		for(int l = t->level; l < level; ++l)
			price += td_turret_upgrade[l - 1];
		return price;
	}
	for(int k = 0; k < TD_TURRET_MAX; ++k)
		if(td_turrets[k].used)
			++owned;
	price = TD_TURRET_PRICE_BASE + TD_TURRET_PRICE_STEP * owned;
	for(int l = 1; l < level; ++l)
		price += td_turret_upgrade[l - 1];
	return price;
}

/* The block the eye names, within the placing's own reach: the
   ray's first solid cell, the way the source reads it. */
static int td_turret_aim_hit(int* hx, int* hy, int* hz) {
	const float ox = td_player.body.pos.x;
	const float oy = td_player.body.pos.y;
	const float oz = td_player.body.pos.z;
	float dx = td_player.body.ori.x;
	float dy = td_player.body.ori.y;
	float dz = td_player.body.ori.z;
	const float len = sqrtf(dx * dx + dy * dy + dz * dz);
	if(len < 0.01F)
		return 0;
	dx /= len;
	dy /= len;
	dz /= len;
	for(float step = 0.5F; step <= TD_TURRET_PLACE_RANGE; step += 0.1F) {
		const int ix = (int)floorf(ox + dx * step);
		const int iy = (int)floorf(oy + dy * step);
		const int iz = (int)floorf(oz + dz * step);
		if(!td_world_valid || ix < 0 || ix >= td_world_w || iy < 0
		   || iy >= td_world_h || iz < 0 || iz >= td_world_d)
			return 0;
		if(td_horde_solid(ix, iy, iz)) {
			*hx = ix;
			*hy = iy;
			*hz = iz;
			return 1;
		}
	}
	return 0;
}

/* Whether the gun's own flight is clear to a body: sampled a quarter
   block a step, the first block and a half stepped over for the
   pillar the works stand on. */
static int td_turret_sight(float fx, float fy, float fz, float tx, float ty, float tz) {
	const float dx = tx - fx, dy = ty - fy, dz = tz - fz;
	const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
	int steps;
	if(dist < 1.5F)
		return 1;
	steps = (int)(dist / 0.25F);
	if(steps < 2)
		steps = 2;
	for(int k = 6; k < steps; ++k) {
		const float s = (float)k / (float)steps;
		const int ix = (int)floorf(fx + dx * s);
		const int iy = (int)floorf(fy + dy * s);
		const int iz = (int)floorf(fz + dz * s);
		if(!td_world_valid || ix < 0 || ix >= td_world_w || iy < 0
		   || iy >= td_world_h || iz < 0 || iz >= td_world_d)
			continue;
		if(td_horde_solid(ix, iy, iz))
			return 0;
	}
	return 1;
}

/* The walker the gun should be on: the nearest one whose body the
   works can see, the eye first, the chest a half block lower second. */
static int td_turret_targets(const td_turret* t, int* out) {
	float mx, my, mz;
	const float r2 = TD_TURRET_RANGE * TD_TURRET_RANGE;
	int best = -1;
	float best_d2 = 0.0F;
	td_turret_muzzle(t, &mx, &my, &mz);
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		const td_zombie* z = &td_zombies[k];
		float dx, dy, dz, d2;
		if(!z->used || !z->alive)
			continue;
		dx = z->body.pos.x - mx;
		dy = z->body.pos.y - my;
		dz = z->body.pos.z - mz;
		d2 = dx * dx + dy * dy + dz * dz;
		if(d2 > r2 || (best >= 0 && d2 >= best_d2))
			continue;
		if(td_turret_sight(mx, my, mz, z->body.pos.x, z->body.pos.y, z->body.pos.z)
		   || td_turret_sight(mx, my, mz, z->body.pos.x, z->body.pos.y,
			                    z->body.pos.z + 0.6F)) {
			best = k;
			best_d2 = d2;
		}
	}
	if(best < 0)
		return 0;
	*out = best;
	return 1;
}

/* The builder's word made good: a pillar on the block the eye names,
   two cells of free air above it, the map's own rules obeyed, the
   core's column and the last way in alike. An aim that finds a
   pillar standing raises it instead; a lower word does not undo a
   pillar: the way back is the spade. Its own verdict is said aloud
   and its own coin is taken. */
static void td_turret_place(int level) {
	int hx = 0, hy = 0, hz = 0;
	int standing;
	int price;
	int built = 0;
	unsigned char id;
	char text[160];

	if(level < 1)
		level = 1;
	if(level > 3)
		level = 3;
	if(!td_player.alive || !td_player.spawned) {
		td_send_chat("Spawn in before placing sentries.");
		return;
	}
	if(!td_turret_aim_hit(&hx, &hy, &hz)) {
		td_send_chat("Aim at a block to place the sentry on it.");
		return;
	}
	standing = td_turret_at(hx, hy, hz);
	if(standing >= 0) {
		td_turret* t = &td_turrets[standing];
		if(t->level == level) {
			snprintf(text, sizeof(text), "That pillar already stands at level %d.", level);
			td_send_chat(text);
			return;
		}
		if(level < t->level) {
			td_send_chat("A pillar is not undone: dig the blocks out instead.");
			return;
		}
		price = td_turret_price_for(level, standing);
		if(td_zc < price) {
			snprintf(text, sizeof(text), "Not enough Zedcreds: %d asked, %d in hand.", price, td_zc);
			td_send_chat(text);
			return;
		}
		td_zc -= price;
		t->spent += price;
		t->level = level;
		td_turret_repaint(t);
		td_turret_dirty = 1;
		td_turret_resend_next = 0.0;
		snprintf(text, sizeof(text), "The pillar is raised to level %d for %d Zedcreds; %d in hand.",
		          level, price, td_zc);
		td_send_chat(text);
		return;
	}
	if(hz < 2 || hz > 62 || td_horde_solid(hx, hy, hz - 1)
	   || td_horde_solid(hx, hy, hz - 2)) {
		td_send_chat("Not enough room above that block.");
		return;
	}
	if(td_core_valid && hx == td_core_x && hy == td_core_y) {
		td_send_chat("The core's column is not for sentries.");
		return;
	}
	if(td_horde_running() && (!td_horde_can_build(hx, hy, hz - 1)
	   || !td_horde_can_build(hx, hy, hz - 2))) {
		td_send_chat("That place would seal the last way in.");
		return;
	}
	price = td_turret_price_for(level, -1);
	if(td_zc < price) {
		snprintf(text, sizeof(text), "Not enough Zedcreds: %d asked, %d in hand.", price, td_zc);
		td_send_chat(text);
		return;
	}
	/* the toll is asked before the blocks stand: a purse too thin
	   leaves the ground as it was, and no half bought pillar stays */
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		if(!td_turrets[k].used) {
			td_turret_block_cell(hx, hy, hz - 1, td_turret_colour[level - 1]);
			td_turret_block_cell(hx, hy, hz - 2, td_turret_colour[level - 1]);
			built = 1;
			/* its name: the next of the wire's own, never one in flight */
			id = td_turret_next_id;
			for(;;) {
				int used = 0;
				for(int j = 0; j < TD_TURRET_MAX; ++j)
					if(td_turrets[j].used && td_turrets[j].id == id) {
						used = 1;
						break;
				}
				if(!used)
					break;
				if(++id == 0)
					id = TD_TURRET_ID_FIRST;
			}
			td_turret_next_id = (unsigned char)(id == 255 ? TD_TURRET_ID_FIRST : id + 1);
			td_turrets[k].used = 1;
				td_turrets[k].id = id;
				td_turrets[k].level = level;
				td_turrets[k].x = hx;
				td_turrets[k].y = hy;
				td_turrets[k].z = hz - 1;
				td_turrets[k].aim = -1;
				td_turrets[k].locked = 0;
				/* the ball the old pillar held is not this gun's:
				   the fresh gun locks on nothing */
				td_turrets[k].boss_aim = 0;
				td_turrets[k].yaw_pack = 0;
				td_turrets[k].pitch_pack = 0;
				td_turrets[k].next_scan = td_world_time + 0.1; /* a fresh gun looks around at once */
				td_turrets[k].next_fire = 0.0;
				td_turrets[k].spent = price;
				td_turret_dirty = 1;
				td_turret_resend_next = 0.0;
			break;
		}
	}
	if(!built) {
		td_send_chat("The ground holds all the sentries it can.");
		return;
	}
	td_zc -= price;
	snprintf(text, sizeof(text), "Sentry level %d placed for %d Zedcreds; %d in hand.",
	          level, price, td_zc);
	td_send_chat(text);
}

/* The builder's own pillars taken back down: each returns a part of
   what was sunk into it, base and raisings alike. */
static void td_turret_remove_owned(void) {
	int down = 0;
	int back = 0;
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		if(!td_turrets[k].used)
			continue;
		back += td_turrets[k].spent * TD_TURRET_REFUND_PCT / 100;
		td_turret_erase(k);
		++down;
	}
	if(down > 0) {
		char text[128];
		td_zc += back;
		snprintf(text, sizeof(text), "%d sentries taken down; %d Zedcreds back, %d in hand.",
		          down, back, td_zc);
		td_send_chat(text);
	} else
		td_send_chat("You have no sentries.");
}

/* The builder's own word for a gun: /turret places one of the level
   the word names, bare /turret the first, and a word that finds a
   pillar standing raises it instead; /turretremove takes the
   builder's own pillars down. /sentry says the same as /turret. */
static void td_turret_command(const char* line) {
	const char* rest = line + 7;
	int level = 1;
	/* the taking-down words, letters whole: the rest is a level's word */
	if(strcmp(line, "/turretremove") == 0 || strcmp(line, "/sentryremove") == 0) {
		td_turret_remove_owned();
		return;
	}
	while(*rest == ' ' || *rest == '\t')
		++rest;
	if(*rest >= '1' && *rest <= '3') {
		level = *rest - '0';
		++rest;
	} else if(*rest) {
		td_send_chat("usage: /turret [1-3]");
		return;
	}
	td_turret_place(level);
}

/* The smoke's third sub: the sentries themselves, told whole whenever
   they change and echoed every few seconds otherwise. Ten bytes a
   gun: its name, its level, where it stands, whether it holds a
   walker, and where its eye points. The client takes the set whole,
   so the count is said first and the guns follow. */
static void td_turret_state_send(double now) {
	unsigned char buf[2 + 1 + 10 * TD_TURRET_MAX];
	int count = 0;
	int pos;
	if(!td_turret_dirty && now < td_turret_resend_next)
		return;
	for(int k = 0; k < TD_TURRET_MAX; ++k)
		if(td_turrets[k].used)
			++count;
	buf[0] = SMOKE_PACKET_ID;
	buf[1] = SMOKE_SUB_TURRETS;
	buf[2] = (unsigned char)count;
	pos = 3;
	for(int k = 0; k < TD_TURRET_MAX && pos + 10 <= (int)sizeof(buf); ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used)
			continue;
		buf[pos++] = t->id;
		buf[pos++] = (unsigned char)t->level;
		td_put_u16le(buf + pos, (unsigned)(unsigned short)t->x);
		pos += 2;
		td_put_u16le(buf + pos, (unsigned)(unsigned short)t->y);
		pos += 2;
		buf[pos++] = (unsigned char)t->z;
		buf[pos++] = (unsigned char)(t->aim >= 0 || t->boss_aim ? 1 : 0);
		buf[pos++] = t->yaw_pack;
		buf[pos++] = t->pitch_pack;
	}
	td_send_raw(buf, (size_t)pos);
	td_turret_dirty = 0;
	td_turret_resend_next = now + 5.0;
}

/* the ball's own hunt the works join when no walker holds their
   aim: kept below, beside the ball's own book */
static void td_turret_vs_boss(int k, td_turret* t, double now);

/* The ground's own bench. Each standing sentry's three cells are
   said two ways at once: the world's own word and the field the
   walkers keep - the two should never disagree, and when they do,
   the world is the word the sentries stand by, the field a copy
   that missed a dig. The watch word sets a tell besides: while it
   is on, every dig that lands on or beside a standing sentry's
   ground is said aloud, so the copy's lie is caught in the act,
   cell by cell. */
static int td_ground_watch = 0;

static void td_ground_watch_say(int x, int y, int z) {
	char text[96];
	const int own = td_turret_ground_at(x, y, z);
	if(own >= 0) {
		snprintf(text, sizeof(text),
		         "dig on sentry #%d's own ground: %d,%d,%d",
		         td_turrets[own].id, x, y, z);
		td_send_chat(text);
		return;
	}
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used)
			continue;
		if((t->x - x) * (t->x - x) <= 4
		   && (t->y - y) * (t->y - y) <= 4
		   && (t->z + 1 - z) * (t->z + 1 - z) <= 4) {
			snprintf(text, sizeof(text),
			         "dig beside sentry #%d: dug %d,%d,%d; its ground %d,%d,%d",
			         t->id, x, y, z, t->x, t->y, t->z + 1);
			td_send_chat(text);
			return;
		}
	}
}

static void td_ground_command(const char* line) {
	char text[160];
	int standing = 0;
	if(strstr(line, "watch")) {
		td_ground_watch = !td_ground_watch;
		snprintf(text, sizeof(text), "The dig watch is %s.",
		         td_ground_watch ? "on" : "off");
		td_send_chat(text);
		return;
	}
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used)
			continue;
		++standing;
		snprintf(text, sizeof(text),
		         "sentry #%d at %d,%d z=%d: z%d w%d f%d, z%d w%d f%d, z%d w%d f%d",
		         t->id, t->x, t->y, t->z,
		         t->z + 1, td_turret_ground_solid(t->x, t->y, t->z + 1),
		         td_horde_solid(t->x, t->y, t->z + 1),
		         t->z, td_turret_ground_solid(t->x, t->y, t->z),
		         td_horde_solid(t->x, t->y, t->z),
		         t->z - 1, td_turret_ground_solid(t->x, t->y, t->z - 1),
		         td_horde_solid(t->x, t->y, t->z - 1));
		td_send_chat(text);
		snprintf(text, sizeof(text), "sentry #%d support chain: %s",
		         t->id, td_turret_chain_held(t->x, t->y, t->z + 1)
		         ? "held" : "floating");
		td_send_chat(text);
	}
	if(!standing)
		td_send_chat("No sentries standing.");
}

/* The sentries' own beat: the ground under them checked, the walkers
   scanned for a quarter second apart, the gun fired on the beat its
   level asks. The kills are the builder's own: the prime lands in
   their purse. The fourth sub tells each shot, so the client can say
   it aloud. */
static void td_turret_tick(double now) {
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		td_turret* t = &td_turrets[k];
		int found;
		int was_locked;
		int was_aim;
		if(!t->used)
			continue;
		/* the ground the pillar stands on is the third cell it leans on:
		   dig it out and the whole gun falls with it - the reference lets
		   a robbed pillar float, this port does not. The word comes from
		   the live world itself, not the walkers' copy: a dig the field
		   missed still fells the gun */
		if(!td_turret_ground_solid(t->x, t->y, t->z + 1)
		   || !td_turret_ground_solid(t->x, t->y, t->z)
		   || !td_turret_ground_solid(t->x, t->y, t->z - 1)) {
			td_turret_erase(k);
			continue;
		}
		/* the support's own word, a quarter second apart: the client
		   tears a cut-loose column down whole, and the gun stands only
		   while the block under it still reaches the map's floor */
		if(now >= td_turret_chain_at[k]) {
			td_turret_chain_at[k] = now + 0.25;
			if(!td_turret_chain_held(t->x, t->y, t->z + 1)) {
				td_turret_erase(k);
				continue;
			}
		}
		was_locked = (t->aim >= 0);
		was_aim = t->aim;
		if(now >= t->next_scan) {
			t->next_scan = now + 0.25;
			found = -1;
			if(td_turret_targets(t, &found)) {
				if(found != t->aim) {
					t->aim = found;
					t->next_fire = now + 0.1; /* a new lock takes a beat to bear */
					t->locked = 1;
					td_turret_dirty = 1;
				}
			} else if(t->aim >= 0) {
				t->aim = -1;
				t->locked = 0;
				td_turret_dirty = 1;
			}
		}
		if(t->aim >= 0) {
			const td_zombie* z = &td_zombies[t->aim];
			if(!z->used || !z->alive) {
				t->aim = -1;
				t->locked = 0;
				td_turret_dirty = 1;
			} else {
				float mx, my, mz;
				float dx, dy, dz;
				td_turret_muzzle(t, &mx, &my, &mz);
				dx = z->body.pos.x - mx;
				dy = z->body.pos.y - my;
				dz = z->body.pos.z - mz;
				t->yaw_pack = td_turret_yaw_pack(dx, dy);
				t->pitch_pack = td_turret_pitch_pack(dx, dy, dz);
				if(now >= t->next_fire) {
					unsigned char shot[3];
					t->next_fire = now + td_turret_interval[t->level >= 1 && t->level <= 3 ? t->level - 1 : 0];
					td_hurt_zombie(&td_zombies[t->aim],
					                 td_zombies[t->aim].hp - td_difficulty_turret_damage(t->level),
					                 TD_KILL_WEAPON,
					                 /* the sentry stands in the host's
					                    hand: its fall pays the host */
					                 0);
					shot[0] = SMOKE_PACKET_ID;
					shot[1] = SMOKE_SUB_TURRET_SHOT;
					shot[2] = t->id;
					td_send_raw(shot, sizeof(shot));
					td_turret_dirty = 1;
				}
			}
		} else {
			td_turret_vs_boss(k, t, now);
		}
		if((t->aim >= 0) != was_locked || t->aim != was_aim)
			td_turret_dirty = 1;
	}
	td_turret_state_send(now);
}




/* ------------------------------------------------------------------ */
/* the boss: the ball the wire's seventh, eighth and ninth subs say     */
/* ------------------------------------------------------------------ */

/* The ball's own tuning, the source's own numbers: the radius both
   sides of the wire share, the speeds of its walks and runs, the
   health a called boss stands with. The fury, the flee and the bite
   on the builder's works stay stones to come; the phases here are the
   three the fight itself asks. Tune in play, then freeze the winners. */
#define TD_BOSS_MAX 8
#define TD_BOSS_PIECES 54
#define TD_BOSS_RADIUS 2.8f
#define TD_BOSS_HP 8000
#define TD_BOSS_HEAD_FACTOR 2.5
#define TD_BOSS_PATH_SPEED 3.2f
#define TD_BOSS_CHASE_SPEED 4.6f
#define TD_BOSS_MELEE_SPEED 9.36f
#define TD_BOSS_GRAVITY 25.0f
#define TD_BOSS_MAX_CLIMB 1.6f
#define TD_BOSS_PATH_ASK 0.25
#define TD_BOSS_MELEE_GIVE_UP 2500
#define TD_BOSS_MELEE_TIMEOUT 15.0
#define TD_BOSS_CRUSH_COVER 2.0f
#define TD_BOSS_CRUSH_RANGE 4.0f
#define TD_BOSS_CRUSH_EVERY 0.8
#define TD_BOSS_CRUSH_HURT 4.0f
#define TD_BOSS_CRUSH_DAMAGE 24
#define TD_BOSS_RANGED_BAND 30.0f
#define TD_BOSS_TELL_TIME 1.5
#define TD_BOSS_RANGED_SHOTS 5
#define TD_BOSS_RANGED_GAP 0.2
#define TD_BOSS_AGGRO_DECAY 15.0f
#define TD_BOSS_KNOCK_PER_HP 0.1f
#define TD_BOSS_KNOCK_SPEND 0.25f
#define TD_BOSS_KNOCK_CAP 24.0f
#define TD_BOSS_EDGE_MARGIN 10.0f
#define TD_BOSS_FULL_EVERY 5.0
#define TD_BOSS_MOVE_EVERY 0.1
/* the grenade's own flight numbers, the wire's oldest bell */
#define TD_BOSS_SPIT_MIN_FLIGHT 0.6f
#define TD_BOSS_SPIT_MAX_FLIGHT 3.0f
#define TD_BOSS_NADE_TICK (1.0f / 60.0f)
#define TD_BOSS_NADE_UNITS 32.0f
#define TD_BOSS_BOLT_THROWER 254
#define TD_BOSS_LEAP_SPEED 9.0f
#define TD_BOSS_LEAP_UP 12.0f
#define TD_BOSS_LEAP_EVERY 3.0
#define TD_BOSS_LEAP_CHANCE 0.5
#define TD_BOSS_STROKE_EVERY 0.6
#define TD_BOSS_STUCK_BREAK 2.0
#define TD_BOSS_STUCK_STROKES 2
#define TD_BOSS_AVOID_TIME 4.0
#define TD_BOSS_CRUSH_KNOCK 0.22f
#define TD_BOSS_JUMP_LIFT -0.36f
/* the fury and the flee, the stone the fight's own ledger asks: the
   burst that lights the fury, the shares of health its crossing
   spends, the time the fury runs, the share of the shove it keeps */
#define TD_BOSS_FURY_BURST 500.0f
#define TD_BOSS_FURY_WINDOW 3.0
#define TD_BOSS_FURY_TIME 15.0
#define TD_BOSS_FURY_SPIT_EVERY 1.0
#define TD_BOSS_FURY_SMOKE_EVERY 0.5
#define TD_BOSS_FURY_DIG_EVERY 0.6
#define TD_BOSS_FURY_KNOCK_SHARE 0.35f
#define TD_BOSS_HEAL_SHARE 0.30f
#define TD_BOSS_FLEE_SHARE 0.20f
#define TD_BOSS_HEAL_PHASES_MAX 2
#define TD_BOSS_HEAL_SECONDS 30.0
#define TD_BOSS_HEAL_SMOKE_EVERY 0.6
#define TD_BOSS_FLEE_LEAP_EVERY 1.8
#define TD_BOSS_EDGE_LOOK 8.0f
/* the boomer's head the fury throws: its wick on the landing, the
   quarter of a grenade's burst it pays, the bite its burst takes on
   the builder's works */
#define TD_BOSS_HEAD_THROWER 255
#define TD_BOSS_HEAD_ARM 1.0
#define TD_BOSS_HEAD_SPITS 16
#define TD_BOSS_HEAD_SCALE 0.25f
#define TD_BOSS_HEAD_BITE 2.0f
#define TD_BOSS_BLAST_K 4096.0f
#define TD_BOSS_BLAST_CUTOFF 16.0f
/* the thrower's own burst, the stone the wire's oldest bell owed: the
   fuse the server clamps, the cap the throw's own step pays, the damp
   a contact takes, and the room the flights in hand keep */
#define TD_NADE_MAX_FUSE 3.0f
#define TD_NADE_SPEED_CAP 2.0f
#define TD_NADE_BOUNCE 0.36f
#define TD_NADE_THROW_NEAR 10.0f
#define TD_NADE_IN_FLIGHT 16
/* the RPG's own round, the word the wire speaks with a fuse below
   zero: a straight cruise a block a tick, a light bow to the pull,
   a burst of air at the range's own end - and a burst that pays one
   and a half the grenade's toll inside half its reach */
#define TD_NADE_ROCKET_SPEED 60.0f
#define TD_NADE_ROCKET_GRAVITY 0.138f
#define TD_NADE_ROCKET_RANGE 300.0f
#define TD_NADE_ROCKET_SCALE 1.5f
#define TD_NADE_ROCKET_REACH 0.5f
/* the hunt's own name for a gun: above every seat, so a turret's
   heat is never a defender's own */
#define TD_BOSS_TURRET_TARGET_BASE 1000
#define TD_BOSS_TURRET_DIG_REACH 5.5f
/* The acid the ball's own bolt leaves at its landing: the pool it
   paints, the beat the paint burns at, the melt that takes it one
   cell a crumble apart - all the source's own numbers. */
#define TD_ACID_SPITS 16
#define TD_ACID_MELTS 256
#define TD_ACID_RESTORES 64
#define TD_ACID_POOL 1
#define TD_ACID_BEAT 0.5
#define TD_ACID_MELT 5.0
#define TD_ACID_CRUMBLE 0.12
#define TD_ACID_HURT 15
#define TD_ACID_COLOUR 0x5AFF3Cu
#define TD_ACID_PAINTER 254
#define TD_ACID_BEDS 10
#define TD_ACID_BED_FIRST (255 - TD_ACID_BEDS)
/* The healer's vapour beside the acid's: beds of pale blue laid at the
   feet of the walking dead its reach holds, thinned a blink after the
   beat refreshes them. Their band sits under the acid's own ten,
   clear of the ids the route and the landings share. */
#define TD_HEAL_BEDS 30
#define TD_HEAL_BED_FIRST (TD_ACID_BED_FIRST - TD_HEAL_BEDS)
#define TD_HEAL_RED 0xA8
#define TD_HEAL_GREEN 0xC8
#define TD_HEAL_BLUE 0xFF

enum { TD_BOSS_SEEK, TD_BOSS_MELEE, TD_BOSS_RANGED, TD_BOSS_FURY,
	TD_BOSS_FLEE };

/* One piece attached to the ball: the outfit it was cut from, which
   of the six parts it is, and its place on the ball as the wire's own
   packed angles - the packing is done once, at the spawn, for the
   angles never change while the ball rolls. */
typedef struct {
	unsigned char variant;  /* 0..8, the wire's own zombie order */
	unsigned char part;     /* 0..5: torso, head, arm, arm right, leg, leg right */
	unsigned char alive;
	unsigned char theta_pack, phi_pack, orient_pack;
} td_boss_piece;

typedef struct {
	int used, alive;
	unsigned char id;       /* the wire's own name, 1..255 */
	float pos[3];           /* the centre; z down, the wire's own space */
	float vel[3];           /* the fall's own clock, z down */
	float knock[2];         /* the shove damage leaves, spent on its own while */
	float yaw, omega;
	int chase;
	int hp, hp_max;
	int phase;
	double phase_at, next_crush, next_shot, next_path_ask;
	int melee_taken, shots_left;
	int leaping;
	int strokes_here, avoid_side;
	double stuck_for;
	double next_leap, next_stroke, avoid_until;
	float avoid_x, avoid_y;
	float step_tx, step_ty;
	int step_valid;
	double next_head, next_smoke, next_heal_smoke;
	int fury_due, fury_said, heals_spent;
	double heal_acc, heal_due;
	double hurt_at[64];       /* the fury's own window, the damage's clock */
	int hurt_amt[64];
	int hurt_head, hurt_n;
	float heat[TD_COOP_MAX + TD_TURRET_MAX]; /* the hunt's own ledger, one entry a seat and a gun */
	td_boss_piece pieces[TD_BOSS_PIECES];
} td_boss;
static td_boss td_bosses[TD_BOSS_MAX];
static double td_boss_full_next = 0.0;
static double td_boss_move_next = 0.0;
static int td_boss_sent_any = 0;

/* One bolt the wire flies for the client: its landing is the server's
   own debt, booked to burst when the fuse the client rides runs out.
   A melt booked for a cell the paint holds, a restore booked for the
   bedrock's own face owed back, the paint's own beat clock, and the
   round-robin hand the acid's smoke beds go out by. */
typedef struct {
	int used;
	float pos[3];
	double at;
} td_acid_spit;
typedef struct {
	int x, y, z;
	double at;
} td_acid_melt;
typedef struct {
	int x, y, z;
	double at;
	unsigned colour;
} td_acid_restore;
static td_acid_spit td_acid_spits[TD_ACID_SPITS];
/* the fury's own heads in flight: the landing the wick arms, the burst
   the server owes the client's own show */
typedef struct {
	int used;
	float pos[3];
	double at;
} td_head_spit;
static td_head_spit td_head_spits[TD_BOSS_HEAD_SPITS];
/* the thrower's own grenades in flight: the landing the fuse books,
   the burst the server owes the throw when it burns out */
typedef struct {
	int used;
	int seat;
	int rocket;
	float pos[3];
	double at;
} td_thrown_nade;
static td_thrown_nade td_thrown_nades[TD_NADE_IN_FLIGHT];
static td_acid_melt td_acid_melts[TD_ACID_MELTS];
static td_acid_restore td_acid_restores[TD_ACID_RESTORES];
static int td_acid_melts_n = 0;
static int td_acid_restores_n = 0;
static double td_acid_beat_at = 0.0;
static int td_acid_smoke_next = 0;

/* The top surface z of the column under a bottom at world z, the
   source's own read: a run the bottom is inside is the ground however
   deep it sank, a run that opens above it never counts, and the void
   answers the depth itself. */
static int td_boss_ground(int x, int y, float bottom) {
	const int depth = td_world_valid ? td_world_d : 64;
	int z = (int)floorf(bottom);
	if(z < 0)
		z = 0;
	if(z < depth && td_horde_solid(x, y, z)) {
		while(z > 0 && td_horde_solid(x, y, z - 1))
			--z;
		return z;
	}
	for(; z < depth; ++z)
		if(td_horde_solid(x, y, z))
			return z;
	return depth;
}

/* A smoke word in any colour: the green tell speaks it now, and the
   red fury and the blue mend will speak it too, the ball's own hand
   on the wire's first sub. */
static void td_boss_smoke(int id, int style, const float* at, unsigned radius,
                          unsigned red, unsigned green, unsigned blue,
                          unsigned opacity, unsigned stay, unsigned fade) {
	unsigned char buf[2 + 23];
	buf[0] = SMOKE_PACKET_ID;
	buf[1] = SMOKE_SUB_SMOKE;
	buf[2] = (unsigned char)id; /* the sender slot the smoke reader takes at face value */
	buf[3] = (unsigned char)style;
	td_put_f32le(buf + 4, at[0]);
	td_put_f32le(buf + 8, at[1]);
	td_put_f32le(buf + 12, at[2]);
	buf[16] = (unsigned char)radius;
	buf[17] = (unsigned char)red;
	buf[18] = (unsigned char)green;
	buf[19] = (unsigned char)blue;
	buf[20] = (unsigned char)opacity;
	td_put_u16le(buf + 21, stay);
	buf[23] = (unsigned char)fade;
	buf[24] = 0; /* flags: no hiss */
	td_send_raw(buf, sizeof(buf));
}

/* The same word, spoken plainly: a thing that is only a picture on the
   client's glass, and that the next word replaces anyway, does not need
   the wire to keep it. A heap of such words - a bed of blue under every
   walker a healer's light reaches, said again and again - would
   otherwise fill the reliable channel with pictures nobody can miss. */
static void td_boss_smoke_plain(int id, int style, const float* at, unsigned radius,
                                unsigned red, unsigned green, unsigned blue,
                                unsigned opacity, unsigned stay, unsigned fade) {
	unsigned char buf[2 + 23];
	buf[0] = SMOKE_PACKET_ID;
	buf[1] = SMOKE_SUB_SMOKE;
	buf[2] = (unsigned char)id;
	buf[3] = (unsigned char)style;
	td_put_f32le(buf + 4, at[0]);
	td_put_f32le(buf + 8, at[1]);
	td_put_f32le(buf + 12, at[2]);
	buf[16] = (unsigned char)radius;
	buf[17] = (unsigned char)red;
	buf[18] = (unsigned char)green;
	buf[19] = (unsigned char)blue;
	buf[20] = (unsigned char)opacity;
	td_put_u16le(buf + 21, stay);
	buf[23] = (unsigned char)fade;
	buf[24] = 0;
	td_send_raw_unreliable(buf, sizeof(buf));
}

/* One stroke of the breaker: the band of voxels named, every one its
   own word to the wire, the world and the horde's field both kept
   true, the core's own column, its zone and the bedrock held the
   stroke's own way. The ball's brain never names a stair below the
   band, and this holds the world's own floors regardless. */
static void td_boss_stroke(int x, int y, int z_from, int z_to) {
	int z;
	if(z_from > z_to) {
		const int z_swap = z_from;
		z_from = z_to;
		z_to = z_swap;
	}
	if(z_to < 0)
		z_to = 0;
	for(z = z_from; z <= z_to; ++z) {
		unsigned char buf[1 + 1 + 1 + 12];
		if(z >= 62)
			continue;
		if(!td_horde_solid(x, y, z))
			continue;
		if(td_core_column_cell(x, y, z) || td_core_zone_cell(x, y, z))
			continue;
		buf[0] = PACKET_BLOCKACTION_ID;
		buf[1] = TD_BOSS_BOLT_THROWER; /* a face no slot holds */
		buf[2] = TD_DESTROY_BLOCK;
		td_put_u32le(buf + 3, (uint32_t)x);
		td_put_u32le(buf + 7, (uint32_t)y);
		td_put_u32le(buf + 11, (uint32_t)z);
		td_send_raw(buf, sizeof(buf));
		if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h
		   && z >= 0 && z < td_world_d)
			libvxl_map_setair(&td_world, x, y, z);
		td_horde_map_edit(x, y, z, 0);
	}
}

/* The acid's own face, said the way the paint asks: the colour
   before the blocks that wear it, so the builds paint green. */
static void td_acid_colour_said(unsigned colour) {
	unsigned char buf[1 + 1 + 3];
	buf[0] = PACKET_SETCOLOR_ID;
	buf[1] = TD_ACID_PAINTER;
	buf[2] = (unsigned char)(colour & 0xFFu);         /* blue */
	buf[3] = (unsigned char)((colour >> 8) & 0xFFu);  /* green */
	buf[4] = (unsigned char)((colour >> 16) & 0xFFu); /* red */
	td_send_raw(buf, sizeof(buf));
}

/* A cell of the pool painted: a build aired over its own place, the
   world's own map kept true for whoever loads late. */
static void td_acid_cell_painted(int x, int y, int z, unsigned colour) {
	unsigned char buf[1 + 1 + 1 + 12];
	buf[0] = PACKET_BLOCKACTION_ID;
	buf[1] = TD_ACID_PAINTER;
	buf[2] = TD_BUILD_BLOCK;
	td_put_u32le(buf + 3, (uint32_t)x);
	td_put_u32le(buf + 7, (uint32_t)y);
	td_put_u32le(buf + 11, (uint32_t)z);
	td_send_raw(buf, sizeof(buf));
	if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h
	   && z >= 0 && z < td_world_d)
		libvxl_map_set(&td_world, x, y, z, 0x7F000000u | colour);
}

/* The acid's own broom: the bolts, the bookings and the beat clock,
   the world that stopped owing the paint nothing. */
static void td_acid_reset(void) {
	memset(td_head_spits, 0, sizeof(td_head_spits));

	memset(td_acid_spits, 0, sizeof(td_acid_spits));
	memset(td_acid_melts, 0, sizeof(td_acid_melts));
	memset(td_acid_restores, 0, sizeof(td_acid_restores));
	td_acid_melts_n = 0;
	td_acid_restores_n = 0;
	td_acid_beat_at = 0.0;
	td_acid_smoke_next = 0;
}

/* One bolt booked to burst: the client flies the fuse, the server
   owes the landing, and the oldest booking gives way when the list
   the wire flies is full. */
static void td_acid_spit_book(const float* at, double when) {
	int k;
	int pick = -1;
	double oldest = 0.0;
	for(k = 0; k < TD_ACID_SPITS; ++k)
		if(!td_acid_spits[k].used) {
			pick = k;
			break;
		}
	if(pick < 0) {
		for(k = 0; k < TD_ACID_SPITS; ++k)
			if(pick < 0 || td_acid_spits[k].at < oldest) {
				pick = k;
				oldest = td_acid_spits[k].at;
			}
	}
	td_acid_spits[pick].used = 1;
	td_acid_spits[pick].pos[0] = at[0];
	td_acid_spits[pick].pos[1] = at[1];
	td_acid_spits[pick].pos[2] = at[2];
	td_acid_spits[pick].at = when;
}

/* The pool's bite on one body: a share of a grenade hurt, the fall
   alone credited on the wire - no hand owns the acid, a body it takes
   leaves only the ragdoll's own fall behind. */
static void td_acid_hurt(int seat, const float* at) {
	if(seat == 0) {
		if(td_player.spawned && td_player.alive)
			td_set_player_hp(td_player.hp - TD_ACID_HURT, TD_KILL_FALL,
			                 at[0], at[1], at[2]);
		return;
	}
	if(!td_seats[seat] || !td_seat_alive[seat])
		return;
	td_seat_hp[seat] -= TD_ACID_HURT;
	if(td_seat_hp[seat] <= 0) {
		unsigned char kill[5];
		td_seat_alive[seat] = 0;
		td_seat_hp[seat] = 0;
		kill[0] = PACKET_KILLACTION_ID;
		kill[1] = (unsigned char)seat;
		kill[2] = 0;
		kill[3] = TD_KILL_FALL;
		kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
		td_send_raw(kill, sizeof(kill));
		td_flush();
	} else {
		unsigned char buf[1 + 1 + 1 + 12];
		buf[0] = PACKET_SETHP_ID;
		buf[1] = (unsigned char)td_seat_hp[seat];
		buf[2] = 1;
		td_put_vec3(buf + 3, at[0], at[1], at[2]);
		td_send_seat(seat, buf, sizeof(buf));
	}
}

/* The burst of the ball's own bolt: the pool the paint lays, the two
   beds of vapour the landing owes - the burst's own cloud, thinned
   inside a blink, and the ground's held the whole of the melt - and
   the hurt of standing where the spit struck. The melt is booked a
   cell a crumble apart, so the ground gives way cell by cell rather
   than in one collapse of the paint, and the bedrock is painted but
   never taken: its own face is owed back at the melt. */
static void td_acid_explode(const float* pos) {
	const int x = (int)floorf(pos[0]);
	const int y = (int)floorf(pos[1]);
	const int z = (int)floorf(pos[2]);
	const int bed = TD_ACID_BED_FIRST + td_acid_smoke_next * 2;
	int pool_x[18];
	int pool_y[18];
	int pool_z[18];
	int pool_n = 0;
	int laid = 0;
	int dx, dy, dz;
	int seat;
	float smoke_at[3];
	td_acid_smoke_next = (td_acid_smoke_next + 1) % (TD_ACID_BEDS / 2);
	if(!td_world_valid || x < 0 || x >= td_world_w || y < 0 || y >= td_world_h
	   || z < 0 || z >= td_world_d)
		return;
	smoke_at[0] = (float)x + 0.5f;
	smoke_at[1] = (float)y + 0.5f;
	smoke_at[2] = (float)z;
	td_boss_smoke(bed, SMOKE_STYLE_CLOUD, smoke_at, 2,
	              0x5A, 0xFF, 0x3C, 0xE8, 7, 4);
	for(dx = -TD_ACID_POOL; dx <= TD_ACID_POOL; ++dx)
		for(dy = -TD_ACID_POOL; dy <= TD_ACID_POOL; ++dy)
			for(dz = 0; dz <= 1; ++dz) {
				const int cx = x + dx;
				const int cy = y + dy;
				const int cz = z + dz;
				if(!td_horde_solid(cx, cy, cz))
					continue;
				if(td_core_column_cell(cx, cy, cz))
					continue;
				if(td_core_zone_cell(cx, cy, cz))
					continue;
				if(pool_n < 18) {
					pool_x[pool_n] = cx;
					pool_y[pool_n] = cy;
					pool_z[pool_n] = cz;
					++pool_n;
				}
			}
	if(pool_n == 0)
		return;
	td_acid_colour_said(TD_ACID_COLOUR);
	for(seat = 0; seat < TD_COOP_MAX; ++seat) {
		int fx, fy, fz;
		int k;
		int in_pool = 0;
		if(seat == 0) {
			if(!td_player.spawned || !td_player.alive)
				continue;
			fx = (int)floorf(td_player.body.pos.x);
			fy = (int)floorf(td_player.body.pos.y);
			fz = (int)floorf(td_player.body.pos.z + 2.25f);
		} else {
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat])
				continue;
			fx = (int)floorf(td_seat_pos[seat][0]);
			fy = (int)floorf(td_seat_pos[seat][1]);
			fz = (int)floorf(td_seat_pos[seat][2] + 2.25f);
		}
		for(k = 0; k < pool_n; ++k) {
			if(pool_x[k] != fx || pool_y[k] != fy)
				continue;
			if(pool_z[k] != fz && pool_z[k] != fz + 1)
				continue;
			in_pool = 1;
			break;
		}
		if(in_pool)
			td_acid_hurt(seat, pos);
	}
	smoke_at[2] = (float)z - 0.35f;
	td_boss_smoke(bed + 1, SMOKE_STYLE_GROUND, smoke_at, 2,
	              0x5A, 0xFF, 0x3C, 0xE8,
	              (unsigned)(TD_ACID_MELT * 10.0), 8);
	{
		int k;
		for(k = 0; k < pool_n; ++k) {
			const double at = td_world_time + TD_ACID_MELT
			    + (double)laid * TD_ACID_CRUMBLE;
			++laid;
			if(pool_z[k] >= 62) {
				const unsigned was = libvxl_map_get(&td_world, pool_x[k],
				                                    pool_y[k], pool_z[k]);
				int r;
				int booked = 0;
				for(r = 0; r < td_acid_restores_n; ++r) {
					if(td_acid_restores[r].x != pool_x[k]
					   || td_acid_restores[r].y != pool_y[k]
					   || td_acid_restores[r].z != pool_z[k])
						continue;
					if(at > td_acid_restores[r].at)
						td_acid_restores[r].at = at;
					booked = 1;
					break;
				}
				/* a second pool over its own paint keeps the first
				   booking - the true colour was already sent */
				if(!booked && was != (0x7F000000u | TD_ACID_COLOUR)
				   && td_acid_restores_n < TD_ACID_RESTORES) {
					td_acid_restore* r =
					    &td_acid_restores[td_acid_restores_n];
					r->x = pool_x[k];
					r->y = pool_y[k];
					r->z = pool_z[k];
					r->at = at;
					r->colour = was;
					++td_acid_restores_n;
				}
			} else if(td_acid_melts_n < TD_ACID_MELTS) {
				td_acid_melt* m = &td_acid_melts[td_acid_melts_n];
				m->x = pool_x[k];
				m->y = pool_y[k];
				m->z = pool_z[k];
				m->at = at;
				++td_acid_melts_n;
			} else {
				/* the list full: the oldest booking gives way */
				memmove(&td_acid_melts[0], &td_acid_melts[1],
				        sizeof(td_acid_melt) * (size_t)(TD_ACID_MELTS - 1));
				td_acid_melts[TD_ACID_MELTS - 1].x = pool_x[k];
				td_acid_melts[TD_ACID_MELTS - 1].y = pool_y[k];
				td_acid_melts[TD_ACID_MELTS - 1].z = pool_z[k];
				td_acid_melts[TD_ACID_MELTS - 1].at = at;
			}
			td_acid_cell_painted(pool_x[k], pool_y[k], pool_z[k], TD_ACID_COLOUR);
		}
	}
}

/* The paint's own clock: the bolts come due and burst, the melts come
   due a cell a pass of the tick - the block leaves by the acid's own
   hand, the map edit told to the march and the loading clients the
   way any dig is - the bedrock's own face comes back the same
   cadence, and the beat burns whoever stands their ground inside the
   paint, a melt gone past its clock biting nobody. */
static void td_acid_tick(double now) {
	int i;
	int seat;
	for(i = 0; i < TD_ACID_SPITS; ++i)
		if(td_acid_spits[i].used && now >= td_acid_spits[i].at) {
			td_acid_spits[i].used = 0;
			td_acid_explode(td_acid_spits[i].pos);
		}
	for(i = 0; i < td_acid_melts_n; ) {
		const td_acid_melt* m = &td_acid_melts[i];
		if(now < m->at) {
			++i;
			continue;
		}
		if(td_horde_solid(m->x, m->y, m->z) && m->z < 62
		   && !td_core_column_cell(m->x, m->y, m->z)
		   && !td_core_zone_cell(m->x, m->y, m->z)) {
			unsigned char buf[1 + 1 + 1 + 12];
			buf[0] = PACKET_BLOCKACTION_ID;
			buf[1] = TD_ACID_PAINTER;
			buf[2] = TD_DESTROY_BLOCK;
			td_put_u32le(buf + 3, (uint32_t)m->x);
			td_put_u32le(buf + 7, (uint32_t)m->y);
			td_put_u32le(buf + 11, (uint32_t)m->z);
			td_send_raw(buf, sizeof(buf));
			if(td_world_valid && m->x >= 0 && m->x < td_world_w
			   && m->y >= 0 && m->y < td_world_h && m->z >= 0
			   && m->z < td_world_d)
				libvxl_map_setair(&td_world, m->x, m->y, m->z);
			td_horde_map_edit(m->x, m->y, m->z, 0);
		}
		memmove(&td_acid_melts[i], &td_acid_melts[i + 1],
		        sizeof(td_acid_melt)
		            * (size_t)(td_acid_melts_n - 1 - i));
		--td_acid_melts_n;
	}
	for(i = 0; i < td_acid_restores_n; ) {
		const td_acid_restore* r = &td_acid_restores[i];
		if(now < r->at) {
			++i;
			continue;
		}
		if(td_world_valid && r->x >= 0 && r->x < td_world_w
		   && r->y >= 0 && r->y < td_world_h && r->z >= 0
		   && r->z < td_world_d && td_horde_solid(r->x, r->y, r->z)
		   && libvxl_map_get(&td_world, r->x, r->y, r->z)
		          == (0x7F000000u | TD_ACID_COLOUR)) {
			libvxl_map_set(&td_world, r->x, r->y, r->z, r->colour);
			td_acid_colour_said(r->colour);
			td_acid_cell_painted(r->x, r->y, r->z, r->colour);
		}
		memmove(&td_acid_restores[i], &td_acid_restores[i + 1],
		        sizeof(td_acid_restore)
		            * (size_t)(td_acid_restores_n - 1 - i));
		--td_acid_restores_n;
	}
	if(now < td_acid_beat_at)
		return;
	td_acid_beat_at = now + TD_ACID_BEAT;
	for(seat = 0; seat < TD_COOP_MAX; ++seat) {
		int fx, fy, fz;
		int k;
		int in_pool = 0;
		if(seat == 0) {
			if(!td_player.spawned || !td_player.alive)
				continue;
			fx = (int)floorf(td_player.body.pos.x);
			fy = (int)floorf(td_player.body.pos.y);
			fz = (int)floorf(td_player.body.pos.z + 2.25f);
		} else {
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat])
				continue;
			fx = (int)floorf(td_seat_pos[seat][0]);
			fy = (int)floorf(td_seat_pos[seat][1]);
			fz = (int)floorf(td_seat_pos[seat][2] + 2.25f);
		}
		for(k = 0; k < td_acid_melts_n && !in_pool; ++k) {
			const td_acid_melt* m = &td_acid_melts[k];
			if(now >= m->at)
				continue;
			if(m->x != fx || m->y != fy)
				continue;
			if(m->z != fz && m->z != fz + 1)
				continue;
			in_pool = 1;
		}
		for(k = 0; k < td_acid_restores_n && !in_pool; ++k) {
			const td_acid_restore* r = &td_acid_restores[k];
			if(now >= r->at)
				continue;
			if(r->x != fx || r->y != fy)
				continue;
			if(r->z != fz && r->z != fz + 1)
				continue;
			in_pool = 1;
		}
		if(in_pool) {
			float at[3];
			if(seat == 0) {
				at[0] = td_player.body.pos.x;
				at[1] = td_player.body.pos.y;
				at[2] = td_player.body.pos.z;
			} else {
				at[0] = td_seat_pos[seat][0];
				at[1] = td_seat_pos[seat][1];
				at[2] = td_seat_pos[seat][2];
			}
			td_acid_hurt(seat, at);
		}
	}
}

/* The arc the ball's own bolt flies: one bell, one calculation, the
   source's own mortar read on the world the walkers walk. The bolt is
   the wire's own grenade word at a face no slot holds - the client
   flies it and bursts it - and the burst's hurt stays this port's own
   silence, the hand's own grenades' own way for now. */
static int td_boss_arc(float* from, const float* aim, float* at_pos,
                       float* vel, float* rode) {
	const float sx = aim[0] - from[0];
	const float sy = aim[1] - from[1];
	const float sz = aim[2] - from[2];
	const float sd = sqrtf(sx * sx + sy * sy + sz * sz);
	const float want = TD_BOSS_RADIUS + 0.75f;
	const float reach = sd > 1.0f ? sd - 1.0f : 0.0f;
	const int depth = td_world_valid ? td_world_d : 64;
	float av[3];
	float flight;
	float dx, dy, d;
	int touched = 0;
	int tick;
	if(sd > 0.01f && reach >= want) {
		from[0] += sx / sd * want;
		from[1] += sy / sd * want;
		from[2] += sz / sd * want;
	} else {
		from[2] -= want;
	}
	dx = aim[0] - from[0];
	dy = aim[1] - from[1];
	d = sqrtf(dx * dx + dy * dy);
	flight = d / 10.0f;
	if(flight < TD_BOSS_SPIT_MIN_FLIGHT)
		flight = TD_BOSS_SPIT_MIN_FLIGHT;
	if(flight > TD_BOSS_SPIT_MAX_FLIGHT)
		flight = TD_BOSS_SPIT_MAX_FLIGHT;
	vel[0] = (aim[0] - from[0]) / (flight * TD_BOSS_NADE_UNITS);
	vel[1] = (aim[1] - from[1]) / (flight * TD_BOSS_NADE_UNITS);
	vel[2] = (aim[2] - from[2]) / (flight * TD_BOSS_NADE_UNITS) - 0.5f * flight;
	at_pos[0] = from[0];
	at_pos[1] = from[1];
	at_pos[2] = from[2];
	av[0] = vel[0];
	av[1] = vel[1];
	av[2] = vel[2];
	*rode = flight;
	for(tick = 1; tick <= 240; ++tick) {
		const float left = flight - (float)(tick - 1) * TD_BOSS_NADE_TICK;
		float last[3];
		if(left <= 0.0f)
			break;
		last[0] = at_pos[0];
		last[1] = at_pos[1];
		last[2] = at_pos[2];
		av[2] += TD_BOSS_NADE_TICK;
		at_pos[0] += av[0] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		at_pos[1] += av[1] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		at_pos[2] += av[2] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		if(td_horde_solid((int)floorf(at_pos[0]), (int)floorf(at_pos[1]),
		                  (int)floorf(at_pos[2]))) {
			at_pos[0] = last[0];
			at_pos[1] = last[1];
			at_pos[2] = last[2];
			*rode = (float)tick * TD_BOSS_NADE_TICK;
			touched = 1;
			break;
		}
	}
	if(!touched) {
		const int gx = (int)floorf(at_pos[0]);
		const int gy = (int)floorf(at_pos[1]);
		int gz = (int)floorf(at_pos[2]) + 1;
		while(gz < depth && !td_horde_solid(gx, gy, gz))
			++gz;
		if(gz >= depth)
			return 0;
		at_pos[2] = (float)gz;
	}
	if(at_pos[0] < 0.0f || at_pos[0] > 512.0f || at_pos[1] < 0.0f
	   || at_pos[1] > 512.0f || at_pos[2] < 0.0f || at_pos[2] > 63.0f)
		return 0;
	return 1;
}

/* One acid bolt on the spitter's own arc: no hand owns it, and the
   wire names a face no slot holds, so the client draws the spitball
   whatever the wave holds. */
static void td_boss_spit(const float* from, const float* aim) {
	float start[3];
	float at_pos[3];
	float vel[3];
	float rode;
	unsigned char buf[1 + 1 + 4 + 12 + 12];
	start[0] = from[0];
	start[1] = from[1];
	start[2] = from[2];
	if(!td_boss_arc(start, aim, at_pos, vel, &rode))
		return;
	/* the client flies the fuse; the server books the landing the
	   burst owes it, the whole pool the paint lays at it */
	td_acid_spit_book(at_pos, td_world_time + (double)rode);
	buf[0] = PACKET_GRENADE_ID;
	buf[1] = TD_BOSS_BOLT_THROWER;
	td_put_f32le(buf + 2, rode);
	td_put_vec3(buf + 6, start[0], start[1], start[2]);
	td_put_vec3(buf + 18, vel[0], vel[1], vel[2]);
	td_send_raw(buf, sizeof(buf));
}

/* The spitter's own arc: no hide to clear, the breath leaves the
   head itself, and the flight is the source's own - solved onto the
   ground the aim stands on, the pace the tuning rides at, a wall met
   along the way taking the landing where it stands, and a flight
   that met no world at all served the top of the solid under it,
   for no pool holds in the open sky. The reading written home is
   the landing's own fall from the aim it was owed. */
static void td_spitter_arc(const float* from, const float* aim,
                           float* at_pos, float* vel, float* rode,
                           float* off) {
	const float pace = TD_SPIT_SPEED > 1.0f ? TD_SPIT_SPEED : 1.0f;
	const int depth = td_world_valid ? td_world_d : 64;
	float av[3];
	float flight;
	float dx, dy, d;
	int touched = 0;
	int tick;
	dx = aim[0] - from[0];
	dy = aim[1] - from[1];
	d = sqrtf(dx * dx + dy * dy);
	flight = d / pace;
	if(flight < TD_BOSS_SPIT_MIN_FLIGHT)
		flight = TD_BOSS_SPIT_MIN_FLIGHT;
	if(flight > TD_BOSS_SPIT_MAX_FLIGHT)
		flight = TD_BOSS_SPIT_MAX_FLIGHT;
	vel[0] = (aim[0] - from[0]) / (flight * TD_BOSS_NADE_UNITS);
	vel[1] = (aim[1] - from[1]) / (flight * TD_BOSS_NADE_UNITS);
	vel[2] = (aim[2] - from[2]) / (flight * TD_BOSS_NADE_UNITS) - 0.5f * flight;
	at_pos[0] = from[0];
	at_pos[1] = from[1];
	at_pos[2] = from[2];
	av[0] = vel[0];
	av[1] = vel[1];
	av[2] = vel[2];
	*rode = flight;
	for(tick = 1; tick <= 240; ++tick) {
		const float left = flight - (float)(tick - 1) * TD_BOSS_NADE_TICK;
		float last[3];
		if(left <= 0.0f)
			break;
		last[0] = at_pos[0];
		last[1] = at_pos[1];
		last[2] = at_pos[2];
		av[2] += TD_BOSS_NADE_TICK;
		at_pos[0] += av[0] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		at_pos[1] += av[1] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		at_pos[2] += av[2] * TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
		if(td_horde_solid((int)floorf(at_pos[0]), (int)floorf(at_pos[1]),
		                  (int)floorf(at_pos[2]))) {
			at_pos[0] = last[0];
			at_pos[1] = last[1];
			at_pos[2] = last[2];
			*rode = (float)tick * TD_BOSS_NADE_TICK;
			touched = 1;
			break;
		}
	}
	if(!touched) {
		/* a flight that met no world was aimed at a body mid leap:
		   the column under it answers and the top of its solid
		   takes the landing the arc just missed by a stride */
		const int gx = (int)floorf(at_pos[0]);
		const int gy = (int)floorf(at_pos[1]);
		int gz = (int)floorf(at_pos[2]) + 1;
		while(gz < depth && !td_horde_solid(gx, gy, gz))
			++gz;
		if(gz < depth)
			at_pos[2] = (float)gz;
	}
	{
		const float ox = at_pos[0] - aim[0];
		const float oy = at_pos[1] - aim[1];
		const float oz = at_pos[2] - aim[2];
		*off = sqrtf(ox * ox + oy * oy + oz * oz);
	}
}

/* The healer's work, at the pool's own beat: every walker standing in
   its reach wears a bed of pale blue at its feet, thinned inside a
   blink and kept fresh while the healer holds its ground, and the
   walker worst hurt among them is mended by the pace of a second
   level sentry each beat - the same gun everyone buys, the same word
   of it, tuned with it. A healer mends no healer of its own standing,
   that two of them read each other whole. */
static double td_heal_beat_at = 0.0;
static int td_heal_bed_next = 0;

static void td_healer_tick(double now) {
	int any_healer = 0;
	int k;
	if(now < td_heal_beat_at)
		return;
	td_heal_beat_at = now + TD_HEAL_BEAT;
	for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
		const td_zombie* h = &td_zombies[k];
		if(h->used && h->alive && h->special == TD_SPECIAL_HEALER) {
			any_healer = 1;
			break;
		}
	}
	if(!any_healer)
		return;
	{
		const float reach2 = TD_HEALER_REACH * TD_HEALER_REACH;
		const int mend = (int)((double)td_turret_damage[1]
		                       / td_turret_interval[1] * TD_HEAL_BEAT);
		for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
			td_zombie* h = &td_zombies[k];
			td_zombie* worst = NULL;
			int q;
			if(!h->used || !h->alive || h->special != TD_SPECIAL_HEALER)
				continue;
			for(q = 0; q < TD_ZOMBIE_MAX; ++q) {
				td_zombie* w = &td_zombies[q];
				float dx, dy;
				float at[3];
				if(!w->used || !w->alive)
					continue;
				dx = w->body.pos.x - h->body.pos.x;
				dy = w->body.pos.y - h->body.pos.y;
				if(dx * dx + dy * dy > reach2)
					continue;
				/* the bed of pale blue at its feet, thinned inside a
				   blink and kept fresh while the healer holds */
				at[0] = floorf(w->body.pos.x) + 0.5f;
				at[1] = floorf(w->body.pos.y) + 0.5f;
				at[2] = floorf(w->body.pos.z + 2.25F) + 0.65f;
				/* the bed is a picture and nothing more: it is said
				   plainly, so a crowd of walkers under a healer's
				   light cannot flood the wire with pictures */
				td_boss_smoke_plain(TD_HEAL_BED_FIRST + td_heal_bed_next,
				                    SMOKE_STYLE_GROUND, at, 1,
				                    TD_HEAL_RED, TD_HEAL_GREEN, TD_HEAL_BLUE,
				                    0xE8, 5, 3);
				td_heal_bed_next = (td_heal_bed_next + 1) % TD_HEAL_BEDS;
				/* the pick reads no healer standing: a mender never
				   mends a mender, itself or another */
				if(w->special == TD_SPECIAL_HEALER)
					continue;
				if(!worst || w->hp < worst->hp)
					worst = w;
			}
			if(worst && worst->hp < 100 && mend > 0)
				td_hurt_zombie(worst,
				               worst->hp + mend > 100 ? 100 : worst->hp + mend,
				               TD_KILL_FALL,
				               /* a mender's own hand: nobody's fall */
				               -1);
		}
	}
}

/* The breath of the spitter: one person picked from the band each
   bell, the plume a second before the bolt flies, and the arc and
   the pool the only weapons it carries. The aim is the ground the
   person stands on, not the head the ring reads - a burst solved
   onto the head pops in the open air beside them, and the pool
   paints nothing. The clock ran out with nobody in the band: the
   breath it owed keeps its plume unlit, and the warning is rearmed
   that the window to come lights its own. */
static void td_spitter_tick(td_zombie* z) {
	const double now = td_world_time;
	float aim[3];
	float src[3];
	float at_pos[3];
	float vel[3];
	float rode;
	float off;
	float pos[3];
	float d;

	if(z->special != TD_SPECIAL_SPITTER)
		return;
	/* a second before the breath blows: bright green particles off
	   the head, that a spit about to fly is announced before it
	   leaves. Only a person in the band lights it. */
	if(!z->spit_warned && now >= z->next_spit - 1.0
	   && now < z->next_spit
	   && td_spitter_nearest(z, pos, &d, (float)TD_SPIT_RANGE)
	   && d >= (float)TD_SPIT_MIN) {
		float at[3];
		z->spit_warned = 1;
		at[0] = z->body.pos.x;
		at[1] = z->body.pos.y;
		at[2] = z->body.pos.z + 0.5f;
		td_boss_smoke(0, SMOKE_STYLE_SPRAY, at, 1,
		              0x00, 0xFF, 0x00, 0xFF, 10, 3);
	}
	if(now < z->next_spit)
		return;
	if(!td_spitter_nearest(z, pos, &d, (float)TD_SPIT_RANGE)
	   || d < (float)TD_SPIT_MIN) {
		z->spit_warned = 0;
		return;
	}
	/* the arc is owed the ground the person stands on, not the head
	   the ring reads: a burst solved onto the head pops in the open
	   air beside them, and the pool paints nothing. The source reads
	   the place a half second back; this port owes no history and
	   reads the place as it stands. */
	aim[0] = pos[0];
	aim[1] = pos[1];
	aim[2] = (float)((int)floorf(pos[2] + 2.25f) + 1.5f);
	src[0] = z->body.pos.x;
	src[1] = z->body.pos.y;
	src[2] = z->body.pos.z + 0.4f;
	td_spitter_arc(src, aim, at_pos, vel, &rode, &off);
	z->spit_off = off;
	/* the client flies the fuse; the server books the landing the
	   burst owes it, the whole pool the paint lays at it */
	td_acid_spit_book(at_pos, now + (double)rode);
	{
		unsigned char buf[1 + 1 + 4 + 12 + 12];
		buf[0] = PACKET_GRENADE_ID;
		buf[1] = TD_BOSS_BOLT_THROWER; /* a face no slot holds: the
		                                 client draws the spitball */
		td_put_f32le(buf + 2, rode);
		td_put_vec3(buf + 6, src[0], src[1], src[2]);
		td_put_vec3(buf + 18, vel[0], vel[1], vel[2]);
		td_send_raw(buf, sizeof(buf));
	}
	z->next_spit = now + TD_SPIT_EVERY;
	z->spit_warned = 0;
}

/* The coil between the leaper's two flights: a squat held half a
   second at most, the tuning holds its ceiling and the draw falls
   under it - the person earns their beat to read the squat and move
   before the pounce takes them. */
static double td_coil_hold(void) {
	const double draw = (double)(td_rng() % 1000u) / 1000.0;
	const double top = TD_LEAP_HOLD > 0.5
		? (TD_LEAP_HOLD < 1.0 ? TD_LEAP_HOLD : 1.0) : 0.5;
	return 0.5 + (top - 0.5) * draw;
}

/* One flight begins: the leg it stands on, the place it lands, the
   seconds it lasts - and the face turned to the landing, the jump
   that leaves the ground if the ground still holds it. */
static void td_leap_start(td_zombie* z, const float* to, double due,
                          int stage) {
	const float dx = to[0] - z->body.pos.x;
	const float dy = to[1] - z->body.pos.y;
	const float l = sqrtf(dx * dx + dy * dy);
	z->leap_stage = stage;
	z->leap_until = td_world_time + due;
	z->leap_due = due;
	z->leap_to[0] = to[0];
	z->leap_to[1] = to[1];
	z->leap_to[2] = to[2];
	if(l > 1e-3F) {
		z->body.ori.x = dx / l;
		z->body.ori.y = dy / l;
		z->body.ori.z = 0.0F;
	}
	if(!z->body.airborne)
		z->input.jump = 1;
}

/* The flight steers itself whole: every tick its own line and its own
   speed, the share of what it still owes - and a lift at the takeoff
   that thins on the way, so the road reads as an arc in the air,
   never a random throw. The pounce is a homing one: the person the
   coil sprang at keeps their feet while the flight is in the air, so
   the pounce reads its person every tick of its flight and flies at
   where they stand; the perch flight keeps its fixed landing, for a
   perch is a place, and the person is not. */
static void td_leap_fly(td_zombie* z) {
	const double now = td_world_time;
	const double left = z->leap_until - now;
	const double gone = z->leap_due - left;
	if(left <= 0.0 || (!z->body.airborne && gone > 0.1)) {
		/* the touchdown, or the ground that never let it go: the
		   perch coil stands next, or the chase walks on again */
		z->body.vel.x = 0.0f;
		z->body.vel.y = 0.0f;
		z->body.vel.z = 0.0f;
		if(z->leap_stage == 1) {
			z->leap_stage = 2;
			z->leap_until = now + td_coil_hold();
		} else {
			z->leap_stage = 0;
			z->leap_ready = now + TD_LEAP_EVERY;
		}
		return;
	}
	if(z->leap_stage == 3) {
		float pos[3];
		if(td_person_pos(td_hunt_focus, pos)) {
			z->leap_to[0] = pos[0];
			z->leap_to[1] = pos[1];
			z->leap_to[2] = pos[2];
		}
	}
	{
		double hold = left;
		float inv;
		if(hold < 0.02)
			hold = 0.02;
		inv = 32.0f * (float)hold;
		z->input.mf = 0;
		z->input.mb = 0;
		z->input.ml = 0;
		z->input.mr = 0;
		z->input.jump = 0;
		z->input.crouch = 0;
		z->input.sneak = 0;
		z->input.sprint = 0;
		z->body.vel.x = (z->leap_to[0] - z->body.pos.x) / inv;
		z->body.vel.y = (z->leap_to[1] - z->body.pos.y) / inv;
		z->body.vel.z = (z->leap_to[2] - z->body.pos.z) / inv
			- TD_LEAP_LIFT * (float)hold;
	}
}

/* The leap pattern a hunting leaper rides: the flight out to a perch
   that stands above the person, the coil upon it that signals the
   pounce is coming, and the pounce itself, an arc at where the person
   is going. Every phase is visible - the perch is plain to see, the
   coil plainer in its squat, and both give the hunted their beat to
   move - and the takeoffs announce themselves by a dark red puff at
   the feet. */
static void td_leap_tick(td_zombie* z, const float* pos, const float* vel) {
	const double now = td_world_time;
	float sdx, sdy, sd;

	/* the flights steer themselves */
	if(z->leap_stage == 1 || z->leap_stage == 3)
		return;
	if(z->leap_stage == 2) {
		/* the coil: it squats its ground, the person given their beat
		   to read it, and the spring takes the line to where the
		   person is going, not where they stand */
		float px, py;
		float to[3];
		double due;
		float lead;
		z->input.mf = 0;
		z->input.mb = 0;
		z->input.ml = 0;
		z->input.mr = 0;
		z->input.jump = 0;
		z->input.sneak = 0;
		z->input.sprint = 0;
		z->input.crouch = 1;
		sdx = pos[0] - z->body.pos.x;
		sdy = pos[1] - z->body.pos.y;
		sd = sqrtf(sdx * sdx + sdy * sdy);
		if(sd > 1e-3F) {
			z->body.ori.x = sdx / sd;
			z->body.ori.y = sdy / sd;
			z->body.ori.z = 0.0F;
		}
		if(now < z->leap_until)
			return;
		due = (double)sd / 20.0;
		if(due < 0.4)
			due = 0.4;
		if(due > 1.5)
			due = 1.5;
		lead = (float)due * 0.7f;
		px = floorf(pos[0] + vel[0] * 32.0f * lead);
		py = floorf(pos[1] + vel[1] * 32.0f * lead);
		/* the pounce lands where the person stands, at the height
		   they stand at: the coil aims the flight at the person, and
		   the flight itself homes in on them below */
		to[0] = px + 0.5f;
		to[1] = py + 0.5f;
		to[2] = pos[2];
		if(px < 1.0f || py < 1.0f || px > 510.0f || py > 510.0f) {
			to[0] = pos[0];
			to[1] = pos[1];
		}
		td_leap_start(z, to, due, 3);
		{
			float at[3];
			at[0] = z->body.pos.x;
			at[1] = z->body.pos.y;
			at[2] = z->body.pos.z + 0.6f;
			td_boss_smoke(0, SMOKE_STYLE_GROUND, at, 2,
			              0x80, 0x10, 0x10, 0x70, 3, 2);
		}
		return;
	}
	/* the chase asks for its perch: no arc while the cooldown stands,
	   no arc in the air, and the person closer than half a perch
	   earns the coil at once, sprung from the ground */
	if(now < z->leap_ready || z->body.airborne)
		return;
	sdx = pos[0] - z->body.pos.x;
	sdy = pos[1] - z->body.pos.y;
	sd = sqrtf(sdx * sdx + sdy * sdy);
	if(sd < (float)TD_LEAP_PERCH * 0.5f) {
		z->leap_stage = 2;
		z->leap_until = now + td_coil_hold();
		return;
	}
	/* the range of the pattern: the chase walks the map until the
	   person stands about this many blocks off, and only then do the
	   two flights begin */
	if(sd > (float)TD_LEAP_COUNTRY)
		return;
	{
		/* the perch ring: a ledge a rise above the person's own
		   ground, a perch out around them, its own side preferred */
		const int px = (int)floorf(pos[0]);
		const int py = (int)floorf(pos[1]);
		const int stand = td_horde_ground(px, py);
		int best_x = -1, best_y = 0, best_z = stand;
		double best = 0.0;
		int a;
		for(a = 0; a < 24; ++a) {
			const double ang = (double)a * (2.0 * 3.141592653589793 / 24.0);
			const int qx = px + (int)((cos(ang) >= 0.0 ? 0.5 : -0.5)
			                          + cos(ang) * (double)TD_LEAP_PERCH);
			const int qy = py + (int)((sin(ang) >= 0.0 ? 0.5 : -0.5)
			                          + sin(ang) * (double)TD_LEAP_PERCH);
			const int qz = td_horde_ground(qx, qy);
			double side;
			double score;
			if(qx < 1 || qy < 1 || qx > 510 || qy > 510)
				continue;
			if(qz > stand - TD_PERCH_RISE)
				continue;   /* no ledge there */
			side = (double)(qx - px) * (z->body.pos.x - pos[0])
			     + (double)(qy - py) * (z->body.pos.y - pos[1]);
			score = (double)(stand - qz) + (side > 0.0 ? 2.0 : 0.0);
			if(score > best) {
				best = score;
				best_x = qx;
				best_y = qy;
				best_z = qz;
			}
		}
		if(best_x >= 0) {
			float to[3];
			double due;
			to[0] = (float)best_x + 0.5f;
			to[1] = (float)best_y + 0.5f;
			to[2] = (float)best_z;
			{
				const float fdx = to[0] - z->body.pos.x;
				const float fdy = to[1] - z->body.pos.y;
				due = sqrt(fdx * fdx + fdy * fdy) / 20.0;
			}
			if(due < 0.8)
				due = 0.8;
			if(due > 2.2)
				due = 2.2;
			td_leap_start(z, to, due, 1);
			{
				float at[3];
				at[0] = z->body.pos.x;
				at[1] = z->body.pos.y;
				at[2] = z->body.pos.z + 0.6f;
				td_boss_smoke(0, SMOKE_STYLE_GROUND, at, 2,
				              0x80, 0x10, 0x10, 0x70, 3, 2);
			}
		}
	}
}

/* A brute placed by a person, not by the wave: it walks and bites
   all the same, yet the wave keeps its ledger without it. Spawned
   where the waves spawn - a site drawn of the pool at random, its
   own floor first and one of its square around, then the next site
   of the pool the same way, until a floor the stand accepts. That
   floor is the one the wave stands its walkers on - never a perch
   over it, never a room under. A testing tool first: names the
   kinds when the word names none. */
static void td_brute_command(int seat, const char* line) {
	char word[16];
	const char* rest = line + 6;
	int kind = -1;
	int k;

	while(*rest == ' ' || *rest == '\t')
		++rest;
	for(k = 0; k < 15 && rest[k]; ++k)
		word[k] = rest[k];
	while(k > 0 && (word[k - 1] == ' ' || word[k - 1] == '\t'))
		--k;
	word[k] = 0;
	for(k = 0; k < TD_SPECIAL_COUNT; ++k) {
		const td_special_tuning* s = &td_specials[k];
		char lowered[16];
		int c;
		for(c = 0; s->name[c] && c < 15; ++c)
			lowered[c] = (s->name[c] >= 'A' && s->name[c] <= 'Z')
				? (char)(s->name[c] - 'A' + 'a') : s->name[c];
		lowered[c] = 0;
		if(strcmp(word, lowered) == 0)
			kind = k;
	}
	if(kind < 0) {
		char text[96];
		int n = 0;
		n += snprintf(text + n, sizeof(text) - (size_t)n, "usage: /brute <");
		for(k = 0; k < TD_SPECIAL_COUNT; ++k) {
			const td_special_tuning* s = &td_specials[k];
			char lowered[16];
			int c;
			for(c = 0; s->name[c] && c < 15; ++c)
				lowered[c] = (s->name[c] >= 'A' && s->name[c] <= 'Z')
					? (char)(s->name[c] - 'A' + 'a') : s->name[c];
			lowered[c] = 0;
			n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%s",
			              k ? (k + 1 < TD_SPECIAL_COUNT ? ", " : " or ")
			                : "",
			              lowered);
		}
		snprintf(text + n, sizeof(text) - (size_t)n, ">");
		td_send_seat_chat(seat, text);
		return;
	}
	if(!td_horde_running()) {
		td_send_seat_chat(seat, "The waves alone stand a brute.");
		return;
	}
	{
		const int pool = td_horde_spawn_pool();
		const unsigned base = pool > 0 ? td_rng() % (unsigned)pool : 0u;
		int sx = 0, sy = 0, sz = -1;
		int j;
		for(j = 0; j < pool && sz < 0; ++j) {
			const int corner = td_horde_ranked_corner(
				(int)((base + (unsigned)j) % (unsigned)pool));
			int x0 = -1, y0 = -1;
			int dx, dy;
			if(!td_horde_corner_anchor(corner, &x0, &y0)
			   && !td_horde_spawn_site(corner, &x0, &y0))
				continue;   /* neither door nor corner */
			for(dx = -2; dx <= 2 && sz < 0; ++dx)
				for(dy = -2; dy <= 2; ++dy) {
					const int f = td_horde_stand_floor(x0 + dx, y0 + dy);
					if(f >= 0) {
						sx = x0 + dx;
						sy = y0 + dy;
						sz = f;
						break;
					}
				}
		}
		if(sz < 0) {
			td_send_seat_chat(seat, "No wave site stands a floor.");
			return;
		}
		{
			td_horde_spawn_at at;
			char text[96];
			char lowered[16];
			int c;
			at.x = sx;
			at.y = sy;
			at.z = sz;
			at.at = td_world_time;
			at.corner = -1;
			td_spawn_zombie(&at, kind, 1);
			for(c = 0; td_specials[kind].name[c] && c < 15; ++c)
				lowered[c] = (td_specials[kind].name[c] >= 'A'
				              && td_specials[kind].name[c] <= 'Z')
					? (char)(td_specials[kind].name[c] - 'A' + 'a')
					: td_specials[kind].name[c];
			lowered[c] = 0;
			snprintf(text, sizeof(text), "The %s stands with the waves.",
			         lowered);
			td_send_seat_chat(seat, text);
		}
	}
}

/* One head the fury threw, booked at the landing its wick arms: the
   burst the client's own show flies, the debt the server keeps on
   its own clock, the oldest slot given up when all are in flight. */
static void td_head_spit_book(const float* pos, double at) {
	int best = -1;
	double oldest = 0.0;
	for(int k = 0; k < TD_BOSS_HEAD_SPITS; ++k) {
		if(!td_head_spits[k].used) {
			best = k;
			break;
		}
		if(best < 0 || td_head_spits[k].at < oldest) {
			oldest = td_head_spits[k].at;
			best = k;
		}
	}
	if(best < 0)
		return;
	td_head_spits[best].used = 1;
	td_head_spits[best].pos[0] = pos[0];
	td_head_spits[best].pos[1] = pos[1];
	td_head_spits[best].pos[2] = pos[2];
	td_head_spits[best].at = at;
}

/* The fury's own throw: a boomer's head on the spitter's own bell, at
   a face no slot holds, its fuse carrying the whole flight and the
   wick both - the client's own grenade bursts its fuse out at zero,
   so the wick rides the fuse too, and both sides burst as one. */
static void td_boss_head(const float* from, const float* aim) {
	float start[3];
	float at_pos[3];
	float vel[3];
	float rode;
	unsigned char buf[1 + 1 + 4 + 12 + 12];
	start[0] = from[0];
	start[1] = from[1];
	start[2] = from[2];
	if(!td_boss_arc(start, aim, at_pos, vel, &rode))
		return;
	td_head_spit_book(at_pos, td_world_time + (double)rode + TD_BOSS_HEAD_ARM);
	buf[0] = PACKET_GRENADE_ID;
	buf[1] = TD_BOSS_HEAD_THROWER;
	td_put_f32le(buf + 2, rode + (float)TD_BOSS_HEAD_ARM);
	td_put_vec3(buf + 6, start[0], start[1], start[2]);
	td_put_vec3(buf + 18, vel[0], vel[1], vel[2]);
	td_send_raw(buf, sizeof(buf));
}

/* The line the burst reads: the source's own walk, one step a voxel
   boundary crossed, off the edge of the world no wall at all. */
static int td_boss_can_see(const float* a, const float* b) {
	const float ax = a[0] - 0.5f, ay = a[1] - 0.5f, az = a[2] - 0.5f;
	const float bx = b[0] - 0.5f, by = b[1] - 0.5f, bz = b[2] - 0.5f;
	int x = (int)floorf(ax), y = (int)floorf(ay), z = (int)floorf(az);
	const int ex = (int)floorf(bx), ey = (int)floorf(by), ez = (int)floorf(bz);
	const float dx = bx - ax, dy = by - ay, dz = bz - az;
	const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
	const float inf = 1e30f;
	float tdx, tdy, tdz, tx, ty, tz;
	int budget, i;
	if(x == ex && y == ey && z == ez)
		return 1;
	tdx = dx != 0.0f ? fabsf(1.0f / dx) : inf;
	tdy = dy != 0.0f ? fabsf(1.0f / dy) : inf;
	tdz = dz != 0.0f ? fabsf(1.0f / dz) : inf;
	tx = dx != 0.0f ? ((dx > 0 ? (float)(x + 1) - ax : ax - (float)x) / fabsf(dx)) : inf;
	ty = dy != 0.0f ? ((dy > 0 ? (float)(y + 1) - ay : ay - (float)y) / fabsf(dy)) : inf;
	tz = dz != 0.0f ? ((dz > 0 ? (float)(z + 1) - az : az - (float)z) / fabsf(dz)) : inf;
	budget = abs(ex - x) + abs(ey - y) + abs(ez - z);
	for(i = 0; i < budget; ++i) {
		if(tx <= ty && tx <= tz) { x += sx; tx += tdx; }
		else if(ty <= tz)       { y += sy; ty += tdy; }
		else                   { z += sz; tz += tdz; }
		if(x < 0 || x >= td_world_w || y < 0 || y >= td_world_h)
			continue;
		if(z < 0)
			continue;
		if(z >= td_world_d)
			return 0;
		if(td_horde_solid(x, y, z))
			return 0;
		if(x == ex && y == ey && z == ez)
			break;
	}
	return 1;
}

/* The blast's own damage, the grenade's own bell: a box of reach
   tested before anything else, a wall between stopping all of it,
   and the fall alone with the distance. */
static float td_blast_at(const float* blast, const float* who, float scale,
                        float reach_scale) {
	const float dx = who[0] - blast[0];
	const float dy = who[1] - blast[1];
	const float dz = who[2] - blast[2];
	const float cutoff = TD_BOSS_BLAST_CUTOFF * scale * reach_scale;
	if(fabsf(dx) >= cutoff || fabsf(dy) >= cutoff || fabsf(dz) >= cutoff)
		return 0.0f;
	if(!td_boss_can_see(blast, who))
		return 0.0f;
	{
		const float v = dx * dx + dy * dy + dz * dz;
		float dmg;
		if(v == 0.0f)
			return 100.0f;
		dmg = TD_BOSS_BLAST_K * scale / v;
		/* the burst's own bite is held whole: a body at the burst's
		   own centre takes a hundred, and no body takes a number
		   that cannot fit a hide's own count */
		if(!td_is_finite_float(dmg) || dmg > 100.0f)
			dmg = 100.0f;
		return dmg;
	}
}

/* the burst the whole room shares, the grenade's own reach held
   whole; the rocket's narrower word is spoken where the round pays */
static float td_boss_blast(const float* blast, const float* who, float scale) {
	return td_blast_at(blast, who, scale, 1.0f);
}

/* The burst's own bite on one body, the fall alone credited on the
   wire's own book - no hand owns the head, a body it takes leaves
   only the ragdoll's own fall behind. */
static void td_blast_hurt(int seat, int dmg, const float* at) {
	if(dmg <= 0)
		return;
	if(seat == 0) {
		if(td_player.spawned && td_player.alive)
			td_set_player_hp(td_player.hp - dmg, TD_KILL_FALL,
			                 at[0], at[1], at[2]);
		return;
	}
	if(!td_seats[seat] || !td_seat_alive[seat])
		return;
	td_seat_hp[seat] -= dmg;
	if(td_seat_hp[seat] <= 0) {
		unsigned char kill[5];
		td_seat_alive[seat] = 0;
		td_seat_hp[seat] = 0;
		kill[0] = PACKET_KILLACTION_ID;
		kill[1] = (unsigned char)seat;
		kill[2] = 0;
		kill[3] = TD_KILL_FALL;
		kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
		td_send_raw(kill, sizeof(kill));
		td_flush();
	} else {
		unsigned char buf[1 + 1 + 1 + 12];
		buf[0] = PACKET_SETHP_ID;
		buf[1] = (unsigned char)td_seat_hp[seat];
		buf[2] = 1;
		td_put_vec3(buf + 3, at[0], at[1], at[2]);
		td_send_seat(seat, buf, sizeof(buf));
	}
}

/* ------------------------------------------------------------------ */
/* the boomer: the round it owns, the wick it walks                     */
/* ------------------------------------------------------------------ */

/* The rounds the boomers own: a wave in every TD_BOOMER_WAVE_EVERY from
   the first, built of their kind alone, and thinned to the scale the
   tuning stands for what it walks. The word is given between the
   waves, while the coming one is still waiting. */
static int td_boomer_wave(int wave) {
	return wave >= TD_BOOMER_WAVE_FIRST
	       && (wave - TD_BOOMER_WAVE_FIRST) % TD_BOOMER_WAVE_EVERY == 0;
}

/* The wick and its blink: unlit, it lights at a person inside its
   arm's reach, a wall it has pressed against past the stuck's own
   patience, or the core underfoot; lit, it counts down on its own clock
   and bursts at the end of the count. The blink rides a beat that
   quickens as the wick shortens, the shade flipping between a colour
   and its dim mate, plain red once the last stretch begins. (The
   source carries the count on an ESP mark that pulses the head itself
   at the beat; the extensions this port rides carry no mark on the
   wire, so the smoke alone reports the count - a bed at its feet and a
   column of its own colour rising off its head at every beat.) */
static void td_boomer_tick(td_zombie* z) {
	const double now = td_world_time;
	const int cx = (int)floorf(z->body.pos.x);
	const int cy = (int)floorf(z->body.pos.y);
	const int fz = (int)floorf(z->body.pos.z + 2.25F);
	int seat;
	if(z->special != TD_SPECIAL_BOOMER)
		return;
	if(z->bomb_at < 0.0) {
		/* the unlit wick: a person in its reach, a wall it has
		   pressed against, or the core underfoot light it */
		int met = 0;
		if(td_player.spawned && td_player.alive) {
			const float dx = td_player.body.pos.x - z->body.pos.x;
			const float dy = td_player.body.pos.y - z->body.pos.y;
			if(dx * dx + dy * dy
			   <= (float)TD_BOOMER_ARM * (float)TD_BOOMER_ARM)
				met = 1;
		}
		for(seat = 1; !met && seat < TD_COOP_MAX; ++seat) {
			float dx, dy;
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat])
				continue;
			dx = td_seat_pos[seat][0] - z->body.pos.x;
			dy = td_seat_pos[seat][1] - z->body.pos.y;
			if(dx * dx + dy * dy
			   <= (float)TD_BOOMER_ARM * (float)TD_BOOMER_ARM)
				met = 1;
		}
		{
			const int pinned = z->stuck_at >= 0.0
			                   && now - z->stuck_at >= TD_BOOMER_STUCK;
			if(met || pinned || td_zombie_at_core(cx, cy, fz)) {
				z->bomb_at = now + TD_BOOMER_FUSE;
				z->bomb_beat_at = now;
				z->bomb_red = 1;
			}
		}
		return;
	}
	if(now >= z->bomb_at) {
		/* the burst: it ends on its own clock, and the fall reports
		   the rest */
		td_kill_zombie(z, -1, TD_KILL_GRENADE);
		return;
	}
	if(now >= z->bomb_beat_at) {
		/* the blink, on a beat that quickens as the wick shortens */
		const double rest = z->bomb_at - now;
		const double floor_of_fuse =
			TD_BOOMER_FUSE > 0.1 ? TD_BOOMER_FUSE : 0.1;
		double beat = rest * 0.5 / floor_of_fuse;
		const int red = rest <= TD_BOOMER_RED_LEAD;
		unsigned shade_r, shade_g, shade_b;
		float at[3];
		if(beat < 0.12)
			beat = 0.12;
		z->bomb_beat_at = now + beat;
		z->bomb_red = !z->bomb_red;
		if(red) {
			shade_r = z->bomb_red ? 0xFFu : 0x8Fu;
			shade_g = z->bomb_red ? 0x20u : 0x10u;
			shade_b = z->bomb_red ? 0x20u : 0x10u;
		} else {
			shade_r = z->bomb_red ? 0xE0u : 0x7Au;
			shade_g = z->bomb_red ? 0x60u : 0x30u;
			shade_b = 0x00u;
		}
		/* the bed at its feet stays, thicker than before, and a
		   column of its own colour rises off its head at every
		   beat: the beats themselves quicken as the wick goes, so
		   the plume pulses the count */
		at[0] = z->body.pos.x;
		at[1] = z->body.pos.y;
		at[2] = z->body.pos.z + 0.5f;
		td_boss_smoke(0, SMOKE_STYLE_GROUND, at, 2,
		              shade_r, shade_g, shade_b, 0x70, 2, 1);
		td_boss_smoke(1, SMOKE_STYLE_COLUMN, at, 1,
		              shade_r, shade_g, shade_b, 0xC0, 15, 5);
		/* the mark the walker carries pulses its shade: the same
		   blink the bed and the column draw, the silhouette's own
		   colour flipping at the wick's count */
		td_send_mark(z->id,
		             (shade_r << 16) | (shade_g << 8) | shade_b,
		             1u | 4u);
	}
}

/* The burst itself: the dig, a hole two blocks each way and four high,
   brooked by nothing, the core's own column and its ground kept whole
   against it; the bite, the grenade's own blast - the same box of
   reach, the same fall with distance, the same wall between - each
   body it sees paying the grenade's own toll, zombie side and people
   alike, and a boomer caught in a boomer's burst going with it, the
   chain ending where the sight lines no longer read; the core, when
   the burst reaches its ground; and the announcement, the rocket's
   own burst, the wide orange cloud the client paints at a stroke. */
static void td_boom_blast_one(td_zombie* z) {
	const float bpos[3] = { z->body.pos.x, z->body.pos.y, z->body.pos.z };
	const int bx = (int)floorf(bpos[0]);
	const int by = (int)floorf(bpos[1]);
	const int bz = (int)floorf(bpos[2]);
	int dx, dy, dz, k, seat;
	float at[3];
	for(dx = -2; dx <= 2; ++dx)
		for(dy = -2; dy <= 2; ++dy)
			for(dz = -3; dz <= 0; ++dz) {
				const int X = bx + dx;
				const int Y = by + dy;
				const int Z = bz + dz;
				unsigned char buf[1 + 1 + 1 + 12];
				if(!td_world_valid || X < 0 || X >= td_world_w
				   || Y < 0 || Y >= td_world_h || Z < 0
				   || Z >= td_world_d)
					continue;
				if(Z >= 62) /* the bedrock never travels on the wire */
					continue;
				if(td_core_column_cell(X, Y, Z)
				   || td_core_zone_cell(X, Y, Z))
					continue;
				if(!td_horde_solid(X, Y, Z))
					continue;
				buf[0] = PACKET_BLOCKACTION_ID;
				buf[1] = (unsigned char)z->id;
				buf[2] = TD_DESTROY_BLOCK;
				td_put_u32le(buf + 3, (uint32_t)X);
				td_put_u32le(buf + 7, (uint32_t)Y);
				td_put_u32le(buf + 11, (uint32_t)Z);
				td_send_raw(buf, sizeof(buf));
				libvxl_map_setair(&td_world, X, Y, Z);
				td_horde_map_edit(X, Y, Z, 0);
			}
	if(td_player.spawned && td_player.alive) {
		const float who[3] = { td_player.body.pos.x,
		                       td_player.body.pos.y,
		                       td_player.body.pos.z + 2.25f };
		const int dmg = (int)td_boss_blast(bpos, who, 1.0f);
		if(dmg > 0)
			td_set_player_hp(td_player.hp - dmg, TD_KILL_GRENADE,
			                 bpos[0], bpos[1], bpos[2]);
	}
	for(seat = 1; seat < TD_COOP_MAX; ++seat) {
		float who[3];
		int dmg;
		if(!td_seats[seat] || !td_seat_alive[seat]
		   || !td_seat_pos_known[seat])
			continue;
		who[0] = td_seat_pos[seat][0];
		who[1] = td_seat_pos[seat][1];
		who[2] = td_seat_pos[seat][2] + 2.25f;
		dmg = (int)td_boss_blast(bpos, who, 1.0f);
		if(dmg <= 0)
			continue;
		td_seat_hp[seat] -= dmg;
		if(td_seat_hp[seat] <= 0) {
			unsigned char kill[5];
			td_seat_alive[seat] = 0;
			td_seat_hp[seat] = 0;
			kill[0] = PACKET_KILLACTION_ID;
			kill[1] = (unsigned char)seat;
			kill[2] = (unsigned char)seat;
			kill[3] = TD_KILL_GRENADE;
			kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
			td_send_raw(kill, sizeof(kill));
		} else {
			unsigned char buf[1 + 1 + 1 + 12];
			buf[0] = PACKET_SETHP_ID;
			buf[1] = (unsigned char)td_seat_hp[seat];
			buf[2] = 1;
			td_put_vec3(buf + 3, bpos[0], bpos[1], bpos[2]);
			td_send_seat(seat, buf, sizeof(buf));
		}
	}
	for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* q = &td_zombies[k];
		float who[3];
		int dmg;
		if(!q->used || !q->alive || q == z)
			continue;
		who[0] = q->body.pos.x;
		who[1] = q->body.pos.y;
		who[2] = q->body.pos.z + 2.25f;
		dmg = (int)td_boss_blast(bpos, who, 1.0f);
		if(dmg <= 0)
			continue;
		/* the boomer's own burst: no hand of a defender's did this */
		td_hurt_zombie(q, td_zombie_hp(q) - dmg, TD_KILL_GRENADE, -1);
	}
	if(td_horde_near_core(bx, by, 4))
		td_horde_on_core_damaged(TD_BOOMER_CORE_HURT);
	at[0] = (float)bx + 0.5f;
	at[1] = (float)by + 0.5f;
	at[2] = (float)bz + 1.0f;
	td_boss_smoke(0, SMOKE_STYLE_BLAST, at, 4,
	              0xE0, 0x60, 0x00, 0xB0, 8, 2);
}

/* The burst's own chain: a boomer's burst can fell another boomer, and
   that one's burst can fell another. The chain used to be a recursion,
   so a line of boomers standing in one another's reach could walk the
   stack off its end. The bursts queue instead, and the queue is worked
   through in a loop: the same chain, the same order, the same effects,
   and a stack that does not grow with the length of the chain. */
static td_zombie* td_boom_queue[TD_ZOMBIE_MAX];
static int td_boom_queue_n = 0;
static int td_boom_bursting = 0;

static void td_boom_blast(td_zombie* z) {
	if(td_boom_bursting) {
		/* a burst is already running: this one waits its turn */
		if(td_boom_queue_n < TD_ZOMBIE_MAX)
			td_boom_queue[td_boom_queue_n++] = z;
		return;
	}
	td_boom_bursting = 1;
	td_boom_blast_one(z);
	while(td_boom_queue_n > 0) {
		td_zombie* next = td_boom_queue[0];
		for(int i = 1; i < td_boom_queue_n; ++i)
			td_boom_queue[i - 1] = td_boom_queue[i];
		--td_boom_queue_n;
		td_boom_blast_one(next);
	}
	td_boom_bursting = 0;
}

/* The builder's works pay the burst's own bite: a gun within the
   reach pays in the blocks its column stands on - the host's own
   upkeep takes it down the tick they stop standing. */
static void td_boss_turret_bite(const float* at, float radius) {
	const float r2 = radius * radius;
	for(int k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		const float dx = (float)t->x + 0.5f - at[0];
		const float dy = (float)t->y + 0.5f - at[1];
		const float dz = (float)t->z + 0.5f - at[2];
		if(!t->used)
			continue;
		if(dx * dx + dy * dy + dz * dz > r2)
			continue;
		td_boss_stroke(t->x, t->y, t->z, t->z - 1);
	}
}

/* The head spends itself at the landing: a quarter of a grenade's
   burst on the people, and of the world only the builder's guns
   bitten - the visual is the client's own, the hurt the server's. */
static void td_head_explode(const float* pos) {
	const int x = (int)floorf(pos[0]);
	const int y = (int)floorf(pos[1]);
	const int z = (int)floorf(pos[2]);
	int seat;
	if(!td_world_valid || x < 0 || x >= td_world_w || y < 0 || y >= td_world_h
	   || z < 0 || z >= td_world_d)
		return;
	if(td_player.spawned && td_player.alive) {
		const float who[3] = { td_player.body.pos.x, td_player.body.pos.y,
		                       td_player.body.pos.z + 2.25f };
		td_blast_hurt(0, (int)td_boss_blast(pos, who, TD_BOSS_HEAD_SCALE), pos);
	}
	for(seat = 1; seat < TD_COOP_MAX; ++seat) {
		float who[3];
		if(!td_seats[seat] || !td_seat_alive[seat] || !td_seat_pos_known[seat])
			continue;
		who[0] = td_seat_pos[seat][0];
		who[1] = td_seat_pos[seat][1];
		who[2] = td_seat_pos[seat][2] + 2.25f;
		td_blast_hurt(seat, (int)td_boss_blast(pos, who, TD_BOSS_HEAD_SCALE), pos);
	}
	td_boss_turret_bite(pos, TD_BOSS_HEAD_BITE);
}

/* The heads' own clock: the wick each one arms at the landing burns
   out here, the burst the server owes paid one at a time. */
static void td_head_tick(double now) {
	for(int k = 0; k < TD_BOSS_HEAD_SPITS; ++k) {
		if(!td_head_spits[k].used)
			continue;
		if(now < td_head_spits[k].at)
			continue;
		td_head_spits[k].used = 0;
		td_head_explode(td_head_spits[k].pos);
	}
}

/* The bite's own word to the body it took: a jump's lift and a
   stride's shove out of the skin, told to the client that owns the
   body alone - the shove is spent on the client's own velocity, and
   the strongest lift wins. */
static void td_boss_crush_kick(int seat, const td_boss* b) {
	unsigned char buf[1 + 12];
	float kx, ky, kl;
	if(seat == 0) {
		kx = td_player.body.pos.x - b->pos[0];
		ky = td_player.body.pos.y - b->pos[1];
	} else {
		kx = td_seat_pos[seat][0] - b->pos[0];
		ky = td_seat_pos[seat][1] - b->pos[1];
	}
	kl = sqrtf(kx * kx + ky * ky);
	buf[0] = TD_PACKET_CRUSH_KICK_ID;
	td_put_f32le(buf + 1, kl > 0.01f ? kx / kl * TD_BOSS_CRUSH_KNOCK : 0.0f);
	td_put_f32le(buf + 5, kl > 0.01f ? ky / kl * TD_BOSS_CRUSH_KNOCK : 0.0f);
	td_put_f32le(buf + 9, TD_BOSS_JUMP_LIFT);
	td_send_seat(seat, buf, sizeof(buf));
}

/* The crush of the melee reach: every living defender within the
   radius pays the bite's damage, no attacker credited on the wire's
   own book - a body the ball takes leaves only the fall itself. */
static int td_boss_crush(const td_boss* b) {
	const float r2 = TD_BOSS_CRUSH_HURT * TD_BOSS_CRUSH_HURT;
	int took = 0;
	int seat;
	if(td_player.spawned && td_player.alive) {
		const float dx = td_player.body.pos.x - b->pos[0];
		const float dy = td_player.body.pos.y - b->pos[1];
		const float dz = td_player.body.pos.z + 2.25f - b->pos[2];
		if(dx * dx + dy * dy + dz * dz <= r2) {
			td_set_player_hp(td_player.hp - TD_BOSS_CRUSH_DAMAGE,
			                 TD_KILL_MELEE, b->pos[0], b->pos[1], b->pos[2]);
			td_boss_crush_kick(0, b);
			took = 1;
		}
	}
	for(seat = 1; seat < TD_COOP_MAX; ++seat) {
		float dx, dy, dz;
		if(!td_seats[seat] || !td_seat_alive[seat] || !td_seat_pos_known[seat])
			continue;
		dx = td_seat_pos[seat][0] - b->pos[0];
		dy = td_seat_pos[seat][1] - b->pos[1];
		dz = td_seat_pos[seat][2] + 2.25f - b->pos[2];
		if(dx * dx + dy * dy + dz * dz > r2)
			continue;
		td_seat_hp[seat] -= TD_BOSS_CRUSH_DAMAGE;
		if(td_seat_hp[seat] <= 0) {
			unsigned char kill[5];
			td_seat_alive[seat] = 0;
			td_seat_hp[seat] = 0;
			kill[0] = PACKET_KILLACTION_ID;
			kill[1] = (unsigned char)seat;
			kill[2] = 0;
			kill[3] = TD_KILL_MELEE;
			kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
			td_send_raw(kill, sizeof(kill));
			td_flush();
		} else {
			unsigned char buf[1 + 1 + 1 + 12];
			buf[0] = PACKET_SETHP_ID;
			buf[1] = (unsigned char)td_seat_hp[seat];
			buf[2] = 1;
			td_put_vec3(buf + 3, b->pos[0], b->pos[1], b->pos[2]);
			td_send_seat(seat, buf, sizeof(buf));
		}
		td_boss_crush_kick(seat, b);
		took = 1;
	}
	return took;
}

/* The heads the field holds, as the ball's own purse reads them:
   the host and every fellow sat on a playing team, the bench never
   counted, the fallen still standing in the count - a ball a crowd
   faces carries the crowd's own purse. */
static int td_boss_field_heads(void) {
	int heads = 0;
	int seat;
	if(td_player.spawned && td_player.team != TD_TEAM_SPECTATOR)
		++heads;
	for(seat = 1; seat < TD_COOP_MAX; ++seat)
		if(td_seats[seat] && td_seat_team[seat] != TD_TEAM_SPECTATOR)
			++heads;
	if(heads < 1)
		heads = 1;
	return heads;
}

/* The ball's own composition: one exemplar of each outfit's six
   pieces, fifty-four in all, scattered over the sphere by area, the
   source's own seeded dice - every boss composes differently, and the
   same boss composes the same way every time. */
static void td_boss_spawn(const float* at) {
	td_boss* b = NULL;
	unsigned char id = 1;
	uint32_t seed;
	int k;
	int i;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		if(!td_bosses[k].used) {
			b = &td_bosses[k];
			break;
		}
	}
	if(!b)
		return;
	for(;;) {
		int taken = 0;
		for(k = 0; k < TD_BOSS_MAX; ++k)
			if(td_bosses[k].used && td_bosses[k].id == id) {
				taken = 1;
				break;
			}
		if(!taken)
			break;
		if(id == 255)
			return;
		++id;
	}
	memset(b, 0, sizeof(*b));
	b->used = 1;
	b->alive = 1;
	b->id = id;
	{
		/* the purse the crowd asks: the base price, and the head
	   factor folded in once for every further head the field holds
	   - the wire told the ceiling its two bytes hold, the server
	   keeps the whole purse in its own books */
		double purse = (double)TD_BOSS_HP;
		int heads = td_boss_field_heads();
		int h;
		for(h = 1; h < heads; ++h)
			purse *= TD_BOSS_HEAD_FACTOR;
		/* The legacy wire format stores both health values as u16. Keep
		   the authoritative values representable instead of showing a
		   different, clipped fight to co-op clients. */
		if(purse > 65535.0)
			purse = 65535.0;
		b->hp = b->hp_max = (int)(purse + 0.5);
	}
	b->avoid_side = 1; /* the flank taken first, flipped at each refusal */
	b->pos[0] = at[0];
	b->pos[1] = at[1];
	b->pos[2] = at[2];
	/* ground the ball before it stands: the bottom rests on the
	   column's own surface */
	b->pos[2] = (float)td_boss_ground((int)floorf(at[0]), (int)floorf(at[1]),
	                                  at[2] + TD_BOSS_RADIUS) - TD_BOSS_RADIUS;
	seed = 0x5eed123u ^ (uint32_t)id * 2654435761u;
	for(i = 0; i < TD_BOSS_PIECES; ++i) {
		td_boss_piece* p = &b->pieces[i];
		double u, v, w;
		int qp;
		seed = seed * 1664525u + 1013904223u;
		u = (double)(seed >> 8) * (1.0 / 16777216.0);
		seed = seed * 1664525u + 1013904223u;
		v = (double)(seed >> 8) * (1.0 / 16777216.0);
		seed = seed * 1664525u + 1013904223u;
		w = (double)(seed >> 8) * (1.0 / 16777216.0);
		p->variant = (unsigned char)(i / 6);
		p->part = (unsigned char)(i % 6);
		p->alive = 1;
		p->theta_pack = (unsigned char)((int)(v * 256.0 + 0.5) & 255);
		qp = (int)((asin(2.0 * u - 1.0) * (180.0 / 3.14159265358979) + 90.0)
		           * 255.0 / 180.0 + 0.5);
		if(qp < 0)
			qp = 0;
		if(qp > 255)
			qp = 255;
		p->phi_pack = (unsigned char)qp;
		p->orient_pack = (unsigned char)((int)(w * 256.0 + 0.5) & 255);
	}
	td_boss_sent_any = 0;
}

/* The hurt the ball takes: the health itself, the attacker's own
   heat on the hunt's ledger, and the shove the damage leaves - spent
   over its own while, capped at its own standing speed, along the
   bearing from the impact to the centre. */
static void td_boss_hurt(td_boss* b, int amount, const float* from, int attacker) {
	if(amount <= 0 || !b->alive)
		return;
	b->hp -= amount;
	if(attacker >= 0 && attacker < TD_COOP_MAX + TD_TURRET_MAX)
		b->heat[attacker] += (float)amount;
	if(from) {
		const float sdx = b->pos[0] - from[0];
		const float sdy = b->pos[1] - from[1];
		const float sl = sqrtf(sdx * sdx + sdy * sdy);
		if(sl > 0.01f) {
			float v0 = (float)amount * TD_BOSS_KNOCK_PER_HP / TD_BOSS_KNOCK_SPEND;
			if(v0 > TD_BOSS_KNOCK_CAP)
				v0 = TD_BOSS_KNOCK_CAP;
			/* the fury resists: only its own share of the shove
			   applies, so recoil does not toss the ball off its
			   target */
			if(b->phase == TD_BOSS_FURY)
				v0 *= TD_BOSS_FURY_KNOCK_SHARE;
			b->knock[0] += sdx / sl * v0;
			b->knock[1] += sdy / sl * v0;
			{
				const float kl = sqrtf(b->knock[0] * b->knock[0]
				                       + b->knock[1] * b->knock[1]);
				if(kl > TD_BOSS_KNOCK_CAP) {
					b->knock[0] *= TD_BOSS_KNOCK_CAP / kl;
					b->knock[1] *= TD_BOSS_KNOCK_CAP / kl;
				}
			}
		}
	}
	if(b->phase == TD_BOSS_MELEE)
		b->melee_taken += amount;
	if(b->hp <= 0) {
		b->hp = 0;
		b->alive = 0; /* the wire owes the empty whole next */
		return;
	}
	/* the fury's own triggers: a burst of damage inside its window, or
	   a share of health crossed by damage alone - healing never
	   re-arms a spent share and never lights the fury itself */
	{
		const int was = b->hp + amount;
		int window = 0;
		int i;
		b->hurt_at[b->hurt_head] = td_world_time;
		b->hurt_amt[b->hurt_head] = amount;
		b->hurt_head = (b->hurt_head + 1) % 64;
		if(b->hurt_n < 64)
			++b->hurt_n;
		while(b->hurt_n > 0 && td_world_time
		      - b->hurt_at[(b->hurt_head - b->hurt_n + 64) % 64]
		      > TD_BOSS_FURY_WINDOW)
			--b->hurt_n;
		for(i = 0; i < b->hurt_n; ++i)
			window += b->hurt_amt[(b->hurt_head - b->hurt_n + i + 64) % 64];
		if(b->phase == TD_BOSS_SEEK || b->phase == TD_BOSS_MELEE
		   || b->phase == TD_BOSS_RANGED) {
			if((float)window >= TD_BOSS_FURY_BURST)
				b->fury_due = 1;
		}
		if(b->hp_max > 0) {
			static const float shares[5] = { 0.80f, 0.60f, 0.50f,
			                                0.40f, 0.30f };
			const float was_share = (float)was / (float)b->hp_max;
			const float now_share = (float)b->hp / (float)b->hp_max;
			for(i = 0; i < 5; ++i) {
				const int bit = 1 << i;
				if(b->fury_said & bit)
					continue;
				if(now_share <= shares[i] && was_share > shares[i]) {
					b->fury_said |= bit;
					if(b->phase == TD_BOSS_SEEK
					   || b->phase == TD_BOSS_MELEE
					   || b->phase == TD_BOSS_RANGED)
						b->fury_due = 1;
				}
			}
		}
	}
}

static void td_turret_vs_boss(int k, td_turret* t, double now) {
	{
		int boss_standing = 0;
		int kb;
		for(kb = 0; kb < TD_BOSS_MAX; ++kb)
			if(td_bosses[kb].used && td_bosses[kb].alive)
				boss_standing = 1;
		if(!boss_standing) {
				if(t->boss_aim) {
					t->boss_aim = 0;
					t->locked = 0;
					td_turret_dirty = 1;
				}
			} else {
				float mx, my, mz;
				int boss_held = 0;
				td_turret_muzzle(t, &mx, &my, &mz);
				for(kb = 0; kb < TD_BOSS_MAX; ++kb) {
					td_boss* b = &td_bosses[kb];
					float dx, dy, dz, d2, dist;
					int steps, sp, clear = 1;
					if(!b->used || !b->alive)
						continue;
					dx = b->pos[0] - mx;
					dy = b->pos[1] - my;
					dz = b->pos[2] - mz;
					d2 = dx * dx + dy * dy + dz * dz;
					if(d2 > TD_TURRET_RANGE * TD_TURRET_RANGE)
						continue;
					if(now < t->next_fire) {
						boss_held = 1;
						break;
					}
					/* the line of it: a wall between stands the shot */
					dist = sqrtf(d2);
					steps = (int)(dist / 0.25f);
					if(steps < 2)
						steps = 2;
					for(sp = 6; sp < steps; ++sp) {
						const float u = (float)sp / (float)steps;
						if(td_horde_solid(
						       (int)floorf(mx + dx * u),
						       (int)floorf(my + dy * u),
						       (int)floorf(mz + dz * u))) {
							clear = 0;
							break;
						}
					}
					if(!clear)
						continue;
					/* the works turn to it, and the state's own word
					   carries the aim out */
					t->yaw_pack = td_turret_yaw_pack(dx, dy);
					t->pitch_pack = td_turret_pitch_pack(dx, dy, dz);
					t->locked = 1;
					t->boss_aim = 1;
					boss_held = 1;
					t->next_fire = now + td_turret_interval[t->level >= 1 && t->level <= 3 ? t->level - 1 : 0];
					{
						float from[3];
						from[0] = mx;
						from[1] = my;
						from[2] = mz;
						td_boss_hurt(b, td_difficulty_turret_damage(t->level),
						             from, TD_COOP_MAX + k);
					}
					{
						unsigned char shot[3];
						shot[0] = SMOKE_PACKET_ID;
						shot[1] = SMOKE_SUB_TURRET_SHOT;
						shot[2] = t->id;
						td_send_raw(shot, sizeof(shot));
						td_turret_dirty = 1;
					}
					break;
				}
			/* no ball held the aim: the works stand down */
			if(!boss_held && t->boss_aim) {
				t->boss_aim = 0;
				t->locked = 0;
				td_turret_dirty = 1;
			}
		}
	}
}

/* The seventh sub packed: every ball complete, the piece list
   replacing everything sent before, a count of zero a valid wipe -
   one pack, every mouth it owes. */
static int td_boss_full_pack(unsigned char* buf) {
	int count = 0;
	int pos = 3;
	int k;
	int j;
	for(k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && td_bosses[k].alive)
			++count;
	buf[0] = SMOKE_PACKET_ID;
	buf[1] = SMOKE_SUB_BOSS_FULL;
	buf[2] = (unsigned char)count;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		const td_boss* b = &td_bosses[k];
		long qx, qy, qz, yaw, roll;
		if(!b->used || !b->alive)
			continue;
		qx = (long)(b->pos[0] * 8.0f + (b->pos[0] >= 0.0f ? 0.5f : -0.5f));
		qy = (long)(b->pos[1] * 8.0f + (b->pos[1] >= 0.0f ? 0.5f : -0.5f));
		qz = (long)(b->pos[2] * 4.0f + 0.5f);
		if(qx > 32767) qx = 32767;
		if(qx < -32768) qx = -32768;
		if(qy > 32767) qy = 32767;
		if(qy < -32768) qy = -32768;
		if(qz < 0) qz = 0;
		if(qz > 255) qz = 255;
		yaw = (long)((b->yaw * (180.0f / 3.14159265f) + 180.0f) * 128.0f / 360.0f + 0.5f);
		roll = (long)(fabsf(b->omega) * 32.0f + 0.5f);
		if(roll < 0) roll = 0;
		if(roll > 255) roll = 255;
		buf[pos++] = b->id;
		td_put_u16le(buf + pos, (unsigned)qx);
		pos += 2;
		td_put_u16le(buf + pos, (unsigned)qy);
		pos += 2;
		buf[pos++] = (unsigned char)qz;
		buf[pos++] = (unsigned char)(yaw & 127);
		buf[pos++] = (unsigned char)roll;
		buf[pos++] = (unsigned char)((b->chase ? 1 : 0) | 0);
		td_put_u16le(buf + pos, (unsigned)(b->hp > 65535 ? 65535 : (b->hp < 0 ? 0 : b->hp)));
		pos += 2;
		td_put_u16le(buf + pos, (unsigned)(b->hp_max > 65535 ? 65535 : (b->hp_max < 0 ? 0 : b->hp_max)));
		pos += 2;
		buf[pos++] = (unsigned char)TD_BOSS_PIECES;
		for(j = 0; j < TD_BOSS_PIECES; ++j) {
			const td_boss_piece* p = &b->pieces[j];
			buf[pos++] = (unsigned char)((p->variant << 4) | (p->part << 1)
			                            | (p->alive ? 1 : 0));
			buf[pos++] = p->theta_pack;
			buf[pos++] = p->phi_pack;
			buf[pos++] = p->orient_pack;
		}
	}
	return pos;
}

/* The packed whole said at once: when a ball stands or falls, then
   whole again every five seconds, so a client that finishes loading
   mid-game never keeps a stale ball - and the empty whole said only
   to a world that owes one. */
static void td_boss_full_send(void) {
	unsigned char buf[3 + TD_BOSS_MAX * (14 + 4 * TD_BOSS_PIECES)];
	int count = 0;
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && td_bosses[k].alive)
			++count;
	if(count == 0 && !td_boss_sent_any)
		return;
	td_boss_sent_any = count > 0;
	td_send_raw(buf, (size_t)td_boss_full_pack(buf));
}

/* The packed whole a latecomer is owed the moment their client claims
   the extension: the standing balls at once, not at the whole's next
   five-second turn. */
static void td_boss_full_send_seat(int seat) {
	unsigned char buf[3 + TD_BOSS_MAX * (14 + 4 * TD_BOSS_PIECES)];
	int count = 0;
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && td_bosses[k].alive)
			++count;
	if(count == 0)
		return;
	td_send_seat(seat, buf, (size_t)td_boss_full_pack(buf));
}

/* The eighth sub, ten a second: the same balls moving, the light
   state alone. One ball a word: the reader walks its records in ten
   byte strides while the record the wire owes is eleven, so a word
   that carried a second ball would start it one byte into the first
   - a ball a word keeps every stride the reader takes a true one.
   The word rides plainly: a ball's own place is a picture of where it
   was a moment ago, and the next word says where it is now, so there
   is nothing in it worth the wire's promise to deliver. The whole
   state of every ball rides the reliable sub beside it. */
static void td_boss_move_send(void) {
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		const td_boss* b = &td_bosses[k];
		unsigned char buf[3 + 11];
		long qx, qy, qz, yaw, roll;
		if(!b->used || !b->alive)
			continue;
		qx = (long)(b->pos[0] * 8.0f + (b->pos[0] >= 0.0f ? 0.5f : -0.5f));
		qy = (long)(b->pos[1] * 8.0f + (b->pos[1] >= 0.0f ? 0.5f : -0.5f));
		qz = (long)(b->pos[2] * 4.0f + 0.5f);
		if(qx > 32767) qx = 32767;
		if(qx < -32768) qx = -32768;
		if(qy > 32767) qy = 32767;
		if(qy < -32768) qy = -32768;
		if(qz < 0) qz = 0;
		if(qz > 255) qz = 255;
		yaw = (long)((b->yaw * (180.0f / 3.14159265f) + 180.0f) * 128.0f / 360.0f + 0.5f);
		roll = (long)(fabsf(b->omega) * 32.0f + 0.5f);
		if(roll < 0) roll = 0;
		if(roll > 255) roll = 255;
		buf[0] = SMOKE_PACKET_ID;
		buf[1] = SMOKE_SUB_BOSS_MOVE;
		buf[2] = 1;
		buf[3] = b->id;
		td_put_u16le(buf + 4, (unsigned)qx);
		td_put_u16le(buf + 6, (unsigned)qy);
		buf[8] = (unsigned char)qz;
		buf[9] = (unsigned char)(yaw & 127);
		buf[10] = (unsigned char)roll;
		buf[11] = (unsigned char)((b->chase ? 1 : 0) | 0);
		td_put_u16le(buf + 12, (unsigned)(b->hp > 65535 ? 65535 : (b->hp < 0 ? 0 : b->hp)));
		td_send_raw_unreliable(buf, sizeof(buf));
	}
}

/* The ninth sub: the shooter's own number, the hurt the server itself
   applied at the place the shot met the hide, told to that hand
   alone. */
static void td_boss_damage_send(int seat, const td_boss* b, int damage,
                                const float* at) {
	unsigned char buf[2 + 1 + 2 + 2 + 2 + 1];
	int px = (int)(at[0] * 8.0f + (at[0] >= 0.0f ? 0.5f : -0.5f));
	int py = (int)(at[1] * 8.0f + (at[1] >= 0.0f ? 0.5f : -0.5f));
	int pz = (int)(at[2] * 4.0f + 0.5f);
	if(px < -32768) px = -32768;
	if(px > 32767) px = 32767;
	if(py < -32768) py = -32768;
	if(py > 32767) py = 32767;
	if(pz < 0) pz = 0;
	if(pz > 255) pz = 255;
	buf[0] = SMOKE_PACKET_ID;
	buf[1] = SMOKE_SUB_BOSS_DAMAGE;
	buf[2] = b->id;
	td_put_u16le(buf + 3, (unsigned)(damage < 0 ? 0 : (damage > 65535 ? 65535 : damage)));
	td_put_u16le(buf + 5, (unsigned)px);
	td_put_u16le(buf + 7, (unsigned)py);
	buf[9] = (unsigned char)pz;
	td_send_seat(seat, buf, sizeof(buf));
}

/* The flight's own clip, the source's own read of the world a
   grenade walks: off the side of the map is empty, not a wall, the
   sky above it empty too, and only the floor below the world is
   solid - the top layer of the floor reads one below, the same word
   the source's clipworld says. */
static int td_nade_clip(int x, int y, int z) {
	if(z < 0)
		return 0;
	if(z == TD_H_D - 1)
		z = TD_H_D - 2;
	else if(z >= TD_H_D)
		return 1;
	return td_horde_solid(x, y, z);
}

/* The ball's own hide in a flight's way: the first skin the step
   crosses, told as how far along it was met and which way its normal
   stands, or -1 when no ball stands there - the same bet the source's
   own throw takes, the balls' standing read at the release. */
static float td_nade_ball_hit(const float* from, const float* to, float* nx,
                              float* ny, float* nz) {
	const float dx = to[0] - from[0];
	const float dy = to[1] - from[1];
	const float dz = to[2] - from[2];
	const float len2 = dx * dx + dy * dy + dz * dz;
	float best = -1.0f;
	int best_k = -1;
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		const td_boss* b = &td_bosses[k];
		float ox, oy, oz, oc2, proj, miss2, disc, t;
		if(!b->used || !b->alive)
			continue;
		ox = b->pos[0] - from[0];
		oy = b->pos[1] - from[1];
		oz = b->pos[2] - from[2];
		oc2 = ox * ox + oy * oy + oz * oz;
		if(oc2 <= TD_BOSS_RADIUS * TD_BOSS_RADIUS) {
			t = 0.0f; /* the step already stands inside this one */
		} else {
			if(len2 < 1e-12f)
				continue;
			proj = ox * dx + oy * dy + oz * dz;
			if(proj <= 0.0f)
				continue; /* the centre behind the step's start */
			miss2 = oc2 - proj * proj / len2;
			disc = TD_BOSS_RADIUS * TD_BOSS_RADIUS - miss2;
			if(disc < 0.0f)
				continue; /* the step passes it by */
			t = (proj - sqrtf(disc * len2)) / len2;
			if(t > 1.0f)
				continue; /* met past the step's own end */
		}
		if(best_k < 0 || t < best) {
			best = t;
			best_k = k;
		}
	}
	if(best_k < 0)
		return -1.0f;
	{
		const td_boss* b = &td_bosses[best_k];
		const float hx = from[0] + dx * best;
		const float hy = from[1] + dy * best;
		const float hz = from[2] + dz * best;
		float n0 = hx - b->pos[0];
		float n1 = hy - b->pos[1];
		float n2 = hz - b->pos[2];
		const float nl = sqrtf(n0 * n0 + n1 * n1 + n2 * n2);
		if(nl > 1e-6f) {
			n0 /= nl;
			n1 /= nl;
			n2 /= nl;
		} else {
			n0 = 0.0f;
			n1 = 0.0f;
			n2 = -1.0f; /* dead centre: the sky's own way up */
		}
		*nx = n0;
		*ny = n1;
		*nz = n2;
	}
	return best;
}

/* The flight the server flies itself, the source's own walk: the fuse
   spent first, a tick a step, gravity on the way down, and a contact
   the move undone with every component damped - two thirds gone a
   touch, the reason a thrown grenade stays put. Where the fuse runs
   out is where the burst lands, the same word every client's own
   flight says, so the world and the wire never disagree. */
static void td_nade_simulate(const float* from, const float* vel,
                             float fuse, float* out) {
	const float f = TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
	float p[3], v[3];
	float left = fuse;
	int guard;
	p[0] = from[0];
	p[1] = from[1];
	p[2] = from[2];
	v[0] = vel[0];
	v[1] = vel[1];
	v[2] = vel[2];
	for(guard = 0; guard < 4096; ++guard) {
		float fpos[3];
		int lx, ly, lz, px, py, pz;
		left -= TD_BOSS_NADE_TICK;
		if(left <= 0.0f)
			break;
		fpos[0] = p[0];
		fpos[1] = p[1];
		fpos[2] = p[2];
		v[2] += TD_BOSS_NADE_TICK;
		p[0] += v[0] * f;
		p[1] += v[1] * f;
		p[2] += v[2] * f;
		{
			float nx, ny, nz;
			const float tb = td_nade_ball_hit(fpos, p, &nx, &ny, &nz);
			if(tb >= 0.0f) {
				const float dot = v[0] * nx + v[1] * ny + v[2] * nz;
				if(dot < 0.0f) {
					v[0] -= 2.0f * dot * nx;
					v[1] -= 2.0f * dot * ny;
					v[2] -= 2.0f * dot * nz;
				}
				p[0] = fpos[0];
				p[1] = fpos[1];
				p[2] = fpos[2];
				v[0] *= TD_NADE_BOUNCE;
				v[1] *= TD_NADE_BOUNCE;
				v[2] *= TD_NADE_BOUNCE;
				continue;
			}
		}
		lx = (int)floorf(p[0]);
		ly = (int)floorf(p[1]);
		lz = (int)floorf(p[2]);
		if(!td_nade_clip(lx, ly, lz))
			continue;
		px = (int)floorf(fpos[0]);
		py = (int)floorf(fpos[1]);
		pz = (int)floorf(fpos[2]);
		if(lz != pz && ((lx == px && ly == py) || !td_nade_clip(lx, ly, pz))) {
			v[2] = -v[2];
		} else if(lx != px && ((ly == py && lz == pz) || !td_nade_clip(px, ly, lz))) {
			v[0] = -v[0];
		} else if(ly != py && ((lx == px && lz == pz) || !td_nade_clip(lx, py, lz))) {
			v[1] = -v[1];
		}
		p[0] = fpos[0];
		p[1] = fpos[1];
		p[2] = fpos[2];
		v[0] *= TD_NADE_BOUNCE;
		v[1] *= TD_NADE_BOUNCE;
		v[2] *= TD_NADE_BOUNCE;
	}
	out[0] = p[0];
	out[1] = p[1];
	out[2] = p[2];
}

/* The RPG's own flight, read whole at the release: no fuse, no
   bounce - a straight cruise a block a tick with a light bow to
   the pull, the first solid cell it enters the place it goes off,
   sitting where it was at the top of that tick, and a burst of
   air at the range's own end when nothing stands in the way. The
   ball's own hide is read before the map, tick by tick, the same
   order the word on the wire reads it. */
static void td_nade_rocket_impact(const float* from, const float* dir,
                                  float* out_pos, double* out_t) {
	const float speed_v = TD_NADE_ROCKET_SPEED / TD_BOSS_NADE_UNITS;
	const float gravity_v = TD_NADE_ROCKET_GRAVITY / TD_BOSS_NADE_UNITS;
	const float f = TD_BOSS_NADE_TICK * TD_BOSS_NADE_UNITS;
	float p[3], v[3];
	float t = 0.0f;
	float traveled = 0.0f;
	int guard;
	p[0] = from[0];
	p[1] = from[1];
	p[2] = from[2];
	v[0] = dir[0] * speed_v;
	v[1] = dir[1] * speed_v;
	v[2] = dir[2] * speed_v;
	for(guard = 0; guard < 512; ++guard) {
		float fpos[3];
		float nx, ny, nz;
		t += TD_BOSS_NADE_TICK;
		v[2] += gravity_v * TD_BOSS_NADE_TICK;
		fpos[0] = p[0];
		fpos[1] = p[1];
		fpos[2] = p[2];
		p[0] += v[0] * f;
		p[1] += v[1] * f;
		p[2] += v[2] * f;
		traveled += TD_NADE_ROCKET_SPEED * TD_BOSS_NADE_TICK;
		{
			const float tb = td_nade_ball_hit(fpos, p, &nx, &ny,
			                               &nz);
			if(tb >= 0.0f) {
				out_pos[0] = fpos[0] + (p[0] - fpos[0]) * tb;
				out_pos[1] = fpos[1] + (p[1] - fpos[1]) * tb;
				out_pos[2] = fpos[2] + (p[2] - fpos[2]) * tb;
				*out_t = (double)t;
				return;
			}
		}
		if(!td_nade_clip((int)floorf(p[0]), (int)floorf(p[1]),
		                 (int)floorf(p[2]))) {
			if(traveled >= TD_NADE_ROCKET_RANGE) {
				out_pos[0] = p[0];
				out_pos[1] = p[1];
				out_pos[2] = p[2];
				*out_t = (double)t;
				return;
			}
			continue;
		}
		out_pos[0] = fpos[0];
		out_pos[1] = fpos[1];
		out_pos[2] = fpos[2];
		*out_t = (double)t;
		return;
	}
	out_pos[0] = p[0];
	out_pos[1] = p[1];
	out_pos[2] = p[2];
	*out_t = (double)t;
}

/* The burst the server owes the throw: the people the blast reaches
   pay the grenade's own toll - and a fellow defender never does, for
   every defender stands on the thrower's own team, so the toll reads
   the thrower's own body alone - the walkers pay it like any bite,
   the ball like any shot with the number told to the hand that threw
   it, and the world opens the cube the grenade's own packet unmakes
   everywhere else, the floor and the core's ground excepted. */
static void td_nade_explode(const td_thrown_nade* g) {
	const float* pos = g->pos;
	const int x = (int)floorf(pos[0]);
	const int y = (int)floorf(pos[1]);
	const int z = (int)floorf(pos[2]);
	int k, dx, dy, dz;
	/* the rocket's burst pays one and a half times the grenade's -
	   the hurt on the people and the bite in the blocks both - and
	   lands it inside half the reach, so no round fired thirty
	   blocks off reaches back to eat its own thrower */
	const float scale = g->rocket ? TD_NADE_ROCKET_SCALE : 1.0f;
	const float reach_scale = g->rocket ? TD_NADE_ROCKET_REACH : 1.0f;
	/* the pocket it digs: the grenade's own cube grown by the
	   rocket's one and a half into a rounded one, the cells out to
	   one and a half times the cube's own corner */
	const float crater = scale * sqrtf(3.0f);
	const int span = (int)crater;
	if(!td_world_valid || x < 0 || x >= td_world_w || y < 0 || y >= td_world_h
	   || z < 0 || z >= td_world_d)
		return;
	if(g->seat == 0) {
		if(td_player.spawned && td_player.alive) {
			const float who[3] = { td_player.body.pos.x, td_player.body.pos.y,
			                       td_player.body.pos.z + 2.25f };
			const int dmg = (int)td_blast_at(pos, who, scale, reach_scale);
			if(dmg > 0)
				td_set_player_hp(td_player.hp - dmg, TD_KILL_GRENADE,
				                 pos[0], pos[1], pos[2]);
		}
	} else if(td_seats[g->seat] && td_seat_alive[g->seat]
	          && td_seat_pos_known[g->seat]) {
		const float who[3] = { td_seat_pos[g->seat][0], td_seat_pos[g->seat][1],
		                       td_seat_pos[g->seat][2] + 2.25f };
		const int dmg = (int)td_blast_at(pos, who, scale, reach_scale);
		if(dmg > 0) {
			td_seat_hp[g->seat] -= dmg;
			if(td_seat_hp[g->seat] <= 0) {
				unsigned char kill[5];
				td_seat_alive[g->seat] = 0;
				td_seat_hp[g->seat] = 0;
				kill[0] = PACKET_KILLACTION_ID;
				kill[1] = (unsigned char)g->seat;
				kill[2] = (unsigned char)g->seat;
				kill[3] = TD_KILL_GRENADE;
				kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
				td_send_raw(kill, sizeof(kill));
			} else {
				unsigned char buf[1 + 1 + 1 + 12];
				buf[0] = PACKET_SETHP_ID;
				buf[1] = (unsigned char)td_seat_hp[g->seat];
				buf[2] = 1;
				td_put_vec3(buf + 3, pos[0], pos[1], pos[2]);
				td_send_seat(g->seat, buf, sizeof(buf));
			}
		}
	}
	for(k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		float who[3];
		int dmg;
		if(!z->used || !z->alive)
			continue;
		who[0] = z->body.pos.x;
		who[1] = z->body.pos.y;
		who[2] = z->body.pos.z + 2.25f;
		dmg = (int)td_blast_at(pos, who, scale, reach_scale);
		if(dmg <= 0)
			continue;
		/* the thrower's own hand: the fall pays the seat that threw */
		td_hurt_zombie(z, td_zombie_hp(z) - dmg, TD_KILL_GRENADE, g->seat);
	}
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		td_boss* b = &td_bosses[k];
		int dmg;
		if(!b->used || !b->alive)
			continue;
		dmg = (int)td_blast_at(pos, b->pos, scale, reach_scale);
		if(dmg <= 0)
			continue;
		td_boss_hurt(b, dmg, pos, g->seat);
		td_boss_damage_send(g->seat, b, dmg, pos);
	}
	for(dx = -span; dx <= span; ++dx)
		for(dy = -span; dy <= span; ++dy)
			for(dz = -span; dz <= span; ++dz) {
				const int nx = x + dx, ny = y + dy, nz = z + dz;
				if((float)(dx * dx + dy * dy + dz * dz)
				   > crater * crater)
					continue;
				if(nx < 0 || nx >= td_world_w || ny < 0 || ny >= td_world_h
				   || nz < 0)
					continue;
				if(nz >= 62) /* the bedrock never travels on the wire */
					continue;
				if(td_core_column_cell(nx, ny, nz)
				   || td_core_zone_cell(nx, ny, nz))
					continue;
				if(!td_horde_solid(nx, ny, nz))
					continue;
				libvxl_map_setair(&td_world, nx, ny, nz);
				td_horde_map_edit(nx, ny, nz, 0);
				{
					/* the crater's own voice: the blast once dug the
					   world in silence, and every client kept the
					   blocks it took - the dig now rides the same
					   word every dig rides, one destroy a cell, the
					   thrower's own hand, the blocks the server took
					   and only those */
					unsigned char dug[1 + 1 + 1 + 12];
					dug[0] = PACKET_BLOCKACTION_ID;
					dug[1] = (unsigned char)g->seat;
					dug[2] = TD_DESTROY_BLOCK;
					td_put_u32le(dug + 3, (uint32_t)nx);
					td_put_u32le(dug + 7, (uint32_t)ny);
					td_put_u32le(dug + 11, (uint32_t)nz);
					td_send_raw(dug, sizeof(dug));
				}
			}
}

/* One throw read whole: the word the wire already carries stays the
   client's own show, and the server books the landing the same flight
   every client walks - the host's pouch pays its hand, a fellow's
   allowance the wire already reads, and the fuse never longer than
   three seconds of it. */
static void td_nade_book(int seat, const unsigned char* data, size_t len) {
	float fuse, pos[3], vel[3], landing[3];
	int best = -1;
	double oldest = 0.0;
	int k;
	if(len < 1 + 1 + 4 + 12 + 12)
		return;
	memcpy(&fuse, data + 2, sizeof(fuse));
	memcpy(pos, data + 6, sizeof(pos));
	memcpy(vel, data + 18, sizeof(vel));
	if(!td_is_finite_float(fuse) || !td_is_finite_float(pos[0])
	   || !td_is_finite_float(pos[1]) || !td_is_finite_float(pos[2])
	   || !td_is_finite_float(vel[0]) || !td_is_finite_float(vel[1])
	   || !td_is_finite_float(vel[2]))
		return;
	/* a fuse below zero is the wire's word for the RPG's own round:
	   the dress must be bought before the word is honoured, the
	   pouch pays its hand, and the flight is known the moment it
	   leaves the tube - straight, a block a tick - so the burst is
	   booked now, the same word every client's own flight says */
	if(fuse < 0.0f) {
		const int rpg = td_store_find("rpg", 3);
		float dir[3], at_pos[3];
		double oldest = 0.0, at_t = 0.0;
		float len;
		int slot = -1;
		int k;
		if(rpg < 0)
			return;
		if(seat == 0) {
			if(td_store_level[rpg] < 1 || td_player_grenades <= 0)
				return;
			--td_player_grenades;
			if((pos[0] - td_player.body.pos.x)
			       * (pos[0] - td_player.body.pos.x)
			   + (pos[1] - td_player.body.pos.y)
			         * (pos[1] - td_player.body.pos.y)
			   + (pos[2] - td_player.body.pos.z)
			         * (pos[2] - td_player.body.pos.z)
			   > TD_NADE_THROW_NEAR * TD_NADE_THROW_NEAR) {
				pos[0] = td_player.body.pos.x;
				pos[1] = td_player.body.pos.y;
				pos[2] = td_player.body.pos.z;
			}
		} else {
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat]
			   || td_seat_store_level[seat][rpg] < 1)
				return;
			/* the rocket spends a grenade from the pouch that
			   holds it, the host's hand and a guest's alike */
			if(td_seat_grenades[seat] <= 0)
				return;
			--td_seat_grenades[seat];
			if((pos[0] - td_seat_pos[seat][0])
			       * (pos[0] - td_seat_pos[seat][0])
			   + (pos[1] - td_seat_pos[seat][1])
			         * (pos[1] - td_seat_pos[seat][1])
			   + (pos[2] - td_seat_pos[seat][2])
			         * (pos[2] - td_seat_pos[seat][2])
			   > TD_NADE_THROW_NEAR * TD_NADE_THROW_NEAR) {
				pos[0] = td_seat_pos[seat][0];
				pos[1] = td_seat_pos[seat][1];
				pos[2] = td_seat_pos[seat][2];
			}
		}
		len = sqrtf(vel[0] * vel[0] + vel[1] * vel[1]
		            + vel[2] * vel[2]);
		if(len < 0.01f)
			return;
		dir[0] = vel[0] / len;
		dir[1] = vel[1] / len;
		dir[2] = vel[2] / len;
		td_nade_rocket_impact(pos, dir, at_pos, &at_t);
		for(k = 0; k < TD_NADE_IN_FLIGHT; ++k) {
			if(!td_thrown_nades[k].used) {
				slot = k;
				break;
			}
			if(slot < 0 || td_thrown_nades[k].at < oldest) {
				oldest = td_thrown_nades[k].at;
				slot = k;
			}
		}
		if(slot < 0)
			return;
		td_thrown_nades[slot].used = 1;
		td_thrown_nades[slot].seat = seat;
		td_thrown_nades[slot].rocket = 1;
		td_thrown_nades[slot].pos[0] = at_pos[0];
		td_thrown_nades[slot].pos[1] = at_pos[1];
		td_thrown_nades[slot].pos[2] = at_pos[2];
		td_thrown_nades[slot].at = td_world_time + at_t;
		return;
	}
	if(seat == 0) {
		const float l = sqrtf((vel[0] - td_player.body.vel.x)
		                      * (vel[0] - td_player.body.vel.x)
		                      + (vel[1] - td_player.body.vel.y)
		                        * (vel[1] - td_player.body.vel.y)
		                      + (vel[2] - td_player.body.vel.z)
		                        * (vel[2] - td_player.body.vel.z));
		if(td_player_grenades <= 0)
			return;
		--td_player_grenades;
		if((pos[0] - td_player.body.pos.x) * (pos[0] - td_player.body.pos.x)
		   + (pos[1] - td_player.body.pos.y) * (pos[1] - td_player.body.pos.y)
		   + (pos[2] - td_player.body.pos.z) * (pos[2] - td_player.body.pos.z)
		   > TD_NADE_THROW_NEAR * TD_NADE_THROW_NEAR) {
			pos[0] = td_player.body.pos.x;
			pos[1] = td_player.body.pos.y;
			pos[2] = td_player.body.pos.z;
		}
		if(l > TD_NADE_SPEED_CAP) {
			vel[0] = (vel[0] - td_player.body.vel.x) / l * TD_NADE_SPEED_CAP
			          + td_player.body.vel.x;
			vel[1] = (vel[1] - td_player.body.vel.y) / l * TD_NADE_SPEED_CAP
			          + td_player.body.vel.y;
			vel[2] = (vel[2] - td_player.body.vel.z) / l * TD_NADE_SPEED_CAP
			          + td_player.body.vel.z;
		}
	} else {
		if(!td_seats[seat] || !td_seat_alive[seat] || !td_seat_pos_known[seat])
			return;
		/* the guest's own pouch: a guest throws what its own hand
		   holds, never more */
		if(td_seat_grenades[seat] <= 0)
			return;
		--td_seat_grenades[seat];
		if((pos[0] - td_seat_pos[seat][0]) * (pos[0] - td_seat_pos[seat][0])
		   + (pos[1] - td_seat_pos[seat][1]) * (pos[1] - td_seat_pos[seat][1])
		   + (pos[2] - td_seat_pos[seat][2]) * (pos[2] - td_seat_pos[seat][2])
		   > TD_NADE_THROW_NEAR * TD_NADE_THROW_NEAR) {
			pos[0] = td_seat_pos[seat][0];
			pos[1] = td_seat_pos[seat][1];
			pos[2] = td_seat_pos[seat][2];
		}
	}
	if(fuse > TD_NADE_MAX_FUSE)
		fuse = TD_NADE_MAX_FUSE;
	td_nade_simulate(pos, vel, fuse, landing);
	for(k = 0; k < TD_NADE_IN_FLIGHT; ++k) {
		if(!td_thrown_nades[k].used) {
			best = k;
			break;
		}
		if(best < 0 || td_thrown_nades[k].at < oldest) {
			oldest = td_thrown_nades[k].at;
			best = k;
		}
	}
	if(best < 0)
		return;
	td_thrown_nades[best].used = 1;
	td_thrown_nades[best].seat = seat;
	td_thrown_nades[best].rocket = 0;
	td_thrown_nades[best].pos[0] = landing[0];
	td_thrown_nades[best].pos[1] = landing[1];
	td_thrown_nades[best].pos[2] = landing[2];
	td_thrown_nades[best].at = td_world_time + (double)fuse;
}

/* The throws' own clock: the fuse each one books burns out here, the
   burst paid one at a time, the oldest slot given up when all are in
   flight. */
static void td_nade_tick(double now) {
	for(int k = 0; k < TD_NADE_IN_FLIGHT; ++k) {
		if(!td_thrown_nades[k].used || now < td_thrown_nades[k].at)
			continue;
		td_thrown_nades[k].used = 0;
		td_nade_explode(&td_thrown_nades[k]);
	}
}

/* One step of every ball: the hunt the heat and the near hand out,
   the road in the horde's own field, the crush the reach serves, the
   bolt the stand-off throws, and the roll the wire draws it all by. */
/* Whether any ball keeps heat on the gun named: the hunt's own
   ledger read across every ball standing. */
static int b_heat_any(int turret_k) {
	for(int k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && td_bosses[k].alive
		   && td_bosses[k].heat[TD_COOP_MAX + turret_k] > 0.0f)
			return 1;
	return 0;
}

static void td_boss_tick(void) {
	const double now = td_world_time;
	const float dt = (float)TD_TICK;
	float tpos[TD_COOP_MAX + TD_TURRET_MAX][3];
	int tid[TD_COOP_MAX + TD_TURRET_MAX];
	int tn = 0;
	int seat;
	int k;
	int any = 0;
	for(k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && td_bosses[k].alive)
			any = 1;
	if(!any && !td_boss_sent_any)
		return;
	if(td_player.spawned && td_player.alive) {
		tid[tn] = 0;
		tpos[tn][0] = td_player.body.pos.x;
		tpos[tn][1] = td_player.body.pos.y;
		tpos[tn][2] = td_player.body.pos.z;
		++tn;
	}
	for(seat = 1; seat < TD_COOP_MAX; ++seat) {
		if(!td_seats[seat] || !td_seat_alive[seat] || !td_seat_pos_known[seat])
			continue;
		tid[tn] = seat;
		tpos[tn][0] = td_seat_pos[seat][0];
		tpos[tn][1] = td_seat_pos[seat][1];
		tpos[tn][2] = td_seat_pos[seat][2];
		++tn;
	}
	/* the guns the ball has heat on hunt like defenders: their own
	   column stands in for a body, the dig their bite */
	for(k = 0; k < TD_TURRET_MAX; ++k) {
		const td_turret* t = &td_turrets[k];
		if(!t->used)
			continue;
		/* only a gun some ball keeps heat on joins the hunt: the
		   dig is its bite, and no gun is hunted unprovoked */
		if(!b_heat_any(k))
			continue;
		tid[tn] = TD_COOP_MAX + k;
		tpos[tn][0] = (float)t->x + 0.5f;
		tpos[tn][1] = (float)t->y + 0.5f;
		tpos[tn][2] = (float)t->z + 0.5f;
		++tn;
	}
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		td_boss* b = &td_bosses[k];
		float dirx = 0.0f, diry = 0.0f;
		float speed = 0.0f;
		float moved = 0.0f;
		int at = -1;
		float heat = 0.0f;
		float hunt_d = 0.0f;
		int in_reach = 0;
		int turret_at = 0;
		float share = 1.0f;
		int s;
		int i;
		if(!b->used || !b->alive)
			continue;
		/* the hunt: the heat first, the nearest when no heat stands */
		for(s = 0; s < TD_COOP_MAX + TD_TURRET_MAX; ++s) {
			b->heat[s] -= TD_BOSS_AGGRO_DECAY * dt;
			if(b->heat[s] < 0.0f)
				b->heat[s] = 0.0f;
		}
		for(i = 0; i < tn; ++i)
			if(b->heat[tid[i]] > heat) {
				heat = b->heat[tid[i]];
				at = i;
			}
		if(at < 0 || heat <= 0.0f) {
			float bestd = -1.0f;
			at = -1;
			for(i = 0; i < tn; ++i) {
				const float dx = tpos[i][0] - b->pos[0];
				const float dy = tpos[i][1] - b->pos[1];
				const float d2 = dx * dx + dy * dy;
				if(tid[i] >= TD_COOP_MAX)
					continue; /* a gun never stands in for a body */
				if(at < 0 || d2 < bestd) {
					bestd = d2;
					at = i;
				}
			}
		}
		if(at >= 0)
			hunt_d = sqrtf((tpos[at][0] - b->pos[0]) * (tpos[at][0] - b->pos[0])
			               + (tpos[at][1] - b->pos[1]) * (tpos[at][1] - b->pos[1]));
		in_reach = at >= 0 && hunt_d > 0.001f;
		turret_at = at >= 0 && tid[at] >= TD_COOP_MAX;
		share = b->hp_max > 0 ? (float)b->hp / (float)b->hp_max : 1.0f;
		b->chase = 0;
		/* the flee gets its full mend: no threshold interrupts it
		   halfway, and the fury never lights during a flee */
		if(b->phase != TD_BOSS_FLEE && share > 0.0f
		   && share <= TD_BOSS_FLEE_SHARE
		   && b->heals_spent < TD_BOSS_HEAL_PHASES_MAX) {
			/* a life allows only its own count of flee mends */
			++b->heals_spent;
			b->phase = TD_BOSS_FLEE;
			b->phase_at = now;
			b->next_leap = now;
			b->next_smoke = now;
			b->leaping = 0;
			b->heal_acc = 0.0;
			b->heal_due = (double)(b->hp_max - b->hp);
			b->fury_due = 0;
		} else if(b->fury_due && b->phase != TD_BOSS_FLEE
		          && b->phase != TD_BOSS_FURY) {
			/* the fury trigger: a burst within its window, or a
			   share crossed by damage alone */
			b->phase = TD_BOSS_FURY;
			b->phase_at = now;
			b->next_head = now + 0.5; /* a short breath before the first head */
			b->next_smoke = now;
			b->next_stroke = now;
			b->next_heal_smoke = now;
			b->fury_due = 0;
		}
		if(b->phase == TD_BOSS_SEEK && in_reach) {
			b->phase = TD_BOSS_MELEE;
			b->phase_at = now;
			b->melee_taken = 0;
		}
		if(b->phase == TD_BOSS_MELEE) {
			if(!in_reach) {
				b->phase = TD_BOSS_SEEK;
				b->leaping = 0;
			} else {
				b->chase = 1;
				dirx = (tpos[at][0] - b->pos[0]) / hunt_d;
				diry = (tpos[at][1] - b->pos[1]) / hunt_d;
				speed = TD_BOSS_MELEE_SPEED;
				{
					const float dz = fabsf(tpos[at][2] - b->pos[2]);
					if(hunt_d <= TD_BOSS_CRUSH_COVER && dz <= 5.0f) {
						if(now >= b->next_crush) {
							b->next_crush = now + TD_BOSS_CRUSH_EVERY;
							td_boss_crush(b);
						}
						b->phase = TD_BOSS_RANGED;
						b->phase_at = now;
						b->shots_left = TD_BOSS_RANGED_SHOTS;
						b->next_shot = now + TD_BOSS_TELL_TIME;
						td_boss_smoke(0, SMOKE_STYLE_SPRAY, b->pos, 2,
						              0x00, 0xFF, 0x00, 0xFF, 1, 1);
					} else if(now - b->phase_at >= TD_BOSS_MELEE_TIMEOUT
					          || b->melee_taken >= TD_BOSS_MELEE_GIVE_UP) {
						b->phase = TD_BOSS_RANGED;
						b->phase_at = now;
						b->shots_left = TD_BOSS_RANGED_SHOTS;
						b->next_shot = now + TD_BOSS_TELL_TIME;
						td_boss_smoke(0, SMOKE_STYLE_SPRAY, b->pos, 2,
						              0x00, 0xFF, 0x00, 0xFF, 1, 1);
					}
				}
			}
		}
		if(b->phase == TD_BOSS_RANGED) {
			if(!in_reach) {
				b->phase = TD_BOSS_SEEK;
				b->leaping = 0;
			} else {
				b->chase = 1;
				if(hunt_d > TD_BOSS_RANGED_BAND + 3.0f) {
					dirx = (tpos[at][0] - b->pos[0]) / hunt_d;
					diry = (tpos[at][1] - b->pos[1]) / hunt_d;
					speed = TD_BOSS_CHASE_SPEED;
				} else if(hunt_d < TD_BOSS_RANGED_BAND - 3.0f) {
					dirx = (b->pos[0] - tpos[at][0]) / hunt_d;
					diry = (b->pos[1] - tpos[at][1]) / hunt_d;
					speed = TD_BOSS_CHASE_SPEED * 0.7f;
				}
				if(now >= b->next_shot) {
					td_boss_spit(b->pos, tpos[at]);
					--b->shots_left;
					b->next_shot = now + TD_BOSS_RANGED_GAP;
					if(b->shots_left <= 0) {
						b->phase = TD_BOSS_MELEE;
						b->phase_at = now;
						b->melee_taken = 0;
					}
				}
				{
					const float dz = fabsf(tpos[at][2] - b->pos[2]);
					if(hunt_d <= TD_BOSS_CRUSH_RANGE && dz <= 5.0f
					   && now >= b->next_crush) {
						b->next_crush = now + TD_BOSS_CRUSH_EVERY;
						td_boss_crush(b);
					}
				}
			}
		}
		if(b->phase == TD_BOSS_FURY) {
			if(now - b->phase_at >= TD_BOSS_FURY_TIME) {
				/* the fury spent: the crush run takes it back, which
				   hands itself to seek when nobody shows */
				b->phase = TD_BOSS_MELEE;
				b->phase_at = now;
				b->melee_taken = 0;
			} else {
				if(in_reach) {
					b->chase = 1;
					dirx = (tpos[at][0] - b->pos[0]) / hunt_d;
					diry = (tpos[at][1] - b->pos[1]) / hunt_d;
					speed = TD_BOSS_MELEE_SPEED; /* the fury rides the crush run's speed */
					/* one head a second beside the crush: the boomer's
					   head in place of the acid bolt */
					if(now >= b->next_head) {
						b->next_head = now + TD_BOSS_FURY_SPIT_EVERY;
						td_boss_head(b->pos, tpos[at]);
					}
					{
						const float dz = fabsf(tpos[at][2] - b->pos[2]);
						if(turret_at && hunt_d <= TD_BOSS_TURRET_DIG_REACH
						   && dz <= 6.0f) {
							/* the fury's bite on the builder's works:
							   the gun's own column, at the crush's own
							   beat, and the fury runs on */
							if(now >= b->next_crush) {
								const int tk = tid[at] - TD_COOP_MAX;
								b->next_crush = now + TD_BOSS_CRUSH_EVERY;
								if(tk >= 0 && tk < TD_TURRET_MAX
								   && td_turrets[tk].used)
									td_boss_stroke(td_turrets[tk].x,
									               td_turrets[tk].y,
									               td_turrets[tk].z,
									               td_turrets[tk].z - 1);
							}
						} else if(!turret_at
						          && hunt_d <= TD_BOSS_CRUSH_RANGE
						          && dz <= 5.0f && now >= b->next_crush) {
							b->next_crush = now + TD_BOSS_CRUSH_EVERY;
							/* the crush connected: the fury ends and
							   the crush run takes over */
							if(td_boss_crush(b)) {
								b->phase = TD_BOSS_MELEE;
								b->phase_at = now;
								b->melee_taken = 0;
							}
						}
					}
				}
				/* red smoke at its own cadence throughout */
				if(now >= b->next_smoke) {
					float sat[3];
					b->next_smoke = now + TD_BOSS_FURY_SMOKE_EVERY;
					sat[0] = b->pos[0];
					sat[1] = b->pos[1];
					sat[2] = b->pos[2] - TD_BOSS_RADIUS;
					td_boss_smoke(0, SMOKE_STYLE_CLOUD, sat, 3,
					              0xFF, 0x20, 0x20, 0xE8, 1, 2);
				}
				/* the fury mends from its own share, the blue word
				   of it at its own cadence while the phase runs */
				if(share <= TD_BOSS_HEAL_SHARE && b->hp < b->hp_max) {
					b->heal_acc += (double)b->hp_max / TD_BOSS_HEAL_SECONDS * dt;
					{
						const int whole = (int)b->heal_acc;
						if(whole > 0) {
							b->heal_acc -= whole;
							b->hp = b->hp < b->hp_max - whole
							        ? b->hp + whole : b->hp_max;
						}
					}
					if(now >= b->next_heal_smoke) {
						b->next_heal_smoke = now + TD_BOSS_HEAL_SMOKE_EVERY;
						td_boss_smoke(0, SMOKE_STYLE_CLOUD, b->pos, 4,
						              0xA8, 0xC8, 0xFF, 0xE8, 1, 2);
					}
				}
			}
		}
		if(b->phase == TD_BOSS_FLEE) {
			/* the full mend: everything lost entering the flee is
			   given back, damage while it runs counts against the
			   health alone, never against the mending's own heat */
			if(b->hp < b->hp_max) {
				b->heal_acc += (double)b->hp_max / TD_BOSS_HEAL_SECONDS * dt;
				{
					const int whole = (int)b->heal_acc;
					if(whole > 0) {
						b->heal_acc -= whole;
						b->heal_due -= whole;
						b->hp = b->hp < b->hp_max - whole
						        ? b->hp + whole : b->hp_max;
					}
				}
			}
			if(now >= b->next_smoke) {
				b->next_smoke = now + TD_BOSS_HEAL_SMOKE_EVERY;
				td_boss_smoke(0, SMOKE_STYLE_CLOUD, b->pos, 4,
				              0xA8, 0xC8, 0xFF, 0xE8, 1, 2);
			}
			if(b->hp >= b->hp_max || b->heal_due <= 0.0) {
				/* the mend complete - or the heat spent on damage
				   that kept coming: either way the fight resumes,
				   with the health counted as it stands */
				b->phase = TD_BOSS_SEEK;
				b->phase_at = now;
				b->leaping = 0;
				b->step_valid = 0;
			} else if(at >= 0 && hunt_d > 0.001f && !b->leaping) {
				/* away from the nearest defender, on its own
				   cadence of leaps */
				dirx = (b->pos[0] - tpos[at][0]) / hunt_d;
				diry = (b->pos[1] - tpos[at][1]) / hunt_d;
				speed = TD_BOSS_PATH_SPEED;
				/* map walls block the flee: where the way out would
				   cross the edge band, the outward axis is zeroed
				   and the flee slides along the border line */
				if(td_world_valid) {
					const float maxx = (float)td_world_w - TD_BOSS_EDGE_MARGIN;
					const float maxy = (float)td_world_h - TD_BOSS_EDGE_MARGIN;
					const float lookx = b->pos[0] + dirx * TD_BOSS_EDGE_LOOK;
					const float looky = b->pos[1] + diry * TD_BOSS_EDGE_LOOK;
					if(lookx < TD_BOSS_EDGE_MARGIN || lookx > maxx
					   || looky < TD_BOSS_EDGE_MARGIN || looky > maxy) {
						if(lookx < TD_BOSS_EDGE_MARGIN || lookx > maxx)
							dirx = 0.0f;
						if(looky < TD_BOSS_EDGE_MARGIN || looky > maxy)
							diry = 0.0f;
						{
							const float l = sqrtf(dirx * dirx + diry * diry);
							if(l > 0.001f) {
								dirx /= l;
								diry /= l;
							} else {
								/* facing the border head on: take the
								   tangent, the side whose path stays
								   inside the map */
								const float tx = (b->pos[0] - tpos[at][0]) / hunt_d;
								const float ty = (b->pos[1] - tpos[at][1]) / hunt_d;
								dirx = -ty;
								diry = tx;
								if(b->pos[0] + dirx * TD_BOSS_EDGE_LOOK < TD_BOSS_EDGE_MARGIN
								   || b->pos[0] + dirx * TD_BOSS_EDGE_LOOK > maxx
								   || b->pos[1] + diry * TD_BOSS_EDGE_LOOK < TD_BOSS_EDGE_MARGIN
								   || b->pos[1] + diry * TD_BOSS_EDGE_LOOK > maxy) {
									dirx = ty;
									diry = -tx;
								}
							}
						}
					}
				}
				if(now >= b->next_leap && b->vel[2] == 0.0f) {
					b->next_leap = now + TD_BOSS_FLEE_LEAP_EVERY;
					b->leaping = 1;
					b->vel[0] = dirx * TD_BOSS_LEAP_SPEED;
					b->vel[1] = diry * TD_BOSS_LEAP_SPEED;
					b->vel[2] = -TD_BOSS_LEAP_UP; /* z down: upward is negative */
				}
			}
		}
		/* the flank the stuck press takes instead: after its breaker
		   strokes went unanswered, the ball stops pressing the wall
		   and follows its flank for a while, so the way around opens
		   where the way through did not */
		if(now < b->avoid_until && speed > 0.0f && !b->leaping) {
			dirx = b->avoid_x;
			diry = b->avoid_y;
		}
		/* the chase leap: rarer than the flee's, a probability on a
		   slower clock, flown on the same arc toward the target - the
		   ball closes ground in one bound when the roll passes, and
		   walks between attempts */
		if(b->chase && !b->leaping && speed > 0.0f && b->vel[2] == 0.0f
		   && now >= b->next_leap) {
			const double leap_roll =
			    fmod(fabs(sin(now * 12.9898 + (double)b->id * 78.233))
			         * 43758.5453, 1.0);
			b->next_leap = now + TD_BOSS_LEAP_EVERY;
			if(leap_roll < TD_BOSS_LEAP_CHANCE) {
				b->leaping = 1;
				b->vel[0] = dirx * TD_BOSS_LEAP_SPEED;
				b->vel[1] = diry * TD_BOSS_LEAP_SPEED;
				b->vel[2] = -TD_BOSS_LEAP_UP; /* z down: upward is negative */
			}
		}
		/* the road in: the horde's own field, asked on its own cadence,
		   rolled the way the pack walks it */
		/* the road in, asked where the phases stand down: the seek's
		   own road, and the fury's while nobody shows */
		if(speed == 0.0f && !b->leaping
		   && (b->phase == TD_BOSS_SEEK || b->phase == TD_BOSS_FURY)) {
			if(now >= b->next_path_ask) {
				b->next_path_ask = now + TD_BOSS_PATH_ASK;
				{
					int tx = 0, ty = 0, tz = 0;
					const int cx = (int)b->pos[0];
					const int cy = (int)b->pos[1];
					const int foot = (int)(b->pos[2] + TD_BOSS_RADIUS + 0.5f);
					if(td_horde_next_step_foot(cx, cy, foot, &tx, &ty, &tz)) {
						b->step_tx = (float)tx + 0.5f;
						b->step_ty = (float)ty + 0.5f;
						b->step_valid = 1;
					} else {
						b->step_valid = 0;
					}
				}
			}
			if(b->step_valid) {
				const float dx = b->step_tx - b->pos[0];
				const float dy = b->step_ty - b->pos[1];
				const float l = sqrtf(dx * dx + dy * dy);
				if(l > 0.05f) {
					dirx = dx / l;
					diry = dy / l;
					speed = TD_BOSS_PATH_SPEED;
				}
			}
		}
		/* the move itself: the leap a free arc that digs its way
		   through, the walk vetoed - a face taller than the climb
		   refuses the step, and the press against it is the stuck
		   block's own word */
		if(b->leaping) {
			/* a leap never passes through a wall, it digs its way
			   through band by band, on the stroke's own cadence */
			const float nx = b->pos[0] + b->vel[0] * dt;
			const float ny = b->pos[1] + b->vel[1] * dt;
			if(now >= b->next_stroke) {
				const int z_top = (int)floorf(b->pos[2] - TD_BOSS_RADIUS) - 1;
				const int z_bot = (int)floorf(b->pos[2] + TD_BOSS_RADIUS);
				int ddx, ddy;
				b->next_stroke = now + TD_BOSS_STROKE_EVERY;
				for(ddx = -2; ddx <= 2; ++ddx)
					for(ddy = -2; ddy <= 2; ++ddy)
						td_boss_stroke((int)floorf(nx) + ddx,
						               (int)floorf(ny) + ddy, z_top, z_bot);
			}
			b->pos[0] = nx;
			b->pos[1] = ny;
			moved = sqrtf(b->vel[0] * b->vel[0] + b->vel[1] * b->vel[1]) * dt;
			if(moved > 0.0f)
				b->yaw = atan2f(b->vel[0], b->vel[1]);
		} else if(speed > 0.0f) {
			const float nx = b->pos[0] + dirx * speed * dt;
			const float ny = b->pos[1] + diry * speed * dt;
			const float bottom = b->pos[2] + TD_BOSS_RADIUS;
			const int gz = td_boss_ground((int)floorf(nx), (int)floorf(ny), bottom);
			if(bottom - (float)gz <= TD_BOSS_MAX_CLIMB) {
				b->pos[0] = nx;
				b->pos[1] = ny;
				moved = speed * dt;
			} else if((b->phase == TD_BOSS_FURY
			           || b->phase == TD_BOSS_FLEE)
			          && now >= b->next_stroke) {
				/* the breaker stroke over the ball's breadth - in the
				   fury on the hunt, and in the flee between leaps:
				   it clears walls on the way out */
				const int cx = (int)floorf(nx);
				const int cy = (int)floorf(ny);
				const int z_to = (int)floorf(bottom - TD_BOSS_MAX_CLIMB);
				int ddx, ddy;
				b->next_stroke = now + TD_BOSS_FURY_DIG_EVERY;
				for(ddx = -1; ddx <= 1; ++ddx)
					for(ddy = -1; ddy <= 1; ++ddy)
						td_boss_stroke(cx + ddx, cy + ddy, gz, z_to);
			}
		}
		/* the stuck press: after two whole seconds against a face
		   that refuses the step, the fallback breaker stroke fires -
		   the band of the way ahead comes down, the same stroke the
		   leap cuts - and a wall that took both strokes without
		   opening hands the ball its flank instead */
		if(speed > 0.0f && !b->leaping) {
			const float intended = speed * dt;
			if(moved < intended * 0.25f) {
				b->stuck_for += dt;
				if(b->stuck_for >= TD_BOSS_STUCK_BREAK) {
					b->stuck_for = 0.0;
					/* the fury and the flee answer a refusal with
					   their own breaker stroke instead: the
					   polite press is the other phases' own */
					if(b->strokes_here < TD_BOSS_STUCK_STROKES
					   && b->phase != TD_BOSS_FURY
					   && b->phase != TD_BOSS_FLEE) {
						const int sx = (int)floorf(b->pos[0] + dirx);
						const int sy = (int)floorf(b->pos[1] + diry);
						const int sgz = td_boss_ground(sx, sy,
						                                b->pos[2] + TD_BOSS_RADIUS);
						const int z_to =
						    (int)floorf(b->pos[2] + TD_BOSS_RADIUS - TD_BOSS_MAX_CLIMB);
						int ddx, ddy;
						++b->strokes_here;
						for(ddx = -1; ddx <= 1; ++ddx)
							for(ddy = -1; ddy <= 1; ++ddy)
								td_boss_stroke(sx + ddx, sy + ddy, sgz, z_to);
					} else {
						const int side = b->avoid_side;
						b->avoid_side = -side;
						b->avoid_x = -diry * side;
						b->avoid_y = dirx * side;
						b->avoid_until = now + TD_BOSS_AVOID_TIME;
						b->strokes_here = 0;
					}
				}
			} else {
				b->stuck_for = 0.0;
				b->strokes_here = 0;
			}
		} else {
			b->stuck_for = 0.0;
		}
		/* the knockback step, the same veto standing in its way -
		   mid-leap the arc owns the ball, so the shove spends itself
		   against the air on its own clock */
		if(!b->leaping) {
			const float kl = sqrtf(b->knock[0] * b->knock[0]
			                       + b->knock[1] * b->knock[1]);
			if(kl > 1e-3f) {
				const float nx = b->pos[0] + b->knock[0] * dt;
				const float ny = b->pos[1] + b->knock[1] * dt;
				const float kbottom = b->pos[2] + TD_BOSS_RADIUS;
				const int kgz = td_boss_ground((int)floorf(nx), (int)floorf(ny), kbottom);
				if(kbottom - (float)kgz <= TD_BOSS_MAX_CLIMB) {
					b->pos[0] = nx;
					b->pos[1] = ny;
				}
			}
		}
		{
			const float damp = expf(-dt / TD_BOSS_KNOCK_SPEND);
			b->knock[0] *= damp;
			b->knock[1] *= damp;
		}
		/* the map border eats the far side of whatever moved it */
		if(td_world_valid) {
			const float maxx = (float)td_world_w - TD_BOSS_EDGE_MARGIN;
			const float maxy = (float)td_world_h - TD_BOSS_EDGE_MARGIN;
			if(b->pos[0] < TD_BOSS_EDGE_MARGIN) b->pos[0] = TD_BOSS_EDGE_MARGIN;
			if(b->pos[0] > maxx) b->pos[0] = maxx;
			if(b->pos[1] < TD_BOSS_EDGE_MARGIN) b->pos[1] = TD_BOSS_EDGE_MARGIN;
			if(b->pos[1] > maxy) b->pos[1] = maxy;
		}
		/* the ground keep: the leap's arc spent against gravity with
		   the ground silent until it comes back down, a step under it
		   climbed onto, a ledge fallen off, no fall damage either way */
		{
			const int gz = td_boss_ground((int)floorf(b->pos[0]),
			                              (int)floorf(b->pos[1]),
			                              b->pos[2] + TD_BOSS_RADIUS);
			const float surface = (float)gz;
			const float bottom = b->pos[2] + TD_BOSS_RADIUS;
			if(b->leaping) {
				b->vel[2] += TD_BOSS_GRAVITY * dt;
				b->pos[2] += b->vel[2] * dt;
				if(b->vel[2] >= 0.0f && b->pos[2] + TD_BOSS_RADIUS >= surface) {
					b->pos[2] = surface - TD_BOSS_RADIUS;
					b->vel[0] = 0.0f;
					b->vel[1] = 0.0f;
					b->vel[2] = 0.0f;
					b->leaping = 0;
				}
			} else if(surface < bottom) {
				b->pos[2] = surface - TD_BOSS_RADIUS;
				b->vel[2] = 0.0f;
			} else if(surface > bottom + 1e-4f) {
				b->vel[2] += TD_BOSS_GRAVITY * dt;
				b->pos[2] += b->vel[2] * dt;
				if(b->pos[2] + TD_BOSS_RADIUS >= surface) {
					b->pos[2] = surface - TD_BOSS_RADIUS;
					b->vel[2] = 0.0f;
				}
			} else {
				b->vel[2] = 0.0f;
			}
		}
		/* the roll: the distance rolled over the radius is the angle
		   turned, and the bearing is the direction of the move */
		b->omega = moved > 0.0f ? moved / (TD_BOSS_RADIUS * dt) : 0.0f;
		if(moved > 0.0f && !b->leaping)
			b->yaw = atan2f(dirx, diry);
	}
	/* the fallen leave the world with the tick */
	for(k = 0; k < TD_BOSS_MAX; ++k)
		if(td_bosses[k].used && !td_bosses[k].alive)
			memset(&td_bosses[k], 0, sizeof(td_bosses[k]));
	/* the whole owed the moment the last ball fell, not at the
	   five-second whole's own turn */
	{
		int live = 0;
		for(k = 0; k < TD_BOSS_MAX; ++k)
			if(td_bosses[k].used && td_bosses[k].alive)
				live = 1;
		if(!live && td_boss_sent_any)
			td_boss_full_next = 0.0;
		if(now >= td_boss_full_next) {
			td_boss_full_next = now + TD_BOSS_FULL_EVERY;
			td_boss_full_send();
		}
		if(now >= td_boss_move_next) {
			td_boss_move_next = now + TD_BOSS_MOVE_EVERY;
			if(live)
				td_boss_move_send();
		}
	}
}

/* The gun's own word on the ball: the eye's ray against the hide, the
   wall between standing the shot, the first ball the ray meets the
   one that pays - the boss owns no hit feed, and the crosshair reports
   nothing of it. The ninth sub tells the shooter the number the server
   itself applied. */
/* The eye's own ray against the balls: the first ball the ray meets is
   the one that pays, and a wall between stands the shot. The ray is
   walked once, to the nearest ball it meets: a ball behind a wall is
   never paid for, and a ball further along the ray never stands in
   the way of the nearer one. */
#define TD_BOSS_RAY_STEPS 4096
static int td_boss_ray_hit(const float* eye, const float* dir, float* out_at) {
	float best_proj = 0.0f;
	int best = -1;
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		const td_boss* b = &td_bosses[k];
		float ox, oy, oz, proj, miss2;
		if(!b->used || !b->alive)
			continue;
		ox = b->pos[0] - eye[0];
		oy = b->pos[1] - eye[1];
		oz = b->pos[2] - eye[2];
		proj = ox * dir[0] + oy * dir[1] + oz * dir[2];
		if(proj <= 0.0f)
			continue;
		miss2 = ox * ox + oy * oy + oz * oz - proj * proj;
		if(miss2 > TD_BOSS_RADIUS * TD_BOSS_RADIUS)
			continue;
		if(best < 0 || proj < best_proj) {
			best = k;
			best_proj = proj;
		}
	}
	if(best < 0)
		return -1;
	{
		int steps = (int)(best_proj / 0.2f);
		int s;
		if(steps > TD_BOSS_RAY_STEPS)
			steps = TD_BOSS_RAY_STEPS;
		for(s = 1; s < steps; ++s) {
			const float t = (float)s * 0.2f;
			if(td_horde_solid((int)floorf(eye[0] + dir[0] * t),
			                  (int)floorf(eye[1] + dir[1] * t),
			                  (int)floorf(eye[2] + dir[2] * t)))
				return -1; /* the wall stands: the shot stops here */
		}
	}
	out_at[0] = eye[0] + dir[0] * best_proj;
	out_at[1] = eye[1] + dir[1] * best_proj;
	out_at[2] = eye[2] + dir[2] * best_proj;
	return best;
}

static void td_boss_shot_host(void) {
	const float eye[3] = {
		td_player.body.eye.x, td_player.body.eye.y, td_player.body.eye.z
	};
	const float dir[3] = {
		td_player.body.ori.x, td_player.body.ori.y, td_player.body.ori.z
	};
	float at[3];
	int dmg;
	int k = td_boss_ray_hit(eye, dir, at);
	if(k < 0)
		return;
	dmg = td_guns[td_player.weapon % 3][td_gun_tier()].damage[0]
	      + td_gun_damage_bonus[td_player.weapon % 3];
	td_boss_hurt(&td_bosses[k], dmg, at, 0);
	td_boss_damage_send(0, &td_bosses[k], dmg, at);
}

/* A fellow's own word on the ball: the same eye's ray, the seat's
   own view, the gun the seat wore in - the purse owes no bonus to
   a hand the store never charged, and the ninth sub tells the
   shooter alone the number the server applied. */
static void td_boss_shot_seat(int seat) {
	const float eye[3] = {
		td_seat_pos[seat][0], td_seat_pos[seat][1], td_seat_pos[seat][2]
	};
	const float dir[3] = {
		td_seat_ori[seat][0], td_seat_ori[seat][1], td_seat_ori[seat][2]
	};
	float at[3];
	int dmg;
	int k = td_boss_ray_hit(eye, dir, at);
	if(k < 0)
		return;
	dmg = td_guns[td_seat_weapon[seat] % 3]
	       [td_seat_gun_tier(seat)].damage[0]
	      + td_seat_gun_damage_bonus[seat][td_seat_weapon[seat] % 3];
	td_boss_hurt(&td_bosses[k], dmg, at, seat);
	td_boss_damage_send(seat, &td_bosses[k], dmg, at);
}

/* /boss: one ball fourteen blocks before the caller's eye, on the
   ground the column under it keeps. /bossclear (and /bossremove)
   takes every one down and owes the wire the empty whole. */
static void td_boss_command(int seat, const char* line) {
	float at[3];
	int k;
	if(strcmp(line, "/bossclear") == 0 || strcmp(line, "/bossremove") == 0) {
		for(k = 0; k < TD_BOSS_MAX; ++k)
			memset(&td_bosses[k], 0, sizeof(td_bosses[k]));
		td_boss_full_next = 0.0;
		td_send_chat("The boss falls apart.");
		return;
	}
	if(strcmp(line, "/boss") != 0)
		return;
	if(seat == 0) {
		if(!td_player.spawned || !td_player.alive) {
			td_send_chat("The living call the boss.");
			return;
		}
		at[0] = td_player.body.pos.x + td_player.body.ori.x * 14.0f;
		at[1] = td_player.body.pos.y + td_player.body.ori.y * 14.0f;
		at[2] = td_player.body.pos.z;
	} else {
		if(!td_seats[seat] || !td_seat_alive[seat] || !td_seat_pos_known[seat]) {
			td_send_seat_chat(seat, "The living call the boss.");
			return;
		}
		at[0] = td_seat_pos[seat][0] + td_seat_ori[seat][0] * 14.0f;
		at[1] = td_seat_pos[seat][1] + td_seat_ori[seat][1] * 14.0f;
		at[2] = td_seat_pos[seat][2];
	}
	td_boss_spawn(at);
	td_boss_full_next = 0.0;
	td_send_chat("The boss rolls in.");
}

/* The smoke's sixth sub: the purse, the wave and the core the world
   stands at, what the hand owns and what the cards ask - the store's
   whole word, said on change and every five seconds besides, the same
   clock the trails keep. */
static void td_store_state_send(int seat, double now) {
	unsigned char buf[8 + 12 + 1 + 2 * 64 + 1 + 3 * TD_STORE_ITEMS + 6];
	size_t pos = 0;
	const unsigned char* owned = seat ? td_seat_store_level[seat] : td_store_level;
	int zc = seat ? td_seat_zc[seat] : td_zc;
	int wave = td_horde_running() ? td_horde_wave() : 0;
	int phase = td_horde_running() ? td_horde_phase() : 0;
	int core_hp = td_horde_running() ? td_horde_core_hp() : 0;
	int core_max = td_horde_running() ? td_horde_core_max_hp() : 0;
	const int weapon = seat ? (int)td_seat_weapon[seat] : (int)td_player.weapon;
	const int grenades = seat ? td_seat_grenades[seat] : td_player_grenades;
	const int blocks = seat ? td_seat_blocks[seat] : td_player_blocks;
	int owned_count = 0;

	if(zc < 0)
		zc = 0;
	if(zc > 65535)
		zc = 65535;
	if(core_hp > 65535)
		core_hp = 65535;
	if(core_max > 65535)
		core_max = 65535;
	if(td_store_seat_sent_any[seat]
	   && td_store_seat_sent_zc[seat] == zc && td_store_seat_sent_wave[seat] == wave
	   && td_store_seat_sent_phase[seat] == phase && td_store_seat_sent_core[seat] == core_hp
	   && td_store_seat_sent_core_max[seat] == core_max
	   && td_store_seat_sent_weapon[seat] == weapon
	   && td_store_seat_sent_grenades[seat] == grenades
	   && td_store_seat_sent_blocks[seat] == blocks
	   && now < td_store_seat_resend[seat]
	   && memcmp(td_store_seat_sent_level[seat], owned, sizeof(td_store_level)) == 0)
		return;
	td_store_seat_sent_zc[seat] = zc;
	td_store_seat_sent_wave[seat] = wave;
	td_store_seat_sent_phase[seat] = phase;
	td_store_seat_sent_core[seat] = core_hp;
	td_store_seat_sent_core_max[seat] = core_max;
	td_store_seat_sent_weapon[seat] = weapon;
	td_store_seat_sent_grenades[seat] = grenades;
	td_store_seat_sent_blocks[seat] = blocks;
	memcpy(td_store_seat_sent_level[seat], owned, sizeof(td_store_level));
	td_store_seat_sent_any[seat] = 1;
	td_store_seat_resend[seat] = now + 5.0;

	buf[pos++] = SMOKE_PACKET_ID;
	buf[pos++] = SMOKE_SUB_STORE;
	td_put_u16le(buf + pos, (unsigned)zc);
	pos += 2;
	buf[pos++] = (unsigned char)wave;
	buf[pos++] = (unsigned char)phase;
	td_put_u16le(buf + pos, (unsigned)core_hp);
	pos += 2;
	td_put_u16le(buf + pos, (unsigned)core_max);
	pos += 2;
	buf[pos++] = (unsigned char)(weapon % 3);
	buf[pos++] = (unsigned char)grenades;
	buf[pos++] = (unsigned char)blocks;
	/* the owned rungs first their count, then the pairs themselves */
	for(int k = 0; k < TD_STORE_ITEMS && owned_count < 64; ++k) {
		if(!owned[k])
			continue;
		++owned_count;
	}
	buf[pos++] = (unsigned char)owned_count;
	owned_count = 0;
	for(int k = 0; k < TD_STORE_ITEMS && owned_count < 64; ++k) {
		if(!owned[k])
			continue;
		buf[pos++] = (unsigned char)k;
		buf[pos++] = owned[k];
		++owned_count;
	}
	/* the prices the purse pays, one pair a card: what the wire says
	   is what the buy charges, and the shelf can never show another
	   number */
	buf[pos++] = (unsigned char)(TD_STORE_ITEMS < 64 ? TD_STORE_ITEMS : 64);
	for(int k = 0; k < TD_STORE_ITEMS && k < 64; ++k) {
		int ask = td_store_catalog[k].price;
		if(ask < 0)
			ask = 0;
		if(ask > 65535)
			ask = 65535;
		buf[pos++] = (unsigned char)k;
		td_put_u16le(buf + pos, (unsigned)ask);
		pos += 2;
	}
	/* the core's own cell: a ground of 0 says a world with no core */
	if(td_core_valid) {
		td_put_u16le(buf + pos, (unsigned)td_core_x);
		td_put_u16le(buf + pos + 2, (unsigned)td_core_y);
		buf[pos + 4] = (unsigned char)td_core_top_z;
		buf[pos + 5] = (unsigned char)td_core_ground_z;
	} else {
		memset(buf + pos, 0, 6);
	}
	pos += 6;
	td_send_seat(seat, buf, pos);
}

/* ------------------------------------------------------------------ */
/* the ways in: trails as paths                                         */
/* ------------------------------------------------------------------ */

/* The reading's waypoints, compressed the source's own way: a point
   at every bend, at every leave of the level, and at every run the
   byte's own stay; the two ends always, whatever rhythm they fall
   on. */
static int td_compress_waypoints(const td_horde_cell* cells, int n, td_trail_point* out) {
	static const int kDrift = 2;
	static const int kStay = 100;
	int run = 0, m = 0;
	if(n <= 0)
		return 0;
	out[m].x = cells[0].x;
	out[m].y = cells[0].y;
	out[m].z = cells[0].z;
	++m;
	run = 0;
	for(int k = 1; k + 1 < n; ++k) {
		const td_horde_cell* prev = &cells[k - 1];
		const td_horde_cell* here = &cells[k];
		const td_horde_cell* next = &cells[k + 1];
		int bend = here->x - prev->x != next->x - here->x ||
		           here->y - prev->y != next->y - here->y;
		int left_level = here->z > out[m - 1].z + kDrift ||
		                 here->z + kDrift < out[m - 1].z;
		++run;
		if((bend || left_level || run >= kStay) && m < TD_TRAIL_MAX) {
			out[m].x = here->x;
			out[m].y = here->y;
			out[m].z = here->z;
			++m;
			run = 0;
		}
	}
	if(m < TD_TRAIL_MAX) {
		out[m].x = cells[n - 1].x;
		out[m].y = cells[n - 1].y;
		out[m].z = cells[n - 1].z;
		++m;
	}
	return m;
}

/* One path, said whole: [0x7F][2][corner][r][g][b][count][first
   xyz][deltas]. A count past the byte is the count it is sent as. */
static void td_write_path(int corner, const td_trail_point* pts, int n) {
	unsigned char buf[7 + 5 + 3 * TD_TRAIL_MAX];
	size_t pos = 0;
	int count = n > 255 ? 255 : n;
	const uint32_t rgb = td_front_colour[corner];
	buf[pos++] = SMOKE_PACKET_ID;
	buf[pos++] = SMOKE_SUB_PATH;
	buf[pos++] = (unsigned char)corner;
	buf[pos++] = (unsigned char)((rgb >> 16) & 0xFFu);
	buf[pos++] = (unsigned char)((rgb >> 8) & 0xFFu);
	buf[pos++] = (unsigned char)(rgb & 0xFFu);
	buf[pos++] = (unsigned char)count;
	if(count > 0) {
		td_put_u16le(buf + pos, (unsigned)pts[0].x);
		td_put_u16le(buf + pos + 2, (unsigned)pts[0].y);
		buf[pos + 4] = (unsigned char)pts[0].z;
		pos += 5;
		for(int k = 1; k < count; ++k) {
			int dx = pts[k].x - pts[k - 1].x;
			int dy = pts[k].y - pts[k - 1].y;
			int dz = pts[k].z - pts[k - 1].z;
			if(dx > 127) dx = 127;
			if(dx < -128) dx = -128;
			if(dy > 127) dy = 127;
			if(dy < -128) dy = -128;
			if(dz > 127) dz = 127;
			if(dz < -128) dz = -128;
			buf[pos++] = (unsigned char)(int8_t)dx;
			buf[pos++] = (unsigned char)(int8_t)dy;
			buf[pos++] = (unsigned char)(int8_t)dz;
		}
	}
	td_send_raw(buf, pos);
}

/* The ways in, one a front, the source's own reading: the walking
   wave's way read from its pack's own head - the leader nearest the
   core on ground it stands on - and the waiting world's from the
   corner anchors; the sealed way in to the spade's trace when the
   legs' own cannot reach it; the doorstep trimmed of the core's own
   column. A reading that has not changed is not said again until the
   set's refresh comes due; a front that fell out of the reading is
   owed its empty path. */
static void td_route_reading(int wave, int walking) {
	static td_horde_cell cells[4096];
	static td_trail_point pts[TD_TRAIL_MAX];
	int nf = td_horde_fronts(wave);
	int seen[TD_H_SITES];
	const double now = td_world_time;
	const int again = now >= td_trail_resend_next;

	if(again)
		td_trail_resend_next = now + 5.0;
	for(int c = 0; c < TD_H_SITES; ++c)
		seen[c] = 0;

	for(int r = 0; r < nf; ++r) {
		const int corner = td_horde_ranked_corner(r);
		int sx = 0, sy = 0, have_start = 0, n;
		if(corner < 0 || corner >= TD_H_SITES)
			continue;
		seen[corner] = 1;
		if(walking) {
			/* this pack's own head: the nearest to the core of the
			   leaders its corner raised, on the ground it stands on */
			td_zombie* head = NULL;
			int head_fd = -1;
			for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
				td_zombie* q = &td_zombies[k];
				int qx, qy, qz, fd;
				if(!q->used || !q->alive || q->ahead_id >= 0)
					continue;
				if(q->spawn_corner != corner)
					continue;
				if(q->body.airborne)
					continue; /* no print is set in the air */
				qx = (int)floorf(q->body.pos.x);
				qy = (int)floorf(q->body.pos.y);
				qz = (int)floorf(q->body.pos.z + 2.25F);
				fd = td_horde_distance_at(qx, qy, qz);
				if(fd < 0 || (head && fd >= head_fd))
					continue;
				head = q;
				head_fd = fd;
			}
			if(head) {
				sx = (int)floorf(head->body.pos.x);
				sy = (int)floorf(head->body.pos.y);
				have_start = 1;
			}
		}
		if(!have_start && !td_horde_corner_anchor(corner, &sx, &sy))
			continue;
		n = td_horde_trace_route(sx, sy, cells, (int)(sizeof(cells) / sizeof(cells[0])));
		if(n <= 0 && td_horde_dig_enabled())
			n = td_horde_trace_dig(sx, sy, cells, (int)(sizeof(cells) / sizeof(cells[0])));
		/* the doorstep trimmed: the core's own column is where the
		   way ends, not a tread of it */
		while(n > 0 && cells[n - 1].x == td_core_x && cells[n - 1].y == td_core_y)
			--n;
		if(n <= 0)
			continue;
		{
			int m = td_compress_waypoints(cells, n, pts);
			int unchanged = td_trail_sent_any[corner] &&
			                td_trail_sent_n[corner] == m;
			if(unchanged) {
				for(int k = 0; k < m; ++k)
					if(td_trail_sent[corner][k].x != pts[k].x ||
					   td_trail_sent[corner][k].y != pts[k].y ||
					   td_trail_sent[corner][k].z != pts[k].z) {
						unchanged = 0;
						break;
					}
			}
			td_trail_sent_any[corner] = 1;
			td_trail_sent_n[corner] = m;
			memcpy(td_trail_sent[corner], pts, (size_t)m * sizeof(pts[0]));
			if(unchanged && !again)
				continue;
			td_write_path(corner, pts, m);

		}
	}
	/* the fronts that fell out of the reading are owed their empty
	   path, that the client takes their line off the air */
	for(int c = 0; c < TD_H_SITES; ++c) {
		if(seen[c] || !td_trail_sent_any[c])
			continue;
		td_write_path(c, NULL, 0);
		td_trail_sent_any[c] = 0;
		td_trail_sent_n[c] = 0;
	}
}

/* Every way in's line taken off the air at once: victory and defeat
   alike leave no way in worth drawing. */
static void td_clear_trails(void) {
	for(int c = 0; c < TD_H_SITES; ++c) {
		if(!td_trail_sent_any[c])
			continue;
		td_write_path(c, NULL, 0);
		td_trail_sent_any[c] = 0;
		td_trail_sent_n[c] = 0;
	}
}

/* ------------------------------------------------------------------ */
/* the horde's own tick: the phases said, the waves raised              */
/* ------------------------------------------------------------------ */

/* The test bench's broom: every walker of the standing wave put
   down, the core mended whole, and a defeat called off with it. */
static void td_clear_wave_host(void) {
	const int defeated = td_horde_phase() == TD_HORDE_DEFEAT;
	int down = 0;
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		if(z->used && z->alive) {
			td_kill_zombie(z, -1, TD_KILL_FALL);
			++down;
		}
	}
	/* the balls are removed with the wave; the boss's own tick sends
	   the empty whole right after */
	{
		int balls_down = 0;
		for(int k = 0; k < TD_BOSS_MAX; ++k)
			if(td_bosses[k].used && td_bosses[k].alive)
				++balls_down;
		memset(td_bosses, 0, sizeof(td_bosses));
		td_boss_full_next = 0.0;
		/* the paint the wave's balls laid goes with them: no bolt
		   owed, no pool left burning */
		td_acid_reset();
		if(balls_down > 0)
			td_send_chat(balls_down > 1
			             ? "The balls sweep out with the wave."
			             : "The ball sweeps out with the wave.");
	}
	td_horde_clear_wave(td_world_time);
	{
		char text[96];
		snprintf(text, sizeof(text), "%d down; the core mends to %d", down, td_horde_core_hp());
		td_send_chat(text);
	}
	(void)defeated;
}

/* Boss waves: from the twentieth wave, each further wave of ten
   stands bosses in place of every walker the wave would
   otherwise have raised - one at 20, two at 30, one more per
   ten waves after that. */
static int td_ball_wave_count(int wave) {
	if(wave < 20 || wave % 10 != 0)
		return 0;
	return wave / 10 - 1;
}

/* The bosses still on their feet, as the horde reads them every
   tick: a boss wave clears the tick its last boss dies, and a
   boss wave just born keeps its hold. */
static int td_boss_standing(void) {
	int n = 0;
	int k;
	for(k = 0; k < TD_BOSS_MAX; ++k) {
		if(td_bosses[k].used && td_bosses[k].alive)
			++n;
	}
	return n;
}

/* The specials a wave stands, drawn at its start from the tuning
   tables: one or more brutes queue here and take the due treads of
   the wave, one by one, beside the grunts. Only the kinds whose own
   stone has landed join the plan - each brute flips its kind on as
   its stone stands - so a wave never walks a mind the port owes
   nothing to yet. */
static int td_special_due[TD_SPECIAL_DUE_MAX];
static int td_special_due_n = 0;
static const int td_special_live[TD_SPECIAL_COUNT] = {1, 1, 1, 1, 1, 0};

/* The plan itself, the source's own arithmetic: the chance kinds roll
   a percentile a place a wave, the percentile itself climbing a notch
   a wave, and the rolls growing by the tuning; the count kinds stand
   one on their first wave and each every_wave after it, and every
   wave from the grow_wave on, one more standing each grow_every,
   held at the cap the tuning says, when it says one at all. A wave
   that cannot walk holds no brutes. */
static void td_plan_specials(void) {
	const int wave = td_horde_wave();
	int k;
	td_special_due_n = 0;
	if(td_horde_placed() == 0)
		return;   /* no way in: a wave that cannot walk holds no brutes */
	for(k = 0; k < TD_SPECIAL_COUNT; ++k) {
		const td_special_tuning* s = &td_specials[k];
		int want = 0;
		if(!td_special_live[k])
			continue;
		if(k == TD_SPECIAL_BOOMER)
			continue;   /* it comes with its own rounds, never a plan */
		if(wave < s->first_wave)
			continue;
		if(s->chance > 0) {
			int pct = s->chance + s->chance_grow * (wave - s->first_wave);
			int rolls = 1;
			int roll;
			if(pct > 100)
				pct = 100; /* the percentile climbs no past the hundred */
			if(s->rolls_wave > 0 && s->rolls_every > 0
			   && wave >= s->rolls_wave)
				rolls = 2 + (wave - s->rolls_wave) / s->rolls_every;
			for(roll = 0; roll < rolls; ++roll)
				if((int)(td_rng() % 100u) < pct)
					++want;
		} else {
			const int stands = (s->grow_wave > 0 && wave >= s->grow_wave)
				|| s->every_wave <= 0
				|| (wave - s->first_wave) % s->every_wave == 0;
			if(stands) {
				want = 1;
				if(s->grow_wave > 0 && wave >= s->grow_wave
				   && s->grow_every > 0) {
					/* the climb counts its steps from the wave the
					   growth itself begins, and a grows_to of zero
					   says the climb never tops out */
					want = 1 + (wave - s->grow_wave) / s->grow_every;
					if(s->grows_to > 0 && want > s->grows_to)
						want = s->grows_to;
				}
			}
		}
		for(int j = 0; j < want && td_special_due_n < TD_SPECIAL_DUE_MAX; ++j)
			td_special_due[td_special_due_n++] = k;
	}
}

static void td_horde_host_tick(void) {
	const double now = td_world_time;
	td_horde_spawn_at due[TD_H_MAX_ZOMBIES];

	/* the boss count of the next wave, set before the wave spawns,
	   for the spawning itself consumes it: a boss wave stands
	   bosses alone - no walker walks it */
	if(td_horde_phase() != TD_HORDE_WAVE) {
		td_horde_ball_wave_next(td_ball_wave_count(td_horde_wave() + 1));
		/* the boomer's own round is thinned to its scale while the
		   wave still waits: each tread of it walks a boomer, and a
		   round of boomers alone stands no grunt's size */
		td_horde_set_wave_scale(td_boomer_wave(td_horde_wave() + 1)
		                        ? TD_BOOMER_WAVE_SCALE : 100);
	}
	/* the standing-boss count, published BEFORE the horde reads
	   it in its tick: a count published after would read the
	   not-yet-spawned bosses as zero, and the wave would clear
	   under them */
	td_horde_balls_standing(td_boss_standing());
	td_horde_tick(now);

	/* the safety net: the rare wave that neither falls nor wins would
	   hold the game hostage - once the clock the wave was born holding
	   runs out, the net takes it here */
	if(td_horde_safety_fired() && !td_boss_standing()) {
		td_send_chat("The safety net takes the wave: it stood too long.");
		td_clear_wave_host();
	}

	{
		const int ph = td_horde_phase();
		if(ph != td_horde_told) {
			td_horde_told = ph;
			switch(ph) {
				case TD_HORDE_WAVE:
					if(td_horde_wave() > td_horde_wave_told) {
						char text[96];
						td_horde_wave_told = td_horde_wave();
						/* new packs: the tails and the ways in owed
						   at once */
						for(int k = 0; k < TD_H_SITES; ++k)
							td_pack_tail[k] = -1;
						td_route_next = 0.0;
						{
							const int balls = td_ball_wave_count(td_horde_wave());
							if(balls > 0) {
								/* the bosses stand at the fronts' anchors,
								   one per front, and the wave is the
								   bosses' alone */
								const int pool = td_horde_spawn_pool();
								int k;
								for(k = 0; pool > 0 && k < balls; ++k) {
									const int corner =
										td_horde_ranked_corner(k % pool);
									int ax = -1, ay = -1;
									float at[3];
									if(!td_horde_corner_anchor(corner, &ax, &ay)
									   && !td_horde_spawn_site(corner, &ax, &ay))
										continue; /* neither door nor corner */
									/* z handed to the sky: the spawn itself
									   grounds the ball on the column's own
									   top surface */
									at[0] = (float)ax + 0.5f;
									at[1] = (float)ay + 0.5f;
									at[2] = 0.0f;
									td_boss_spawn(at);
								}
								/* the whole owed at once, so a latecomer
								   sees the wave's own balls */
								td_boss_full_next = 0.0;
								snprintf(text, sizeof(text),
								         "Wave %d: %d boss%s coming",
								         td_horde_wave(), balls,
								         balls > 1 ? "es" : "");
							} else if(td_horde_placed() == 0) {
								/* the walk priced every corner and none
								   of them stands on it */
								snprintf(text, sizeof(text), "Wave %d: no way in the walk can take", td_horde_wave());
							} else {
								td_plan_specials();
								snprintf(text, sizeof(text), "Wave %d: %d zombies coming", td_horde_wave(), td_horde_placed());
							}
						}
						td_send_chat(text);
						/* a wave the run stands past the book is a
						   record the moment it rises */
						td_note_score_wave(td_horde_wave());
					}
					break;
				case TD_HORDE_INTERMISSION: {
					char text[96];
					td_route_next = 0.0;
					snprintf(text, sizeof(text), "Wave cleared; the core mends to %d", td_horde_core_hp());
					td_send_chat(text);
					/* the pay of the wave: a bonus that climbs with it,
					   the purse the richer for the wave it stood */
					{
						const int bonus =
						    (int)((float)(TD_STORE_WAVE_BONUS
						                  + td_horde_wave())
						          * td_difficulty_wave_pay() + 0.5f);
						int s;
						td_zc += bonus;
						for(s = 1; s < TD_COOP_MAX; ++s) {
							if(td_seats[s])
								td_seat_zc[s] += bonus;
						}
						snprintf(text, sizeof(text), "Wave bonus: +%d Zedcreds.", bonus);
						td_send_chat(text);
					}
					break;
				}
				case TD_HORDE_VICTORY:
					td_send_chat("Every wave is down. Victory!");
					td_trail_resend_next = 0.0;
					break;
				case TD_HORDE_DEFEAT:
					td_send_chat("The core has fallen. Defeat.");
					td_trail_resend_next = 0.0;
					break;
				default:
					td_route_next = 0.0; /* a restarted world says its way in at once */
					break;
			}
		}

		/* the way in said, every blink of 0.8 s while the world
		   waits or walks; taken off the air whole otherwise */
		if(ph == TD_HORDE_PREP || ph == TD_HORDE_INTERMISSION || ph == TD_HORDE_WAVE) {
			if(now >= td_route_next) {
				td_route_next = now + 0.8;
				td_route_reading(td_horde_wave() + (ph == TD_HORDE_WAVE ? 0 : 1), ph == TD_HORDE_WAVE);
			}
		} else {
			if(now >= td_trail_resend_next) {
				td_trail_resend_next = now + 5.0;
				td_clear_trails();
			}
		}
	}

	/* the store's own word: the purse, said on change and every
	   five seconds, the same clock the trails keep; every seat
	   hears its own purse said its own way */
	{
		int seat;
		for(seat = 0; seat < TD_COOP_MAX; ++seat) {
			if(!td_seats[seat])
				continue;
			if(seat ? !td_seat_ext_smoke[seat] : !td_ext_smoke)
				continue;
			td_store_state_send(seat, now);
		}
	}

	/* the spawns due: the wave's walkers rise on their floors */
	{
		int n;
		while((n = td_horde_take_due(due, TD_H_MAX_ZOMBIES, now)) > 0) {
			for(int k = 0; k < n; ++k) {
				/* a brute of the queue stands for a grunt: it takes
				   this tread itself, the place a grunt was to walk -
				   a walker of the wave either way, and never a wave
				   grown fat by its own specials. The healer alone
				   waits a heel: when the tread leads a corner's line
				   it stands for a grunt instead, for the road keeps
				   its own guide, and the healer joins the pack its
				   shadow finds. */
				if(td_special_due_n > 0) {
					const int kind = td_special_due[0];
					const int corner = due[k].corner;
					const int lead = corner >= 0
						&& td_pack_tail[corner] < 0;
					if(kind == TD_SPECIAL_HEALER && lead) {
						td_spawn_zombie(&due[k], -1, 0);
					} else {
						int j;
						td_spawn_zombie(&due[k], kind, 0);
						--td_special_due_n;
						for(j = 0; j < td_special_due_n; ++j)
							td_special_due[j] = td_special_due[j + 1];
					}
				} else if(td_boomer_wave(td_horde_wave())) {
					/* the round is the boomer's own: each tread a
					   boomer, its spawn thinned to its own scale */
					td_spawn_zombie(&due[k], TD_SPECIAL_BOOMER, 0);
				} else {
					td_spawn_zombie(&due[k], -1, 0);
				}
			}
		}
	}
	td_free_dead_zombies();
}

/* ------------------------------------------------------------------ */
/* the world's own tick                                                 */
/* ------------------------------------------------------------------ */

/* The world update, ten a second: every body the client knows, ids
   0 through 250, a slot a 24 bytes, the person's own seat zeroed for
   the client steps its own self. */
static void td_world_update(void) {
	static unsigned char buf[1 + 24 * (TD_ZOMBIE_ID_FIRST + TD_ZOMBIE_MAX)];
	size_t pos = 0;
	buf[pos++] = PACKET_WORLDUPDATE_ID;
	/* the table first, each seat at its own id: the wire's own
	   order puts no seat's word on a walker and no walker's word
	   on a seat. The host between its reports, a fellow at its
	   own last said step */
	{
		int seat;
		for(seat = 0; seat < TD_COOP_MAX; ++seat) {
			const int here = seat == 0
				? (td_player.spawned && td_player.alive)
				: (td_seats[seat] != NULL && td_seat_alive[seat]
				   && td_seat_pos_known[seat]);
			if(here) {
				if(seat == 0) {
					td_put_vec3(buf + pos, td_player.body.pos.x,
					            td_player.body.pos.y, td_player.body.pos.z);
					td_put_vec3(buf + pos + 12, td_player.body.ori.x,
					            td_player.body.ori.y, td_player.body.ori.z);
				} else {
					td_put_vec3(buf + pos, td_seat_pos[seat][0],
					            td_seat_pos[seat][1], td_seat_pos[seat][2]);
					td_put_vec3(buf + pos + 12, td_seat_ori[seat][0],
					            td_seat_ori[seat][1], td_seat_ori[seat][2]);
				}
			} else {
				memset(buf + pos, 0, 24);
			}
			pos += 24;
		}
	}
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		const td_zombie* z = &td_zombies[k];
		if(z->used && z->alive) {
			td_put_vec3(buf + pos, z->body.pos.x, z->body.pos.y, z->body.pos.z);
			td_put_vec3(buf + pos + 12, z->body.ori.x, z->body.ori.y, z->body.ori.z);
		} else {
			memset(buf + pos, 0, 24);
		}
		pos += 24;
	}
	td_send_raw_unreliable(buf, pos);
}

/* One step of the world, 1/60 s, the source's own order: the steer,
   the input bits said, the swings cleared, the bodies stepped, the
   teeth, the falls - and the horde's own tick after the lot. */
static void td_world_tick(void) {
	const double now = td_world_time;

	/* the hunt's own name, read fresh every tick: nobody hunting or
	   nobody living means no name, and the hunters stand down */
	td_hunt_vote();

	/* the field follows the name the vote drew: a flood from the
	   person's own column the moment they take a cell, once a second
	   while they hold it, and the hunt stands down with the name */
	{
		float hpos[3];
		if(td_hunt_focus >= 0 && td_person_pos(td_hunt_focus, hpos))
			td_horde_hunt_follow((int)floorf(hpos[0]),
			                     (int)floorf(hpos[1]), now);
		else
			td_horde_hunt_follow(-1, -1, now);
	}

	/* the fallen rise again on their own clock: the spawn's own word,
	   the client's coin only a countdown beside it */
	if(!td_player.alive && td_respawn_at >= 0.0 && now >= td_respawn_at) {
		td_respawn_at = -1.0;
		td_spawn_player();
	}

	/* the core's own mender, on its own clock: a hand held on the
	   core's ground gives the whole of what a restock holds */
	td_core_mend_tick();

	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		if(!z->used || !z->alive)
			continue;
		td_steer_zombie(z);
		td_spitter_tick(z);
		td_boomer_tick(z);
		/* what a player's own client would tell everybody, the horde
		   tells for it: the clients animate its walk by it */
		{
			const unsigned f = (z->input.mf ? 1u : 0u) | (z->input.mb ? 2u : 0u) |
			                   (z->input.ml ? 4u : 0u) | (z->input.mr ? 8u : 0u) |
			                   (z->input.jump ? 16u : 0u);
			if(f != z->net_input) {
				unsigned char buf[3];
				z->net_input = f;
				buf[0] = PACKET_INPUTDATA_ID;
				buf[1] = (unsigned char)z->id;
				buf[2] = (unsigned char)f;
				td_send_raw_unreliable(buf, sizeof(buf));
			}
			if(z->swing_shown && now >= z->swing_until) {
				unsigned char buf[3];
				z->swing_shown = 0;
				buf[0] = PACKET_WEAPONINPUT_ID;
				buf[1] = (unsigned char)z->id;
				buf[2] = 0;
				td_send_raw_unreliable(buf, sizeof(buf));
			}
		}
	}

	/* the bodies stepped, the zombies' own 1/60 */
	for(int k = 0; k < TD_ZOMBIE_MAX; ++k) {
		td_zombie* z = &td_zombies[k];
		td_physics_step_result r;
		if(!z->used || !z->alive)
			continue;
		/* a leaper in flight is steered server side: the arc is
		   handled here, before the world steps the body */
		if(z->leap_stage == 1 || z->leap_stage == 3)
			td_leap_fly(z);
		z->input.holding_gun = 0;
		z->input.secondary_fire = 0;
		z->input.move_scale = 1.0F;
		r = td_physics_step(&z->body, &z->input, (float)TD_TICK);
		z->input.jump = 0;
		(void)r; /* the fallen have no fear of falling */
		if(z->body.pos.z > 64.0F || !td_is_finite_float(z->body.pos.x) ||
		   !td_is_finite_float(z->body.pos.y) || !td_is_finite_float(z->body.pos.z)) {
			td_kill_zombie(z, -1, TD_KILL_FALL);
			continue;
		}
		td_zombie_bite(z);
	}

	/* the person: the report's own body, stepped between the words */
	if(td_player.spawned && td_player.alive) {
		td_physics_step_result r;
		td_player.input.holding_gun = td_player.tool == TD_TOOL_WEAPON;
		td_player.input.secondary_fire = td_player.secondary;
		td_player.input.move_scale = 1.0F;
		r = td_physics_step(&td_player.body, &td_player.input, (float)TD_TICK);
		td_player.input.jump = 0;
		if(r.fall_damage > 0)
			td_set_player_hp(td_player.hp - r.fall_damage, TD_KILL_FALL, 0.0F, 0.0F, 0.0F);
		if(td_player.alive &&
		   (td_player.body.pos.z > 64.0F || !td_is_finite_float(td_player.body.pos.x) ||
		    !td_is_finite_float(td_player.body.pos.y) || !td_is_finite_float(td_player.body.pos.z)))
			td_kill_player(-1, TD_KILL_FALL);
	}

	/* the reload's own answer, on its own clock: by now the hand has
	   filled the magazine, so the answer leaves the clip as the hand
	   left it and gives the reserve it spent back in full. A hand
	   that changed guns never hears the old hand's answer, and the
	   bench hears none at all */
	if(td_reload_reply_at >= 0.0 && now >= td_reload_reply_at) {
		td_reload_reply_at = -1.0;
		if(td_player.weapon == td_reload_reply_gun && td_player.alive)
			td_restock_player();
	}

	/* the ball's own read, on the gun's own clock: the walkers take
	   the client's own Hit word now, and the boss alone owns no hit
	   feed - its read rides the shot alone */
	if(td_player.spawned && td_player.alive && td_player.tool == TD_TOOL_WEAPON &&
	   td_player.primary && now >= td_player.next_shot) {
		const td_gun_spec* gun =
			&td_guns[td_player.weapon % 3][td_gun_tier()];
		td_player.next_shot = now + gun->delay;
		td_boss_shot_host();
		/* no restock behind a shot: the magazine is the client's
		   own count to spend, its own reload to run - the store's
		   purchase and the rise are the only words that refill */
	}

	/* the fellows' own rounds, cast the same beat the host's are:
	   the seat alive, standing somewhere the table knows, its
	   gun held and its trigger down, each on its own gun's clock */
	{
		int seat;
		for(seat = 1; seat < TD_COOP_MAX; ++seat) {
			const td_gun_spec* gun;
			if(!td_seats[seat] || !td_seat_alive[seat]
			   || !td_seat_pos_known[seat])
				continue;
			if(td_seat_tool[seat] != TD_TOOL_WEAPON
			   || !td_seat_primary[seat]
			   || now < td_seat_next_shot[seat])
				continue;
			gun = &td_guns[td_seat_weapon[seat] % 3]
			       [td_seat_gun_tier(seat)];
			td_seat_next_shot[seat] = now + gun->delay;
			td_boss_shot_seat(seat);
		}
	}

	/* the sentries' own beat, then the horde's, after the world's step */
	td_turret_tick(now);
	/* the ball rolls between the sentries and the pack: its own beat,
	   after the guns that shoot it, before the pack it walks among */
	td_boss_tick();
	/* the acid the ball spat keeps its own clock, the bolts it owes
	   bursting and the paint melting whoever still stands in it */
	td_acid_tick(td_world_time);
	/* the healer works among the pack at the pool's own beat, its beds
	   and its mend, after the paint it walks among */
	td_healer_tick(td_world_time);
	/* the heads the ball spat keep their own clock too: the ride
	   out, the fuse, the burst that bites the sentries */
	td_head_tick(td_world_time);
	td_nade_tick(td_world_time);
	td_horde_host_tick();
}

/* ------------------------------------------------------------------ */
/* the packets of the client                                           */
/* ------------------------------------------------------------------ */

/* One packet from the client, read and answered. */
/* A fellow's rise: the word their own client spoke, seated under
   their own name near the core the table defends. The whole table
   hears the rise, and the newcomer hears the host's seat when the
   host already stands. */
static void td_spawn_guest(int seat, const unsigned char* data, size_t len) {
	const size_t header = 1 + 1 + 1 + 1 + 4 + 1 + 1 + 1;
	unsigned char color[5];
	unsigned char create[1 + 3 + 12 + TD_SERVER_MAX_NAME + 1];
	size_t pos = 0;
	size_t name_len;
	float x = 256.0F, y = 256.0F, z = 3.0F;
	if(len < 1 + header + 1)
		return;
	{
		const unsigned char* body = data + 1;
		/* the team the fellow sits on, the word the ping and the
		   telling keep */
		td_seat_team[seat] = data[2] > 1 ? TD_TEAM_SPECTATOR : data[2];
		/* the bench: a fellow who joins to watch does not rise. The
		   host's own bench is alive = 0 and so is this one: the
		   teeth leave it alone, the store refuses it a card, and no
		   shot or grenade of its own lands on the field. */
		td_seat_alive[seat] = td_seat_team[seat] == TD_TEAM_SPECTATOR ? 0 : 1;
		td_seat_blue[seat] = body[8];
		td_seat_green[seat] = body[9];
		td_seat_red[seat] = body[10];
		name_len = len - 1 - header;
		if(name_len > TD_SERVER_MAX_NAME)
			name_len = TD_SERVER_MAX_NAME;
		memcpy(td_seat_name[seat], body + header, name_len);
		td_seat_name[seat][name_len] = 0;
		td_seat_weapon[seat] = data[3] > 2 ? 0 : data[3];
		/* the hand the seat rises with: the gun held first, the
		   trigger at rest, the shot's clock empty */
		td_seat_tool[seat] = TD_TOOL_WEAPON;
		td_seat_primary[seat] = 0;
		td_seat_next_shot[seat] = 0.0;
		/* the purse opens at the seat's own first rise, the same
		   opening stake the host's purse gets */
		if(!td_seat_zc_staked[seat]) {
			td_seat_zc_staked[seat] = 1;
			td_seat_zc[seat] = TD_STORE_START;
			td_seat_store_level[seat][25] = 1; /* rifle_lvl1 */
			td_seat_store_level[seat][28] = 1; /* smg_lvl1 */
			td_store_seat_resend[seat] = 0.0;
		}
	}
	if(td_core_valid && td_seat_team[seat] != TD_TEAM_SPECTATOR)
		td_defender_spawn(&x, &y, &z);

	/* the seat's own standing word starts where the table sees it
	   sit down, so the teeth read the seat from its first breath,
	   and the fall starts whole */
	td_seat_pos[seat][0] = x;
	td_seat_pos[seat][1] = y;
	td_seat_pos[seat][2] = z;
	td_seat_pos_known[seat] = 1;
	/* the seat rises whole: the pouch and the blocks it carries are
	   its own, and the ceiling the tough skin cards raised for it
	   stands over the rise */
	td_seat_hp[seat] = 100 + td_seat_max_hp_bonus[seat];
	if(td_seat_hp[seat] > 255)
		td_seat_hp[seat] = 255;
	/* preserve store-bought pouches across respawns; initialise only when
	   the seat has never risen before (values reset on disconnect). */
	if(td_seat_grenades[seat] == 0 && td_seat_blocks[seat] == 0) {
		td_seat_grenades[seat] = 3;
		td_seat_blocks[seat] = 50;
	}

	color[0] = PACKET_SETCOLOR_ID;
	color[1] = (unsigned char)seat;
	color[2] = td_seat_blue[seat];
	color[3] = td_seat_green[seat];
	color[4] = td_seat_red[seat];
	td_send_raw(color, sizeof(color));
	create[pos++] = PACKET_CREATEPLAYER_ID;
	create[pos++] = (unsigned char)seat;
	create[pos++] = data[3] > 2 ? 0 : data[3]; /* the weapon they wore in */
	create[pos++] = data[2] > 1 ? TD_TEAM_SPECTATOR : data[2];
	td_put_vec3(create + pos, x, y, z);
	pos += 12;
	{
		size_t n = strlen(td_seat_name[seat]);
		memcpy(create + pos, td_seat_name[seat], n);
		pos += n;
		create[pos++] = 0;
	}
	td_send_raw(create, pos);
	/* the host's own seat, told to the newcomer alone */
	if(td_player.spawned && td_player.team != TD_TEAM_SPECTATOR) {
		pos = 0;
		color[1] = 0;
		color[2] = td_player.blue;
		color[3] = td_player.green;
		color[4] = td_player.red;
		td_send_seat(seat, color, sizeof(color));
		create[pos++] = PACKET_CREATEPLAYER_ID;
		create[pos++] = 0;
		create[pos++] = td_player.weapon;
		create[pos++] = td_player.team;
		td_put_vec3(create + pos, td_player.body.pos.x,
		             td_player.body.pos.y, td_player.body.pos.z);
		pos += 12;
		{
			size_t n = strlen(td_player.name);
			memcpy(create + pos, td_player.name, n);
			pos += n;
			create[pos++] = 0;
		}
		td_send_seat(seat, create, pos);
	}
	td_flush();
}

/* ------------------------------------------------------------------ */
/* the pie menu (extension 0x31) and the teamplay word (48)            */
/* ------------------------------------------------------------------ */

/* The wheel the middle button opens, served whole: a menu a server
   sends replaces the client built-in rings entirely, ring for ring -
   so the Tower Defense ring is served first, the page the wheel
   opens on every time it is opened, and behind it the built-in rings
   are sent again, their words and their marks. A ring is six slices
   whatever fills them: the empty ones draw nothing and cannot be
   chosen. A slice is a chat line the client sends as the player
   picks it, on team chat or the whole server by its flag, and the
   client interprets none of it: the turret words and the wave word
   land in the command's own hands, the mark words carry the aimed
   place as their first numbers, and the rest are chat as they
   always were. The context bits are what the crosshair is on when
   the wheel opens, as the client numbers them. */
#define TD_PIE_BLOCK 1
#define TD_PIE_TEAMMATE 2
#define TD_PIE_ENEMY 4
#define TD_PIE_SPECTATOR 8
#define TD_PIE_DEAD 16
#define TD_PIE_SKY 32
#define TD_PIE_WORLD (TD_PIE_BLOCK | TD_PIE_SKY)
#define TD_PIE_PLAYER (TD_PIE_TEAMMATE | TD_PIE_ENEMY)

typedef struct td_pie_slice_def {
	const char* text;
	const char* label;
	const char* tooltip;
	int global;
} td_pie_slice_def;

typedef struct td_pie_ring_def {
	unsigned char contexts;
	const char* theme;
	td_pie_slice_def slices[6];
} td_pie_ring_def;

static const td_pie_ring_def td_pie_rings[] = {
	{TD_PIE_BLOCK | TD_PIE_TEAMMATE | TD_PIE_ENEMY | TD_PIE_SPECTATOR
	 | TD_PIE_DEAD | TD_PIE_SKY,
	 "Tower Defense",
	 {{"/turret1", "Turret 1", "buys a tier 1 sentry", 0},
	  {"/turret2", "Turret 2", "buys a tier 2 sentry", 0},
	  {"/turret3", "Turret 3", "buys a tier 3 sentry", 0},
	  {"/turretremove", "Take down", "takes down your sentries", 0},
	  {"/clearwave", "Clear wave",
	   "Deactivates score tracking for this run", 0},
	  {"/tips", "Tips", "raises the mode's own page", 0}}},
	{TD_PIE_BLOCK,
	 "Point",
	 {{"/pingmark %h Enemy Here!", "Enemy Here!", "", 0},
	  {"/pingmark %h Tear It Down!", "Tear It Down!", "", 0},
	  {"/pingmark %h Watch This Spot", "Watch This Spot", "", 0},
	  {"/pingmark %h Go Here!", "Go Here!", "", 0},
	  {"/pingmark %h Let's Dig Here", "Let's Dig Here", "", 0},
	  {"/pingmark %h Help Me Build", "Help Me Build", "", 0}}},
	{TD_PIE_WORLD | TD_PIE_DEAD,
	 "Social",
	 {{"Affirmative", "", "", 0},
	  {"Thank You", "", "", 0},
	  {"Hi!", "", "", 0},
	  {"Negative", "", "", 0},
	  {"Sorry!", "", "", 0},
	  {"Help Me", "", "", 0}}},
	{TD_PIE_WORLD | TD_PIE_DEAD,
	 "Tactics",
	 {{"Attack!", "", "", 0},
	  {"Get the Intel!", "", "", 0},
	  {"Enemy Has the Intel!", "", "", 0},
	  {"Fall Back!", "", "", 0},
	  {"Regroup on Me", "", "", 0},
	  {"Defend the Intel!", "", "", 0}}},
	{TD_PIE_TEAMMATE,
	 "Warn",
	 {{"/pm %p Above You!", "Above You!", "", 0},
	  {"/pm %p On Your Right!", "On Your Right!", "", 0},
	  {"/pm %p Behind You!", "Behind You!", "", 0},
	  {"/pm %p Below You!", "Below You!", "", 0},
	  {"/pm %p Sniper on You!", "Sniper on You!", "", 0},
	  {"/pm %p On Your Left!", "On Your Left!", "", 0}}},
	{TD_PIE_TEAMMATE,
	 "Social",
	 {{"/pm %p Affirmative", "Affirmative", "", 0},
	  {"/pm %p Thank You", "Thank You", "", 0},
	  {"/pm %p Hi!", "Hi!", "", 0},
	  {"/pm %p Negative", "Negative", "", 0},
	  {"/pm %p Sorry!", "Sorry!", "", 0},
	  {"/pm %p Help Me", "Help Me", "", 0}}},
	{TD_PIE_TEAMMATE,
	 "Cooperate",
	 {{"/pm %p Follow Me", "Follow Me", "", 0},
	  {"/pm %p Cover Me", "Cover Me", "", 0},
	  {"/pm %p Let Me Through", "Let Me Through", "", 0},
	  {"/pm %p Stay Here", "Stay Here", "", 0},
	  {"/pm %p Boost Me Up", "Boost Me Up", "", 0},
	  {"/pm %p Help Me Build", "Help Me Build", "", 0}}},
	{TD_PIE_ENEMY,
	 "Taunt",
	 {{"I See You", "", "", 1},
	  {"Nice Try", "", "", 1},
	  {"Miss Me?", "", "", 1},
	  {"Too Easy", "", "", 1},
	  {"Behind You...", "", "", 1},
	  {"Say Goodbye", "", "", 1}}},
	{TD_PIE_PLAYER,
	 "Point",
	 {{"/pingmark %h Enemy Here!", "Enemy Here!", "", 0},
	  {"/pingmark %h Tear It Down!", "Tear It Down!", "", 0},
	  {"/pingmark %h Watch This Spot", "Watch This Spot", "", 0},
	  {"/pingmark %h Go Here!", "Go Here!", "", 0},
	  {"/pingmark %h Let's Dig Here", "Let's Dig Here", "", 0},
	  {"/pingmark %h Help Me Build", "Help Me Build", "", 0}}},
};

/* One string of the menu wire: a 0xFF the client takes for what
   follows is UTF-8, the bytes, and the NUL that ends them. Every
   text the menu serves is plain ASCII, which is UTF-8 as it
   stands. */
static void td_pie_string(unsigned char* buf, size_t size, size_t* pos,
                          const char* s) {
	if(*pos >= size)
		return;
	buf[(*pos)++] = 0xFF;
	while(*s && *pos + 1 < size)
		buf[(*pos)++] = (unsigned char)*s++;
	if(*pos < size)
		buf[(*pos)++] = 0;
}

/* The whole menu on the wire, sub 0 of the pie packet: served whole
   or refused whole, and a byte too many at the end leaves the
   client the rings it ships with. */
static void td_send_pie_menu(int seat) {
	unsigned char buf[8192];
	const size_t rings = sizeof(td_pie_rings) / sizeof(td_pie_rings[0]);
	size_t pos = 0;
	size_t k, i;
	buf[pos++] = TD_PACKET_PIEMENU_ID;
	buf[pos++] = 0; /* the Menu sub packet */
	buf[pos++] = (unsigned char)rings;
	for(k = 0; k < rings; ++k) {
		const td_pie_ring_def* ring = &td_pie_rings[k];
		buf[pos++] = ring->contexts;
		buf[pos++] = 0; /* the theme own message id: none */
		td_pie_string(buf, sizeof(buf), &pos, ring->theme);
		for(i = 0; i < 6; ++i) {
			buf[pos++] = 0; /* the slice own message id: none */
			buf[pos++] = (unsigned char)(ring->slices[i].global ? 1 : 0);
			td_pie_string(buf, sizeof(buf), &pos, ring->slices[i].text);
			td_pie_string(buf, sizeof(buf), &pos, ring->slices[i].label);
			td_pie_string(buf, sizeof(buf), &pos, ring->slices[i].tooltip);
		}
	}
	td_send_seat(seat, buf, pos);
}

/* The teamplay word's own setting: the features the table serves,
   the whole of them, and the north the compass reads. */
static void td_send_teamplay_config(int seat) {
	unsigned char cfg[11];
	cfg[0] = TD_PACKET_TEAMPLAY_ID;
	cfg[1] = 0; /* Config */
	cfg[2] = 1 | 2 | 4; /* team ESP, pings, compass */
	td_put_f32le(cfg + 3, 0.0F); /* north: toward y = 0 */
	td_put_f32le(cfg + 7, -1.0F);
	td_send_seat(seat, cfg, sizeof(cfg));
}

/* The host's seat is the word's own holder here: the claims, the
   team and the ping clock the teamplay word keeps, one place a
   seat. */
static int td_seat_ext_pie_of(int seat) {
	return seat ? td_seat_ext_pie[seat] : td_ext_pie;
}

static int td_seat_ext_teamplay_of(int seat) {
	return seat ? td_seat_ext_teamplay[seat] : td_ext_teamplay;
}

/* The flare each brute walks under, the colour of its own skin - the
   source's brute_flare, green, blue, purple, red, yellow, dark
   orange - the silhouette the ESP mark stands the walker in. */
static unsigned td_special_flare(int special) {
	switch(special) {
		case TD_SPECIAL_SPITTER: return 0x20FF60u;
		case TD_SPECIAL_TANK: return 0x3080FFu;
		case TD_SPECIAL_HEALER: return 0xA040FFu;
		case TD_SPECIAL_LEAPER: return 0xFF3030u;
		case TD_SPECIAL_BREAKER: return 0xFFD020u;
		case TD_SPECIAL_BOOMER: return 0xE06000u;
		default: return 0x20FF60u;
	}
}

/* The xray's own word: the ESP mark, the teamplay extension's second
   sub, an endless outline in the world under the flare's own colour,
   the source's send_mark said in this table's own bytes. The mark
   walks off with the body: the flag the client clears at the slot's
   next spawn. */
static void td_send_mark_seat(int seat, int id, unsigned rgb,
                              unsigned char flags) {
	unsigned char buf[13];
	size_t pos = 0;
	buf[pos++] = TD_PACKET_TEAMPLAY_ID;
	buf[pos++] = 2; /* ESP Mark */
	buf[pos++] = (unsigned char)id;
	td_put_f32le(buf + pos, (float)INFINITY);
	pos += 4;
	buf[pos++] = 1; /* the body's outline, in the world */
	buf[pos++] = flags;
	buf[pos++] = (unsigned char)(rgb & 0xFFu);
	buf[pos++] = (unsigned char)((rgb >> 8) & 0xFFu);
	buf[pos++] = (unsigned char)((rgb >> 16) & 0xFFu);
	buf[pos++] = 0; /* no message id */
	td_send_seat(seat, buf, pos);
}

/* The mark the whole table owes: every seat that claimed the
   teamplay word, the host's own included. */
static void td_send_mark(int id, unsigned rgb, unsigned char flags) {
	int k;
	for(k = 0; k < TD_COOP_MAX; ++k) {
		if(!td_seat_ext_teamplay_of(k) || !td_seats[k])
			continue;
		td_send_mark_seat(k, id, rgb, flags);
	}
}

static unsigned char td_seat_team_of(int seat) {
	return seat ? td_seat_team[seat] : td_player.team;
}

/* Named and standing: the fellow a telling can reach. */
static int td_seat_named(int seat) {
	if(seat == 0)
		return td_player.name[0] != 0;
	return td_seats[seat] != NULL && td_seat_name[seat][0] != 0;
}

static int td_seat_playing(int seat) {
	const unsigned char team = td_seat_team_of(seat);
	if(team == TD_TEAM_SPECTATOR)
		return 0;
	return seat == 0 ? td_player.alive : td_seat_alive[seat];
}

/* The chat's own text as it was sent, case and all: the wheel's
   slices send words the commands read, and the words of the reason
   are the words the wheel drew. */
static size_t td_chat_text(const unsigned char* data, size_t len, char* out,
                           size_t size) {
	size_t off = 3; /* past the id, the player and the team */
	size_t n = 0;
	if(!out || size < 1 || len < 4)
		return 0;
	if((unsigned char)data[3] == 0xFFu)
		off = 4; /* the UTF-8 chat's own prefix */
	while(off + n < len && n + 1 < size) {
		char c = (char)data[off + n];
		if(!c)
			break;
		if(c == '\r' || c == '\n')
			c = ' ';
		out[n++] = c;
	}
	out[n] = '\0';
	return n;
}

/* The word sent to the one player alone: "/pm #N words", the aimed
   player the client names for the %p of its own. The words are sent
   as the sender team read, to the named player only - the same
   line the team reads, word for word, minus everybody else. */
static void td_pm_command(int seat, const unsigned char* data, size_t len) {
	char text[128];
	char message[128];
	unsigned char buf[3 + sizeof(message)];
	const char* rest;
	const char* from;
	const char* to;
	const char* p;
	int dest = 0;
	size_t pos = 0;
	size_t mlen;
	if(td_chat_text(data, len, text, sizeof(text)) < 3)
		return;
	rest = text + 3;
	while(*rest == ' ' || *rest == '\t')
		++rest;
	from = rest;
	if(*from == '#')
		++from;
	to = from;
	while(*to >= '0' && *to <= '9')
		++to;
	if(to == from || *to != ' ') {
		td_send_seat_chat(seat, "usage: /pm <player> <message>");
		return;
	}
	/* the seat's own number is read in a wide hand: a word of a
	   hundred digits would overflow the int's own count */
	for(p = from; p < to; ++p) {
		dest = dest * 10 + (*p - '0');
		if(dest > TD_COOP_MAX)
			break;
	}
	if(dest < 0 || dest >= TD_COOP_MAX || !td_seat_named(dest)) {
		td_send_seat_chat(seat, "No such player to tell.");
		return;
	}
	from = to + 1;
	while(*from == ' ' || *from == '\t')
		++from;
	mlen = strlen(from);
	while(mlen && (from[mlen - 1] == ' ' || from[mlen - 1] == '\t'))
		--mlen;
	if(!mlen) {
		td_send_seat_chat(seat, "usage: /pm <player> <message>");
		return;
	}
	if(mlen > sizeof(message) - 1)
		mlen = sizeof(message) - 1;
	memcpy(message, from, mlen);
	message[mlen] = '\0';
	buf[pos++] = PACKET_CHATMESSAGE_ID;
	buf[pos++] = (unsigned char)seat; /* the sender's own name */
	buf[pos++] = 1; /* the team read, to the one alone */
	memcpy(buf + pos, message, mlen);
	pos += mlen;
	buf[pos++] = 0;
	td_send_seat(dest, buf, pos);
	td_flush();
}

/* The pointing slices land as this: the aimed place in three numbers
   the client filled in for the %h of its own, then the words. The
   word is parsed back into a ping, in the colour of the team that
   said it, in the world and on the minimap alike, at the pace the
   ping button keeps: a second between the marks, whatever said
   them. */
static void td_pingmark_command(int seat, const unsigned char* data, size_t len) {
	char text[128];
	char cut[128];
	char one[64];
	double ns[3];
	const unsigned char team = td_seat_team_of(seat);
	const unsigned char* reason = (const unsigned char*)"";
	const char* from;
	const char* sp;
	size_t rlen;
	size_t n;
	int nns = 0;
	int bad;
	int k;
	unsigned char buf[2 + 1 + 12 + 4 + 1 + 3 + 1 + TD_TEAMPLAY_REASON_MAX];
	size_t pos = 0;
	if(!td_seat_playing(seat))
		return;
	if(td_world_time - td_seat_last_ping[seat] < TD_PING_INTERVAL)
		return;
	n = td_chat_text(data, len, text, sizeof(text));
	if(n < 9)
		return;
	/* the word is kept as it was sent, case and all: the numbers
	   parse the same whatever their case, and the words of the
	   reason are the words the wheel drew */
	from = text + 9;
	while(td_is_blank((unsigned char)*from))
		++from;
	rlen = strlen(from);
	while(rlen && td_is_blank((unsigned char)from[rlen - 1]))
		--rlen;
	if(rlen > sizeof(cut) - 1)
		rlen = sizeof(cut) - 1;
	memcpy(cut, from, rlen);
	cut[rlen] = '\0';
	from = cut;
	for(;;) {
		size_t one_len;
		sp = strchr(from, ' ');
		one_len = sp ? (size_t)(sp - from) : strlen(from);
		if(one_len) {
			if(one_len > sizeof(one) - 1)
				one_len = sizeof(one) - 1;
			memcpy(one, from, one_len);
			one[one_len] = '\0';
			ns[nns++] = strtod(one, NULL);
		}
		if(nns == 3)
			break;
		if(!sp)
			break;
		from = sp + 1;
	}
	if(nns == 3) {
		sp = strchr(from, ' ');
		reason = sp ? (const unsigned char*)(sp + 1) : (const unsigned char*)"";
	}
	bad = nns < 3 || td_is_nan_double(ns[0]) || td_is_nan_double(ns[1])
	      || td_is_nan_double(ns[2])
	      || ns[0] < 0.0 || ns[0] > 512.0
	      || ns[1] < 0.0 || ns[1] > 512.0
	      || ns[2] < 0.0 || ns[2] > 64.0;
	if(bad) {
		td_send_seat_chat(seat, "usage: /pingmark x y z <what to say>");
		return;
	}
	td_seat_last_ping[seat] = td_world_time;
	rlen = strlen((const char*)reason);
	if(rlen > TD_TEAMPLAY_REASON_MAX)
		rlen = TD_TEAMPLAY_REASON_MAX;
	buf[pos++] = TD_PACKET_TEAMPLAY_ID;
	buf[pos++] = 1; /* Ping */
	buf[pos++] = (unsigned char)seat;
	td_put_f32le(buf + pos, (float)ns[0]);
	pos += 4;
	td_put_f32le(buf + pos, (float)ns[1]);
	pos += 4;
	td_put_f32le(buf + pos, (float)ns[2]);
	pos += 4;
	td_put_f32le(buf + pos, TD_PING_DURATION);
	pos += 4;
	buf[pos++] = 1 | 2; /* in the world and on the minimap */
	buf[pos++] = 0x30; /* blue, green, red: the team's own colour */
	buf[pos++] = team == 0 ? 0x70 : 0xE0;
	buf[pos++] = team == 0 ? 0xFF : 0x40;
	buf[pos++] = 0;
	memcpy(buf + pos, reason, rlen);
	pos += rlen;
	for(k = 0; k < TD_COOP_MAX; ++k) {
		if(!td_seat_ext_teamplay_of(k) || !td_seats[k])
			continue;
		if(td_seat_team_of(k) != team)
			continue;
		td_send_seat(k, buf, pos);
	}
	td_flush();
}

/* The ping a client sends itself, the teamplay word's own button:
   relayed to every teammate that claimed the word, the sender
   filled in by us. The duration and the colour the client sent are
   its own to draw with; the word the table hands back is the
   table's. */
static void td_teamplay_relay(int seat, const unsigned char* data, size_t len) {
	float v[3];
	const unsigned char team = td_seat_team_of(seat);
	const unsigned char* reason;
	size_t rlen;
	int k;
	unsigned char buf[2 + 1 + 12 + 4 + 1 + 3 + 1 + TD_TEAMPLAY_REASON_MAX];
	size_t pos = 0;
	if(len < 2 || data[1] != 1)
		return;
	if(!td_seat_playing(seat))
		return;
	if(len < 2 + 22)
		return;
	memcpy(v, data + 3, sizeof(v));
	if(!td_is_finite_float(v[0]) || !td_is_finite_float(v[1])
	   || !td_is_finite_float(v[2])
	   || v[0] < 0.0F || v[0] > 512.0F
	   || v[1] < 0.0F || v[1] > 512.0F
	   || v[2] < 0.0F || v[2] > 64.0F)
		return;
	if(td_world_time - td_seat_last_ping[seat] < TD_PING_INTERVAL)
		return;
	td_seat_last_ping[seat] = td_world_time;
	reason = data + 24;
	rlen = len - 24;
	if(rlen > TD_TEAMPLAY_REASON_MAX)
		rlen = TD_TEAMPLAY_REASON_MAX;
	buf[pos++] = TD_PACKET_TEAMPLAY_ID;
	buf[pos++] = 1; /* Ping */
	buf[pos++] = (unsigned char)seat;
	td_put_f32le(buf + pos, v[0]);
	pos += 4;
	td_put_f32le(buf + pos, v[1]);
	pos += 4;
	td_put_f32le(buf + pos, v[2]);
	pos += 4;
	td_put_f32le(buf + pos, TD_PING_DURATION);
	pos += 4;
	buf[pos++] = 0;
	buf[pos++] = 0x30; /* blue, green, red: the team's own colour */
	buf[pos++] = team == 0 ? 0x70 : 0xE0;
	buf[pos++] = team == 0 ? 0xFF : 0x40;
	buf[pos++] = 0;
	memcpy(buf + pos, reason, rlen);
	pos += rlen;
	for(k = 0; k < TD_COOP_MAX; ++k) {
		if(!td_seat_ext_teamplay_of(k) || !td_seats[k])
			continue;
		if(td_seat_team_of(k) != team)
			continue;
		td_send_seat(k, buf, pos);
	}
	td_flush();
}

/* The fellows' own words: a guest's word already carries its own
   name - the StateData seated it - so the table's answer is the
   wire's own word, relayed whole. The gameplay still answers the
   host's hand alone this stone: the purse, the horde's aim and the
   sentries give each defender their own with the next one. */
/* /difficulty easy|normal|hard, said to the whole table: the stand's
   two levers worn as the word asks, the tables' own numbers read
   through them from the moment the word lands. A cheat word all the
   same: the run's score is disabled while a difficulty is set. */
static void td_difficulty_command(int seat, const char* line) {
	const char* word = line + 11; /* past "/difficulty" */
	char buf[16];
	size_t n = strlen(word);
	size_t i;
	const char* said;
	while(n > 0 && word[n - 1] == ' ')
		--n;
	if(n >= sizeof(buf)) {
		td_send_seat_chat(seat,
			"The stand reads nothing: /difficulty easy, /difficulty normal, /difficulty hard");
		return;
	}
	for(i = 0; i < n; ++i)
		buf[i] = word[i];
	buf[n] = '\0';
	if(strcmp(buf, "easy") == 0) {
		td_difficulty = TD_DIFFICULTY_EASY;
		said = "Difficulty: easy - the guns bite 40% harder, the wave pays double.";
	} else if(strcmp(buf, "normal") == 0) {
		td_difficulty = TD_DIFFICULTY_NORMAL;
		said = "Difficulty: normal - the fight as it always stood.";
	} else if(strcmp(buf, "hard") == 0) {
		td_difficulty = TD_DIFFICULTY_HARD;
		said = "Difficulty: hard - the guns bite 20% softer, the wave pays half.";
	} else {
		td_send_seat_chat(seat,
			"The stand reads nothing: /difficulty easy, /difficulty normal, /difficulty hard");
		return;
	}
	td_send_chat(said);
	td_foul_score();
}

static void td_handle_guest(int seat, const unsigned char* data, size_t len) {
	switch(data[0]) {
		case PACKET_VERSIONSEND_ID: {
			/* the version's answer: the moment to offer a
			   fellow the extensions the table serves, the
			   pie menu first of them, the page the wheel
			   opens on */
			unsigned char offer[10];
			offer[0] = PACKET_EXTINFO_ID;
			offer[1] = 4;
			offer[2] = TD_EXT_PIEMENU_ID;
			offer[3] = 1;
			offer[4] = TD_EXT_TEAMPLAY_ID;
			offer[5] = 1;
			offer[6] = TD_EXT_OUTFIT_ID;
			offer[7] = 1;
			offer[8] = SMOKE_EXT_ID;
			offer[9] = SMOKE_IMPLEMENTED_VERSION;
			td_send_seat(seat, offer, sizeof(offer));
			td_flush();
			break;
		}
		case PACKET_CHATMESSAGE_ID: {
			/* the talk rides on, to every seat but the speaker's;
			   a fellow's own commands are answered here the same
			   way the host's are, each purse its own */
			char line[128];
			size_t n = 0;
			size_t k;
			size_t off = 3; /* past the id, the player and the team */
			if(len < 4)
				break;
			if((unsigned char)data[3] == 0xFFu)
				off = 4; /* the UTF-8 chat prefix */
			for(k = 0; off + k < len && n < sizeof(line) - 1; ++k) {
				char c = (char)data[off + k];
				if(!c)
					break;
				if(c >= 'A' && c <= 'Z')
					c = (char)(c - 'A' + 'a');
				line[n++] = c;
			}
			line[n] = '\0';
			if(n >= 4 && memcmp(line, "/buy", 4) == 0
			   && (n == 4 || line[4] == ' ' || line[4] == '\t'))
				td_store_command(line, seat);
			else if(n >= 5 && memcmp(line, "/dosh", 5) == 0)
				td_dosh_command(line, seat);
			else if(n >= 5 && memcmp(line, "/boss", 5) == 0)
				/* the ball answers a fellow's hand the same: the
				   host owns the world the ball rolls in */
				td_boss_command(seat, line);
			else if(strcmp(line, "/clearwave") == 0) {
				/* the cheat word: the wave swept out, at
				   the price the score book puts on the run
				   it reaches into */
				td_foul_score();
				td_clear_wave_host();
			}
			else if(n >= 7 && (memcmp(line, "/turret", 7) == 0
			        || memcmp(line, "/sentry", 7) == 0))
				td_send_seat_chat(seat,
					"The sentries answer the host's hand only for now.");
			else if(n >= 9 && memcmp(line, "/pingmark", 9) == 0)
				td_pingmark_command(seat, data, len);
			else if(n >= 3 && memcmp(line, "/pm", 3) == 0)
				td_pm_command(seat, data, len);
			else if(strcmp(line, "/money") == 0
			        || strcmp(line, "/credits") == 0) {
				char text[64];
				snprintf(text, sizeof(text), "%d Zedcreds in hand.",
				         td_seat_zc[seat]);
				td_send_seat_chat(seat, text);
			} else if(n >= 11
			         && memcmp(line, "/difficulty", 11) == 0)
				td_difficulty_command(seat, line);
			else if(n == 5 && memcmp(line, "/kill", 5) == 0)
				td_kill_command(seat);
			else if(n >= 5 && memcmp(line, "/core", 5) == 0)
				td_core_command(seat, line);
			else if((n == 3 && memcmp(line, "/va", 3) == 0)
			        || (n == 11 && memcmp(line, "/mapadvance", 11) == 0))
				td_map_advance_command(seat);
			else if(n >= 6 && memcmp(line, "/brute", 6) == 0)
				td_brute_command(seat, line);
			else if(line[0] == '/')
				td_send_seat_chat(seat,
					"Commands here: /clearwave, /dosh, /boss, /money, /buy, /difficulty, /kill, /core, /va, /brute");
			else
				td_relay_others(seat, data, len);
			td_flush();
			break;
		}
		case PACKET_GRENADE_ID:
			/* the throw the table sees whole, and the burst the
			   server speaks itself now: the flight booked on its
			   own clock, the landing paid in full */
			if(len >= 2)
				td_relay_others(seat, data, len);
			td_nade_book(seat, data, len);
			break;
		case PACKET_WEAPONINPUT_ID:
			/* the trigger the fellows watch, and the one whose
			   edge starts the seat's own shot clock - the
			   rounds themselves are cast in the world's beat,
			   the wire still carries the word whole */
			if(len >= 3) {
				const unsigned f = data[2];
				if((f & 1) && !td_seat_primary[seat]
				   && td_seat_tool[seat] == TD_TOOL_WEAPON)
					td_seat_next_shot[seat] = td_world_time;
				td_seat_primary[seat] = (unsigned char)(f & 1);
				td_relay_others_unreliable(seat, data, len);
			}
			break;
		case PACKET_HIT_ID:
			/* the fellow's own word, the same ray the host's
			   eye casts: the walker and the band, the seat's own
			   table and the seat's own row */
			td_hit_word(seat, data, len);
			break;
		case PACKET_SETTOOL_ID:
			/* the hand the seat holds: the client steps its own
			   view, the wire never carries the word - the
			   world keeps it for the rounds the seat casts */
			if(len >= 3 && data[2] <= 3)
				td_seat_tool[seat] = data[2];
			break;
		case PACKET_POSITIONDATA_ID:
			/* the seat's own word of where it stands: the teeth's
			   map and the world update's source. A raw step
			   carries no seat in it, and told to another's
			   client it would pass for that client's own
			   correction - the world's word says the step, never
			   a relay */
			if(len >= 1 + 12) {
				float v[3];
				memcpy(v, data + 1, sizeof(v));
				if(td_is_finite_float(v[0]) && td_is_finite_float(v[1])
				   && td_is_finite_float(v[2])) {
					td_seat_pos[seat][0] = v[0];
					td_seat_pos[seat][1] = v[1];
					td_seat_pos[seat][2] = v[2];
					td_seat_pos_known[seat] = 1;
				}
			}
			break;
		case PACKET_ORIENTATIONDATA_ID:
			/* the view the seat looks with, kept for the
			   world's own word the same way */
			if(len >= 1 + 12) {
				float v[3];
				float l;
				memcpy(v, data + 1, sizeof(v));
				if(!td_is_finite_float(v[0]) || !td_is_finite_float(v[1])
				   || !td_is_finite_float(v[2]))
					break;
				l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
				if(td_is_finite_float(l) && l >= 1e-4f) {
					td_seat_ori[seat][0] = v[0] / l;
					td_seat_ori[seat][1] = v[1] / l;
					td_seat_ori[seat][2] = v[2] / l;
				}
			}
			break;
		case PACKET_EXTINFO_ID: {
			/* a fellow's claims: the smoke word this seat speaks
			   is its own, not the host's, and the wheel, the
			   pings and the faces are owed at the claim */
			if(len < 2)
				break;
			{
				unsigned count = data[1];
				int outfit_had = td_seat_ext_outfit[seat];
				if((size_t)len < 1 + 1 + (size_t)count * 2u)
					break;
				for(unsigned k = 0; k < count; ++k) {
					if(data[2 + k * 2u] == SMOKE_EXT_ID
					   && data[3 + k * 2u] >= 3)
						td_seat_ext_smoke[seat] = 1;
					if(data[2 + k * 2u] == TD_EXT_OUTFIT_ID
					   && data[3 + k * 2u] >= 1)
						td_seat_ext_outfit[seat] = 1;
					if(data[2 + k * 2u] == TD_EXT_TEAMPLAY_ID
					   && data[3 + k * 2u] >= 1)
						td_seat_ext_teamplay[seat] = 1;
					if(data[2 + k * 2u] == TD_EXT_PIEMENU_ID
					   && data[3 + k * 2u] >= 1)
						td_seat_ext_pie[seat] = 1;
				}
				if(td_seat_ext_smoke[seat]) {
					td_store_seat_resend[seat] = 0.0;
					td_send_seat_chat(seat,
						"The store answers /buy: say it, and the purse is charged.");
					/* the standing balls are owed at the claim itself,
					   not at the whole's next five-second turn */
					td_boss_full_send_seat(seat);
					/* the walkers standing are owed the same claim:
					   a latecomer's field holds its horde whole */
					td_zombie_full_send_seat(seat, td_seat_ext_outfit[seat]);
				}
				if(td_seat_ext_outfit[seat] && !outfit_had) {
					/* the specials already standing are sent
					   again, so a latecomer sees the true
					   faces of the wave in progress. The host's
					   own claim is the host's own: a guest's
					   claim never speaks for it. */
					for(int k = 0; k < TD_ZOMBIE_MAX; ++k)
						if(td_zombies[k].used) {
							unsigned char outfit[4];
							outfit[0] = TD_PACKET_SETOUTFIT_ID;
							outfit[1] = 0; /* Set Outfit */
							outfit[2] = (unsigned char)td_zombies[k].id;
							if(td_zombies[k].outfit)
								outfit[3] = (unsigned char)td_zombies[k].outfit;
							else
								outfit[3] = TD_OUTFIT_ZOMBIE;
							td_send_seat(seat, outfit, sizeof(outfit));
						}
				}
				if(td_seat_ext_teamplay[seat])
					td_send_teamplay_config(seat);
				if(td_seat_ext_pie[seat])
					td_send_pie_menu(seat);
				td_flush();
			}
			break;
		}
		case TD_PACKET_TEAMPLAY_ID:
			/* the ping word a fellow sends itself: the table's
			   own relay takes it */
			td_teamplay_relay(seat, data, len);
			break;
		case PACKET_EXISTINGPLAYER_ID:
			td_spawn_guest(seat, data, len);
			break;
		case PACKET_BLOCKACTION_ID: {
			/* the same word the host's own builds walk: the zone's
			   silence, the field's own word, the world that keeps
			   what was built - under the builder's own colour */
			int x, y, z;
			if(len < 1 + 1 + 1 + 12)
				break;
			/* a fellow on the bench, or one that has fallen, builds
			   nothing: only a hand that stands on the field builds */
			if(!td_seat_alive[seat])
				break;
			memcpy(&x, data + 3, 4);
			memcpy(&y, data + 7, 4);
			memcpy(&z, data + 11, 4);
			/* the dig watch says its word for a fellow's dig as it
			   does for the host's: the sentry's ground is watched
			   whoever digs it */
			if(td_ground_watch && data[2] != TD_BUILD_BLOCK)
				td_ground_watch_say(x, y, z);
			if(td_core_zone_cell(x, y, z)
			   && (data[2] == TD_BUILD_BLOCK
			       || td_core_column_cell(x, y, z)
			       || td_turret_ground_at(x, y, z) < 0))
				break;
			if(data[2] == TD_BUILD_BLOCK && td_horde_running() &&
			   !td_horde_can_build(x, y, z)) {
				td_send_chat("That block would seal the last way in.");
				break;
			}
			if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h && z >= 0 && z < td_world_d) {
				if(data[2] == TD_BUILD_BLOCK) {
					unsigned color = 0xFF000000u | ((unsigned)td_seat_red[seat] << 16) |
				                 ((unsigned)td_seat_green[seat] << 8) | td_seat_blue[seat];
					libvxl_map_set(&td_world, x, y, z, color);
				} else {
					libvxl_map_setair(&td_world, x, y, z);
				}
				td_horde_map_edit(x, y, z, data[2] == TD_BUILD_BLOCK ? 1 : 0);
			}
			td_send_raw(data, len);
			td_flush();
			break;
		}
		case PACKET_BLOCKLINE_ID: {
			/* the line tool, sampled whole, the same vetoes and the
			   same keep as a single block */
			static int line_x[1024], line_y[1024], line_z[1024];
			int ix, iy, iz, iex, iey, iez;
			long long sx, sy, sz, ex, ey, ez;
			int steps = 0, veto = 0, nline = 0;
			long long lx, ly, lz, ax, ay, az;
			if(len < 1 + 1 + 24)
				break;
			/* a fellow on the bench, or one that has fallen, builds
			   nothing: only a hand that stands on the field builds */
			if(!td_seat_alive[seat])
				break;
			memcpy(&ix, data + 2, 4);
			memcpy(&iy, data + 6, 4);
			memcpy(&iz, data + 10, 4);
			memcpy(&iex, data + 14, 4);
			memcpy(&iey, data + 18, 4);
			memcpy(&iez, data + 22, 4);
			/* the line's own span is held in a wide hand: two cells
			   a whole map apart would overflow an int's own
			   subtraction */
			sx = ix; sy = iy; sz = iz;
			ex = iex; ey = iey; ez = iez;
			lx = ex - sx;
			ly = ey - sy;
			lz = ez - sz;
			ax = lx < 0 ? -lx : lx;
			ay = ly < 0 ? -ly : ly;
			az = lz < 0 ? -lz : lz;
			if(ax > (long long)steps)
				steps = ax > 1023 ? 1023 : (int)ax;
			if(ay > (long long)steps)
				steps = ay > 1023 ? 1023 : (int)ay;
			if(az > (long long)steps)
				steps = az > 1023 ? 1023 : (int)az;
			for(int i = 0; i <= steps; ++i) {
				long long bx = sx, by = sy, bz = sz;
				if(steps) {
					bx = sx + lx * i / steps;
					by = sy + ly * i / steps;
					bz = sz + lz * i / steps;
				}
				if(td_core_zone_cell(td_line_coord(bx), td_line_coord(by),
				                     td_line_coord(bz))) {
					veto = 1;
					break;
				}
				if(nline < 1024) {
					line_x[nline] = td_line_coord(bx);
					line_y[nline] = td_line_coord(by);
					line_z[nline] = td_line_coord(bz);
					++nline;
				}
			}
			if(veto == 1)
				break; /* the zone's silence */
			if(td_horde_running() && !td_horde_can_build_line(line_x, line_y, nline)) {
				td_send_chat("That block would seal the last way in.");
				break;
			}
			if(td_world_valid) {
				unsigned color = 0xFF000000u | ((unsigned)td_seat_red[seat] << 16) |
			                 ((unsigned)td_seat_green[seat] << 8) | td_seat_blue[seat];
				for(int i = 0; i < nline; ++i) {
					const int bx = line_x[i], by = line_y[i], bz = line_z[i];
					if(bx >= 0 && bx < td_world_w && by >= 0 && by < td_world_h && bz >= 0 && bz < td_world_d) {
						libvxl_map_set(&td_world, bx, by, bz, color);
						td_horde_map_edit(bx, by, bz, 1);
					}
				}
			}
			td_send_raw(data, len);
			td_flush();
			break;
		}
		default:
			/* the rest of a fellow's word waits for its own stone */
			break;
	}
}

static void td_handle_packet(int seat, const unsigned char* data, size_t len) {
	if(!data || len < 1)
		return;
	if(seat) {
		/* a fellow defender's word: the host's own seat keeps the
		   gameplay, the guest's word walks its own road */
		td_handle_guest(seat, data, len);
		return;
	}
	switch(data[0]) {
		case PACKET_HANDSHAKERETURN_ID:
		case PACKET_MAPCACHED_ID:
			break;
		case PACKET_VERSIONSEND_ID: {
			/* the version's answer: the moment to offer extensions.
			   Every extension offered is an obligation served: the
			   pie menu on top - the wheel the middle button opens,
			   served whole, its Tower Defense page first - then the
			   teamplay word the pings speak, the outfits, the faces
			   the horde wears, and the smoke at its third version */
			unsigned char offer[10];
			offer[0] = PACKET_EXTINFO_ID;
			offer[1] = 4;
			offer[2] = TD_EXT_PIEMENU_ID;
			offer[3] = 1;
			offer[4] = TD_EXT_TEAMPLAY_ID;
			offer[5] = 1;
			offer[6] = TD_EXT_OUTFIT_ID;
			offer[7] = 1;
			offer[8] = SMOKE_EXT_ID;
			offer[9] = SMOKE_IMPLEMENTED_VERSION;
			td_send_seat(0, offer, sizeof(offer));
			td_flush();
			break;
		}
		case PACKET_EXTINFO_ID: {
			/* the client's claims: the smoke's own says the core's
			   packets will be read, the outfits' says the faces
			   will be worn, and the wheel, the pings and the
			   faces are owed at once - a client that claimed the
			   wheel opens the server word or none at all */
			if(len < 2)
				break;
			{
				unsigned count = data[1];
				if((size_t)len < 1 + 1 + (size_t)count * 2u)
					break;
				for(unsigned k = 0; k < count; ++k) {
					if(data[2 + k * 2u] == SMOKE_EXT_ID && data[3 + k * 2u] >= 3)
						td_ext_smoke = 1;
					if(data[2 + k * 2u] == TD_EXT_OUTFIT_ID && data[3 + k * 2u] >= 1)
						td_ext_outfit = 1;
					if(data[2 + k * 2u] == TD_EXT_TEAMPLAY_ID && data[3 + k * 2u] >= 1)
						td_ext_teamplay = 1;
					if(data[2 + k * 2u] == TD_EXT_PIEMENU_ID && data[3 + k * 2u] >= 1)
						td_ext_pie = 1;
				}
				if(td_ext_smoke) {
					td_core_last_sent = time(NULL);
					td_send_core();
					/* the store's own word is owed at once too: a
					   client that claims the smoke speaks the store */
					td_store_seat_resend[0] = 0.0;
					td_send_chat("The store answers /buy: say it, and the purse is charged.");
					/* the walkers already standing and the balls
					   already rolling are owed at the claim too,
					   not at the whole's next five-second turn -
					   a client back at the table sees the field
					   it left, not an empty one */
					td_zombie_full_send_seat(0, td_ext_outfit);
					td_boss_full_send_seat(0);
				}
				if(td_ext_teamplay)
					td_send_teamplay_config(0);
				if(td_ext_pie)
					td_send_pie_menu(0);
				td_flush();
			}
			break;
		}
		case TD_PACKET_TEAMPLAY_ID:
			/* the ping word the client sends itself: the table's
			   own relay takes it */
			td_teamplay_relay(0, data, len);
			break;
		case PACKET_CHATMESSAGE_ID: {
			/* the client's own words: a /buy the store answers here,
			   the rest of the talk is nobody's to answer */
			char line[128];
			size_t n = 0;
			size_t k;
			if(len < 4)
				break;
			{
				/* the wire's own walk: the id stands at data[0],
				   the player and the team after it, so the
				   message begins at the fourth byte */
				size_t off = 3; /* past the id, the player and the team */
				if((unsigned char)data[3] == 0xFFu)
					off = 4; /* the UTF-8 chat's own prefix */
				for(k = 0; off + k < len && n < sizeof(line) - 1; ++k) {
					char c = (char)data[off + k];
					if(!c)
						break;
					if(c >= 'A' && c <= 'Z')
						c = (char)(c - 'A' + 'a');
					line[n++] = c;
				}
			}
			line[n] = '\0';
			if(n >= 4 && memcmp(line, "/buy", 4) == 0
			   && (n == 4 || line[4] == ' ' || line[4] == '\t'))
				td_store_command(line, 0);
			else if(n >= 5 && memcmp(line, "/dosh", 5) == 0)
				td_dosh_command(line, 0);
			else if(n >= 5 && memcmp(line, "/boss", 5) == 0)
				/* the ball answers any living hand: the test
				   bench's own brute, called where the caller
				   looks */
				td_boss_command(0, line);
			else if(strcmp(line, "/clearwave") == 0) {
				/* the cheat word: the wave swept out, at the
				   price the score book puts on the run it
				   reaches into */
				td_foul_score();
				td_clear_wave_host();
			}
			else if(n >= 7 && (memcmp(line, "/turret", 7) == 0
			        || memcmp(line, "/sentry", 7) == 0))
				td_turret_command(line);
			else if(n >= 6 && memcmp(line, "/ground", 6) == 0)
				/* the ground's own bench, and the watch word
				   that says the digs that land beside a gun */
				td_ground_command(line);
			else if(n >= 9 && memcmp(line, "/pingmark", 9) == 0)
				td_pingmark_command(0, data, len);
			else if(n >= 3 && memcmp(line, "/pm", 3) == 0)
				td_pm_command(0, data, len);
			else if(strcmp(line, "/money") == 0 || strcmp(line, "/credits") == 0) {
				char text[64];
				snprintf(text, sizeof(text), "%d Zedcreds in hand.", td_zc);
				td_send_chat(text);
			} else if(n >= 11 && memcmp(line, "/difficulty", 11) == 0)
				td_difficulty_command(0, line);
			else if(n == 5 && memcmp(line, "/kill", 5) == 0)
				td_kill_command(0);
			else if(n >= 5 && memcmp(line, "/core", 5) == 0)
				td_core_command(0, line);
			else if((n == 3 && memcmp(line, "/va", 3) == 0)
			        || (n == 11 && memcmp(line, "/mapadvance", 11) == 0))
				td_map_advance_command(0);
			else if(n >= 6 && memcmp(line, "/brute", 6) == 0)
				td_brute_command(0, line);
			else if(line[0] == '/')
				td_send_chat("Commands here: /clearwave, /dosh, /boss, /turret, /money, /buy, /difficulty, /kill, /core, /va, /brute");
			else
				/* plain talk rides on to the rest of the table */
				td_relay_others(seat, data, len);
			break;
		}
		case PACKET_POSITIONDATA_ID:
			/* the host's own step, the body the horde aims with:
			   the fellows see it in the world's own word, not
			   a raw relay their client would take for its
			   own correction */
			td_on_position(data + 1, len - 1);
			break;
		case PACKET_ORIENTATIONDATA_ID:
			td_on_orientation(data + 1, len - 1);
			break;
		case PACKET_INPUTDATA_ID: {
			/* the person's own keys, the physics' own words */
			if(len < 3)
				break;
			{
				unsigned f = data[2];
				td_player.input.mf = f & 1;
				td_player.input.mb = (f >> 1) & 1;
				td_player.input.ml = (f >> 2) & 1;
				td_player.input.mr = (f >> 3) & 1;
				td_player.input.jump = (f >> 4) & 1;
				if(td_physics_set_crouch(&td_player.body, (f >> 5) & 1))
					td_player.input.crouch = (f >> 5) & 1;
				td_player.input.sneak = (f >> 6) & 1;
				td_player.input.sprint = (f >> 7) & 1;
			}
			break;
		}
		case PACKET_WEAPONINPUT_ID: {
			/* the trigger: the button alone - the rounds ride the
			   client's own Hit word now, and this only starts the
			   clock the ball's own read keeps */
			if(len < 3)
				break;
			{
				const unsigned f = data[2];
				const int primary = f & 1, secondary = (f >> 1) & 1;
				if(primary && !td_player.primary && td_player.tool == TD_TOOL_WEAPON) {
					td_player.next_shot = td_world_time; /* the first read at once */
				}
				td_player.primary = primary;
				td_player.secondary = secondary;
			}
			break;
		}
		case PACKET_HIT_ID:
			/* the shooter's own word: the walker the client's ray
			   met, the band it struck, the number the band owes */
			td_hit_word(0, data, len);
			break;
		case PACKET_SETTOOL_ID:
			/* the person's own hands: the client steps its own */
			if(len >= 3)
				td_player.tool = data[2] <= 3 ? data[2] : td_player.tool;
			break;
		case PACKET_KILLACTION_ID:
			/* the client's own echo of its death; the respawn itself
			   is the host's own clock, td_respawn_at */
			break;
		case PACKET_WEAPONRELOAD_ID:
			/* the person's own reload, its own hand at work: the
			   word says the magazine the hand started from, so
			   the answer's clock waits out the hand's own - a
			   shell a step for the shotgun, one breath for the
			   clip guns, and a breath more so the answer never
			   races the hand it answers */
			if(len < 1 + 3 || !td_player.spawned)
				break;
			{
				const td_gun_spec* gun =
				&td_guns[td_player.weapon % 3][td_gun_tier()];
				const int spent = gun->clip - (int)data[2];
				td_reload_reply_gun = td_player.weapon;
				td_reload_reply_at = td_world_time
					+ (gun->slow
					   ? gun->reload_time * (spent > 0 ? spent : 0)
					   : gun->reload_time)
					+ TD_RELOAD_REPLY_MARGIN;
			}
			break;
		case PACKET_EXISTINGPLAYER_ID: {
			/* the join (or the respawn): id, team, weapon, held,
			   kills, then the colour, then the name */
			const size_t header = 1 + 1 + 1 + 1 + 4 + 1 + 1 + 1;
			if(len < 1 + header + 1)
				break;
			{
				const unsigned char* body = data + 1;
				size_t name_len;
				td_player.team = body[1] > 1 ? TD_TEAM_SPECTATOR : body[1];
				td_player.weapon = body[2] > 2 ? 0 : body[2];
				td_player.blue = body[8];
				td_player.green = body[9];
				td_player.red = body[10];
				name_len = len - 1 - header;
				if(name_len > TD_SERVER_MAX_NAME)
					name_len = TD_SERVER_MAX_NAME;
				memcpy(td_player.name, body + header, name_len);
				td_player.name[name_len] = 0;
				td_spawn_player();
			}
			break;
		}
		case PACKET_CHANGEWEAPON_ID:
			/* the class swap: the hand's word names the gun it
			   asks for, and the reference's own answer is the
			   word taken and the hand fallen on the class
			   change's own coin, to rise again wearing it - a
			   word the hand already holds changes nothing, the
			   rise owes no coin to a class already worn */
			if(len < 1 + 2)
				break;
			{
				const unsigned char asked = data[2];
				if(asked > 2)
					break;
				if(seat == 0) {
					if(!td_player.spawned
					   || !td_player.alive
					   || td_player.weapon == asked)
						break;
					td_player.weapon = asked;
					td_reload_reply_at = -1.0;
					td_kill_player(-1, TD_KILL_CLASS_CHANGE);
				} else {
					unsigned char kill[5];
					if(!td_seats[seat] || !td_seat_alive[seat]
					   || td_seat_weapon[seat] == asked)
						break;
					td_seat_weapon[seat] = asked;
					td_seat_alive[seat] = 0;
					td_seat_hp[seat] = 0;
					kill[0] = PACKET_KILLACTION_ID;
					kill[1] = (unsigned char)seat;
					kill[2] = 0;
					kill[3] = TD_KILL_CLASS_CHANGE;
					kill[4] = (unsigned char)((int)TD_RESPAWN_SECONDS + 1);
					td_send_raw(kill, sizeof(kill));
					td_flush();
				}
			}
			break;
		case PACKET_CHANGETEAM_ID:
			/* the seat swap: blue or green take the field with a
			   fresh rise, any other word (255) is the bench's own
			   name. A word the person already wears changes
			   nothing - the field owes no free rise to a seat
			   already sat in */
			if(len < 1 + 2)
				break;
			if(!td_player.spawned)
				break;
			{
				const unsigned char asked =
					data[2] > 1 ? TD_TEAM_SPECTATOR : data[2];
				if(asked == td_player.team)
					break;
				td_player.team = asked;
			}
			td_spawn_player();
			break;
		case PACKET_BLOCKACTION_ID: {
			/* the echo, but not through the veto: the sphere around
			   the core in silence, the field's own word aloud when a
			   block would seal the last way in. What is echoed is
			   kept in the live world and told to the horde's field */
			int x, y, z;
			if(len < 1 + 1 + 1 + 12)
				break;
			memcpy(&x, data + 3, 4);
			memcpy(&y, data + 7, 4);
			memcpy(&z, data + 11, 4);
			if(td_ground_watch && data[2] != TD_BUILD_BLOCK)
				td_ground_watch_say(x, y, z);
			if(td_core_zone_cell(x, y, z)
			   && (data[2] == TD_BUILD_BLOCK
			       || td_core_column_cell(x, y, z)
			       || td_turret_ground_at(x, y, z) < 0))
				break;
			if(data[2] == TD_BUILD_BLOCK && td_horde_running() &&
			   !td_horde_can_build(x, y, z)) {
				td_send_chat("That block would seal the last way in.");
				break;
			}
			if(td_world_valid && x >= 0 && x < td_world_w && y >= 0 && y < td_world_h && z >= 0 && z < td_world_d) {
				if(data[2] == TD_BUILD_BLOCK) {
					unsigned color = 0xFF000000u | ((unsigned)td_player.red << 16) |
					                 ((unsigned)td_player.green << 8) | td_player.blue;
					libvxl_map_set(&td_world, x, y, z, color);
				} else {
					libvxl_map_setair(&td_world, x, y, z);
				}
				td_horde_map_edit(x, y, z, data[2] == TD_BUILD_BLOCK ? 1 : 0);
			}
			td_send_raw(data, len);
			td_flush();
			break;
		}
		case PACKET_BLOCKLINE_ID: {
			/* the line tool, sampled along its whole length: one
			   cell the zone holds vetoes the whole stroke in
			   silence, and the field's own word - the line of
			   columns, held out together - speaks on a stroke that
			   would seal the last way in */
			static int line_x[1024], line_y[1024], line_z[1024];
			int ix, iy, iz, iex, iey, iez;
			long long sx, sy, sz, ex, ey, ez;
			int steps = 0, veto = 0, nline = 0;
			long long lx, ly, lz, ax, ay, az;
			if(len < 1 + 1 + 24)
				break;
			memcpy(&ix, data + 2, 4);
			memcpy(&iy, data + 6, 4);
			memcpy(&iz, data + 10, 4);
			memcpy(&iex, data + 14, 4);
			memcpy(&iey, data + 18, 4);
			memcpy(&iez, data + 22, 4);
			/* the line's own span is held in a wide hand: two cells
			   a whole map apart would overflow an int's own
			   subtraction */
			sx = ix; sy = iy; sz = iz;
			ex = iex; ey = iey; ez = iez;
			lx = ex - sx;
			ly = ey - sy;
			lz = ez - sz;
			ax = lx < 0 ? -lx : lx;
			ay = ly < 0 ? -ly : ly;
			az = lz < 0 ? -lz : lz;
			if(ax > (long long)steps)
				steps = ax > 1023 ? 1023 : (int)ax;
			if(ay > (long long)steps)
				steps = ay > 1023 ? 1023 : (int)ay;
			if(az > (long long)steps)
				steps = az > 1023 ? 1023 : (int)az;
			for(int i = 0; i <= steps; ++i) {
				long long bx = sx, by = sy, bz = sz;
				if(steps) {
					bx = sx + lx * i / steps;
					by = sy + ly * i / steps;
					bz = sz + lz * i / steps;
				}
				if(td_core_zone_cell(td_line_coord(bx), td_line_coord(by),
				                     td_line_coord(bz))) {
					veto = 1;
					break;
				}
				if(nline < 1024) {
					line_x[nline] = td_line_coord(bx);
					line_y[nline] = td_line_coord(by);
					line_z[nline] = td_line_coord(bz);
					++nline;
				}
			}
			if(veto == 1)
				break; /* the zone's silence */
			if(td_horde_running() && !td_horde_can_build_line(line_x, line_y, nline)) {
				td_send_chat("That block would seal the last way in.");
				break;
			}
			if(td_world_valid) {
				unsigned color = 0xFF000000u | ((unsigned)td_player.red << 16) |
				                 ((unsigned)td_player.green << 8) | td_player.blue;
				for(int i = 0; i < nline; ++i) {
					const int bx = line_x[i], by = line_y[i], bz = line_z[i];
					if(bx >= 0 && bx < td_world_w && by >= 0 && by < td_world_h && bz >= 0 && bz < td_world_d) {
						libvxl_map_set(&td_world, bx, by, bz, color);
						td_horde_map_edit(bx, by, bz, 1);
					}
				}
			}
			td_send_raw(data, len);
			td_flush();
			break;
		}
		case PACKET_GRENADE_ID:
			/* the throw itself is shelved no more when fellows
			   watch: the client animates its own arm, the table
			   sees the flight whole - and the burst the server
			   speaks itself now, the craters and the toll the
			   landing pays */
			if(len >= 2 && td_seat_others())
				td_relay_others(seat, data, len);
			td_nade_book(0, data, len);
			break;
		default:
			/* the rest of the client's word nobody answers here */
			break;
	}
}

/* ------------------------------------------------------------------ */
/* the service thread                                                  */
/* ------------------------------------------------------------------ */

static void* td_server_thread(void* arg) {
	ENetEvent event;
	(void)arg;
	while(TD_RUNNING()) {
		/* the world's clock, the host's own: stepped whole at the
		   cadence the physics asks, the leftovers caught up in
		   slices, a stall resynchronised rather than chased */
		{
			struct timespec ts;
			double now;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
			if(td_tick_last <= 0.0 || now - td_tick_last > 1.0)
				td_tick_last = now;
			while(TD_RUNNING() && now >= td_tick_last + TD_TICK) {
				td_tick_last += TD_TICK;
				td_world_time += TD_TICK;
				td_world_tick();
			}
			if(TD_RUNNING() && now >= td_update_last + (double)TD_UPDATE_EVERY * TD_TICK) {
				td_update_last = now;
				td_world_update();
			}
		}
		/* the core's own word again every five seconds, the trail's
		   own rhythm, so a client that finishes loading mid game is
		   owed it too */
		if(td_ext_smoke) {
			time_t now = time(NULL);
			if(now >= td_core_last_sent + TD_CORE_RESEND_SECONDS) {
				td_core_last_sent = now;
				td_send_core();
				td_flush();
			}
		}
		while(TD_RUNNING() && enet_host_service(td_host, &event, 5) > 0) {
			switch(event.type) {
				case ENET_EVENT_TYPE_CONNECT: {
					/* four seats at the table: the host's own client
					   and up to three fellow defenders, each told
					   their own name - the player id - by the word
					   the map rides on */
					int seat;
					int taken = -1;
					for(seat = 0; seat < TD_COOP_MAX; ++seat) {
						if(!td_seats[seat]) {
							taken = seat;
							break;
						}
					}
					if(taken < 0) {
						/* the table is full: the word goes home, the
						   table keeps its four */
						enet_peer_reset(event.peer);
						break;
					}
					td_seats[taken] = event.peer;
					td_seat_alive[taken] = 0;
					if(taken == 0) {
						/* the host's own seat: the claims of the peer
						   before are worth nothing to this one, and
						   nobody's clock waits for it */
						td_player.spawned = 0;
						td_respawn_at = -1.0;
						td_ext_smoke = 0;
						td_ext_outfit = 0;
						td_ext_pie = 0;
						td_ext_teamplay = 0;
						td_seat_last_ping[0] = 0.0;
						td_core_last_sent = 0;
						/* the world the returner left keeps its
						   purse and its rungs: the word already
						   sent is worth nothing to a client that
						   arrives empty, so the store's whole is
						   owed again at the claim */
						td_store_seat_sent_any[0] = 0;
						td_store_seat_resend[0] = 0.0;
						td_store_seat_sent_zc[0] = -1;
						td_store_seat_sent_wave[0] = -1;
						td_store_seat_sent_phase[0] = -1;
						td_store_seat_sent_core[0] = -1;
						td_store_seat_sent_core_max[0] = -1;
						td_store_seat_sent_weapon[0] = -1;
						td_store_seat_sent_grenades[0] = -1;
						td_store_seat_sent_blocks[0] = -1;
						memset(td_store_seat_sent_level[0], 0,
						       sizeof(td_store_seat_sent_level[0]));
					}
					td_send_map_and_state(taken);
					break;
				}
				case ENET_EVENT_TYPE_RECEIVE: {
					int seat = td_seat_of(event.peer);
					if(seat >= 0)
						td_handle_packet(seat, event.packet->data,
						                     event.packet->dataLength);
					enet_packet_destroy(event.packet);
					break;
				}
				case ENET_EVENT_TYPE_DISCONNECT: {
					int seat = td_seat_of(event.peer);
					if(seat >= 0) {
						unsigned char left[2];
						td_seats[seat] = NULL;
						td_seat_alive[seat] = 0;
						if(seat == 0) {
							td_player.spawned = 0;
							td_player.alive = 0;
						} else {
							/* a fellow's purse closes with its seat:
							   the next holder starts clean */
							td_seat_zc[seat] = 0;
							td_seat_zc_staked[seat] = 0;
							memset(td_seat_store_level[seat], 0, sizeof(td_seat_store_level[seat]));
							td_seat_weapon[seat] = 0;
							td_seat_tool[seat] = TD_TOOL_WEAPON;
							td_seat_primary[seat] = 0;
							td_seat_next_shot[seat] = 0.0;
							td_seat_ext_smoke[seat] = 0;
							td_seat_ext_pie[seat] = 0;
							td_seat_ext_teamplay[seat] = 0;
							td_seat_ext_outfit[seat] = 0;
							td_seat_team[seat] = 0;
							td_seat_last_ping[seat] = 0.0;
							td_store_seat_sent_any[seat] = 0;
							td_store_seat_resend[seat] = 0.0;
							td_seat_hp[seat] = 0;
							td_seat_pos_known[seat] = 0;
							td_seat_max_hp_bonus[seat] = 0;
							memset(td_seat_gun_damage_bonus[seat], 0,
							       sizeof(td_seat_gun_damage_bonus[seat]));
						}
						/* the table is told the seat stood up: the
						   avatar leaves the field, it does not
						   linger at its last step */
						left[0] = PACKET_PLAYERLEFT_ID;
						left[1] = (unsigned char)seat;
						td_send_raw(left, sizeof(left));
						td_flush();
					}
					break;
				}
				default:
					break;
			}
		}
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* the horde's columns: the loader the field reads                      */
/* ------------------------------------------------------------------ */

static int td_column_loader(void* ctx, int x, int y, uint64_t* out) {
	(void)ctx;
	if(!td_world_valid || !out)
		return 0;
	if(x < 0 || x >= td_world_w || y < 0 || y >= td_world_h || td_world_d > 64) {
		*out = 0;
		return 1;
	}
	{
		uint64_t col = 0;
		for(int z = 0; z < td_world_d && z < 64; ++z) {
			if(libvxl_map_issolid(&td_world, x, y, z))
				col |= (uint64_t)1 << z;
		}
		*out = col;
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* the host's own start and stop                                       */
/* ------------------------------------------------------------------ */

static void td_release_map(void) {
	if(td_world_valid) {
		libvxl_free(&td_world);
		td_world_valid = 0;
	}
	td_world_w = td_world_h = td_world_d = 0;
	/* the land index belongs to the world that just went: it is read
	   afresh when the next world stands */
	td_land_ready = 0;
	td_land_modified = (size_t)-1;
	td_core_valid = 0;
	td_ext_smoke = 0;
	td_ext_outfit = 0;
	td_ext_pie = 0;
	td_ext_teamplay = 0;
	td_horde_armed = 0;
	free(td_map_zlib);
	td_map_zlib = NULL;
	td_map_zlib_size = 0;
	td_map_path_current[0] = 0;
}

int td_server_running(void) {
	return TD_RUNNING();
}

void td_server_stop(void) {
	if(TD_RUNNING()) {
		TD_SET_RUNNING(0);
		pthread_join(td_thread, NULL);
	}
	if(td_host) {
		enet_host_destroy(td_host);
		td_host = NULL;
	}
	memset(td_seats, 0, sizeof(td_seats));
	td_horde_stop();
	memset(td_zombies, 0, sizeof(td_zombies));
	/* the purse closes with the world it belonged to */
	td_zc = 0;
	td_zc_staked = 0;
	memset(td_store_level, 0, sizeof(td_store_level));
	memset(td_gun_damage_bonus, 0, sizeof(td_gun_damage_bonus));
	td_max_hp_bonus = 0;
	td_player_grenades = 3;
	td_player_blocks = 50;
	td_core_mend_last = -2.0;
	td_difficulty = TD_DIFFICULTY_NORMAL; /* the stand resets with the world */
	td_special_due_n = 0; /* the plan the world owed closes with it */
	td_hunt_focus = -1; /* the hunt's name closes with it */
	{
		int s;
		memset(td_seat_zc, 0, sizeof(td_seat_zc));
		memset(td_seat_zc_staked, 0, sizeof(td_seat_zc_staked));
		memset(td_seat_store_level, 0, sizeof(td_seat_store_level));
		memset(td_seat_weapon, 0, sizeof(td_seat_weapon));
		memset(td_seat_ext_smoke, 0, sizeof(td_seat_ext_smoke));
		memset(td_seat_ext_pie, 0, sizeof(td_seat_ext_pie));
		memset(td_seat_ext_teamplay, 0, sizeof(td_seat_ext_teamplay));
		memset(td_seat_ext_outfit, 0, sizeof(td_seat_ext_outfit));
		memset(td_seat_team, 0, sizeof(td_seat_team));
		memset(td_seat_last_ping, 0, sizeof(td_seat_last_ping));
		memset(td_store_seat_sent_any, 0, sizeof(td_store_seat_sent_any));
		memset(td_store_seat_sent_level, 0, sizeof(td_store_seat_sent_level));
		memset(td_seat_hp, 0, sizeof(td_seat_hp));
		memset(td_seat_pos, 0, sizeof(td_seat_pos));
		memset(td_seat_ori, 0, sizeof(td_seat_ori));
		memset(td_seat_pos_known, 0, sizeof(td_seat_pos_known));
		/* a guest's own body closes with the world it stood in */
		memset(td_seat_grenades, 0, sizeof(td_seat_grenades));
		memset(td_seat_blocks, 0, sizeof(td_seat_blocks));
		memset(td_seat_max_hp_bonus, 0, sizeof(td_seat_max_hp_bonus));
		memset(td_seat_gun_damage_bonus, 0, sizeof(td_seat_gun_damage_bonus));
		memset(td_seat_next_shot, 0, sizeof(td_seat_next_shot));
		for(s = 0; s < TD_COOP_MAX; ++s) {
			td_store_seat_resend[s] = 0.0;
			td_store_seat_sent_zc[s] = td_store_seat_sent_wave[s] = td_store_seat_sent_phase[s] = -1;
			td_store_seat_sent_core[s] = td_store_seat_sent_core_max[s] = -1;
			td_store_seat_sent_weapon[s] = td_store_seat_sent_grenades[s] = td_store_seat_sent_blocks[s] = -1;
		}
	}
	td_respawn_at = -1.0;
	td_reload_reply_at = -1.0;
	/* the sentries stand down with the world they stood in */
	memset(td_turrets, 0, sizeof(td_turrets));
	memset(td_turret_chain_at, 0, sizeof(td_turret_chain_at));
	td_turret_next_id = TD_TURRET_ID_FIRST;
	td_turret_resend_next = 0.0;
	td_turret_dirty = 0;
	/* the healer's beat and the core's alarm close with the world */
	td_heal_beat_at = 0.0;
	td_core_alarm_at = 0.0;
	/* the burst's own chain: nothing of it is owed to the next world */
	td_boom_queue_n = 0;
	td_boom_bursting = 0;
	/* the balls leave with the world they rolled in, owing the wire
	   nothing: a world that never sent a whole owes no empty word */
	memset(td_bosses, 0, sizeof(td_bosses));
	td_boss_full_next = td_boss_move_next = 0.0;
	td_boss_sent_any = 0;
	td_acid_reset();
	td_release_map();
}

int td_server_start(const char* map_path) {
	if(!map_path || !map_path[0])
		return 0;
	if(TD_RUNNING()) {
		/* the same map again is a no-op; another map restarts the host
		   so the roster's pick is the one that plays */
		if(!strcmp(td_map_path_current, map_path))
			return 1;
		td_server_stop();
	}

	{
		size_t vxl_size = 0;
		unsigned char* vxl = file_load_sized(map_path, &vxl_size);
		if(!vxl || !vxl_size) {
			log_warn("Tower Defense server: could not read map %s", map_path);
			free(vxl);
			return 0;
		}

		/* the settings beside the map, read before the world is
		   built: the core's cell and the fronts' sites */
		td_load_settings(map_path);

		/* The live world: a libvxl copy of the file, the column's
		   canvas and the horde's ground. */
		{
			size_t side = 512, depth = 64;
			if(!libvxl_size(&side, &depth, vxl, vxl_size)) {
				log_warn("Tower Defense server: %s is not a map the server can load", map_path);
				free(vxl);
				return 0;
			}
			memset(&td_world, 0, sizeof(td_world));
			if(!libvxl_create(&td_world, side, side, depth, vxl, vxl_size)) {
				log_warn("Tower Defense server: could not load %s into the live world", map_path);
				free(vxl);
				return 0;
			}
			td_world_valid = 1;
			td_world_w = (int)side;
			td_world_h = (int)side;
			td_world_d = (int)depth;
			/* the land index is read from this world, not from the
			   one that stood before it */
			td_land_ready = 0;
			td_land_modified = (size_t)-1;
			td_build_core();

			/* the horde's own start: the columns read, the config
			   the settings and the source's defaults fill */
			{
				td_horde_config cfg;
				td_horde_config_default(&cfg);
				cfg.core_x = td_core_x;
				cfg.core_y = td_core_y;
				cfg.core_top_z = td_core_valid ? td_core_top_z : -1;
				if(td_map_spawn_n > 0) {
					for(int c = 0; c < td_map_spawn_n && c < TD_H_SITES; ++c) {
						cfg.spawn_x[c] = td_map_spawn_x[c];
						cfg.spawn_y[c] = td_map_spawn_y[c];
						cfg.spawn_z[c] = td_map_spawn_z[c];
					}
					cfg.spawn_named = 1;
					cfg.spawn_count = td_map_spawn_n;
					cfg.spawn_point_cap = td_map_spawn_n;
				}
				if(!td_horde_start(&cfg, td_column_loader, NULL)) {
					/* a host without the horde is no tower defense
					   game at all: the world would stand empty while
					   the client waited for walkers that never came.
					   The host does not start. */
					log_warn("Tower Defense server: the horde could not read %s", map_path);
					libvxl_free(&td_world);
					td_world_valid = 0;
					free(vxl);
					return 0;
				}
				log_info("Tower Defense server: the horde stands, core at %d, %d", td_core_x, td_core_y);
			}

			/* The served stream: the live world written back out -
			   the column included, exactly what the client loads -
			   and zlib'd. */
			{
				/* The re-encode mirrors the file the world came from, so
				   twice that plus a megabyte is a generous bound. The
				   encoder reports when the map does not fit instead of
				   running past the buffer, and a bigger buffer is tried
				   once before the host gives up. */
				size_t write_bound = vxl_size > (SIZE_MAX - 1048576) / 2
						? SIZE_MAX : vxl_size * 2 + 1048576;
				size_t write_limit = 64u * 1024u * 1024u;
				if(write_bound > write_limit)
					write_bound = write_limit;
				unsigned char* written = write_bound ? malloc(write_bound) : NULL;
				size_t written_size = 0;
				bool encoded = false;
				while(written) {
					encoded = libvxl_write(&td_world, written, write_bound, &written_size);
					if(encoded)
						break;
					free(written);
					written = NULL;
					if(write_bound >= write_limit)
						break;
					write_bound = write_limit;
					written = malloc(write_bound);
				}
				if(!written || !encoded || !written_size) {
					log_warn("Tower Defense server: could not write the map %s back out", map_path);
					free(written);
					td_horde_stop();
					libvxl_free(&td_world);
					td_world_valid = 0;
					free(vxl);
					return 0;
				}
				{
					struct libdeflate_compressor* compressor = libdeflate_alloc_compressor(6);
					if(!compressor) {
						log_warn("Tower Defense server: could not allocate the map compressor");
						free(written);
						td_horde_stop();
						libvxl_free(&td_world);
						td_world_valid = 0;
						free(vxl);
						return 0;
					}
					{
						size_t bound = libdeflate_zlib_compress_bound(compressor, written_size);
						unsigned char* zlib_data = bound ? malloc(bound) : NULL;
						size_t zlib_size = zlib_data ? libdeflate_zlib_compress(compressor, written, written_size, zlib_data, bound) : 0;
						libdeflate_free_compressor(compressor);
						free(written);
						free(vxl);
						if(!zlib_size) {
							log_warn("Tower Defense server: could not compress map %s", map_path);
							free(zlib_data);
							td_horde_stop();
							libvxl_free(&td_world);
							td_world_valid = 0;
							return 0;
						}
						td_map_zlib = zlib_data;
						td_map_zlib_size = zlib_size;
					}
				}
			}
		}
	}

	/* the network layer's own enet_initialize already ran at startup;
	   calling it again is the library's own idempotent way */
	if(enet_initialize() != 0) {
		log_warn("Tower Defense server: could not initialize ENet");
		td_horde_stop();
		td_release_map();
		return 0;
	}

	{
		ENetAddress address;
		if(enet_address_set_host(&address, "127.0.0.1") != 0)
			address.host = ENET_HOST_ANY;
		address.port = TD_SERVER_PORT;
		/* loopback only: the host serves this one player in this one
		   process and never faces the network beyond the machine */
		td_host = enet_host_create(&address, TD_COOP_MAX, 1, 0, 0);
		if(!td_host) {
			/* someone else owns the port - an XRspades training host
			   most likely - and the join that follows may still find it */
			log_debug("Tower Defense server: port %d is already owned", TD_SERVER_PORT);
			td_horde_stop();
			td_release_map();
			return 0;
		}
	}

	/* The client compresses everything it sends: decode on the way in
	   only - what this host sends stays plain, which every ENet peer
	   reads, and over loopback the coder saves nothing. */
	{
		static ENetCompressor inbound;
		void* coder = enet_range_coder_create();
		memset(&inbound, 0, sizeof(inbound));
		if(coder) {
			inbound.context = coder;
			inbound.decompress = enet_range_coder_decompress;
			inbound.destroy = enet_range_coder_destroy;
			enet_host_compress(td_host, &inbound);
		} else {
			enet_host_compress_with_range_coder(td_host);
		}
	}

	snprintf(td_map_path_current, sizeof(td_map_path_current), "%s", map_path);
	/* the record book, read again at every start of a world: the
	   best wave this map stood, told to the world when a page
	   already holds one */
	td_load_score_book();
	if(td_score_best > 0) {
		char page[96];
		snprintf(page, sizeof(page),
		         "The record book holds wave %d on this map.",
		         td_score_best);
		td_send_chat(page);
	}
	memset(&td_player, 0, sizeof(td_player));
	memset(td_zombies, 0, sizeof(td_zombies));
	memset(td_bosses, 0, sizeof(td_bosses));
	td_boss_full_next = td_boss_move_next = 0.0;
	td_boss_sent_any = 0;
	td_acid_reset();
	memset(td_seats, 0, sizeof(td_seats));
	td_world_time = 0.0;
	td_tick_last = 0.0;
	td_update_last = 0.0;
	td_horde_told = -1;
	td_horde_wave_told = 0;
	td_core_alarm_at = 0.0;
	td_route_next = 0.0;
	td_trail_resend_next = 0.0;
	/* the clocks the world keeps come to nought with it: a healer's
	   beat, a sentry's chain and a hand's reload answer are all read
	   against the world's own time, and a stale clock would keep a
	   new world mute for the rest of the old one's run */
	td_heal_beat_at = 0.0;
	memset(td_turret_chain_at, 0, sizeof(td_turret_chain_at));
	td_reload_reply_at = -1.0;
	/* the burst's own chain: a new world owes no burst of the old */
	td_boom_queue_n = 0;
	td_boom_bursting = 0;
	memset(td_seat_next_shot, 0, sizeof(td_seat_next_shot));
	for(int c = 0; c < TD_H_SITES; ++c) {
		td_pack_tail[c] = -1;
		td_trail_sent_any[c] = 0;
		td_trail_sent_n[c] = 0;
	}
	td_rng_state = (uint32_t)time(NULL) ^ 0x9E3779B9u;
	if(td_rng_state == 0)
		td_rng_state = 1;

	TD_SET_RUNNING(1);
	if(pthread_create(&td_thread, NULL, td_server_thread, NULL) != 0) {
		log_warn("Tower Defense server: could not start the service thread");
		TD_SET_RUNNING(0);
		enet_host_destroy(td_host);
		td_host = NULL;
		memset(td_seats, 0, sizeof(td_seats));
		td_horde_stop();
		td_release_map();
		return 0;
	}

	log_info("Tower Defense server: hosting %s (%zu compressed, the horde stands) on 127.0.0.1:%d", map_path, td_map_zlib_size, TD_SERVER_PORT);
	return 1;
}
