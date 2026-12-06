/* The outfit ids made flesh (extension 0x35): one folder of models per
   outfit, loaded lazily from TowerDefense/kv6/Player/ the first time the
   outfit is drawn. A missing file leaves its part to the stand-in,
   then the undead model, then the usual part, never the game down.
   KyroSpades is GPL-3.0-or-later. See LICENSE.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "log.h"
#include "model.h"
#include "smoke_ext_outfits.h"

/* One folder per outfit, named as XRSpades' PlayerOutfit.cpp resolves
   them. The grunt outfit rotates its three sets by player id. */
static const char* const set_folders[] = {
    "ZombieGrunt1",
    "ZombieGrunt2",
    "ZombieGrunt3",
    "ZombieSpitter",
    "ZombieLeaper",
    "ZombiePurple",
    "ZombieYellow",
    "ZombieTank",
    "ZombieBoomer"
};

static const char* const part_files[SMOKE_OUTFIT_PARTS] = {
    "Dead.kv6",
    "Head.kv6",
    "Torso.kv6",
    "TorsoCrouch.kv6",
    "Arms.kv6",
    "Leg.kv6",
    "LegCrouch.kv6",
    "LegRight.kv6",
    "LegRightCrouch.kv6"
};

/* A missing right-leg file borrows the left one, as XRSpades' stand-ins do. */
static const int stand_in[SMOKE_OUTFIT_PARTS] = {
    SMOKE_OUTFIT_DEAD,
    SMOKE_OUTFIT_HEAD,
    SMOKE_OUTFIT_TORSO,
    SMOKE_OUTFIT_TORSOC,
    SMOKE_OUTFIT_ARMS,
    SMOKE_OUTFIT_LEG,
    SMOKE_OUTFIT_LEGC,
    SMOKE_OUTFIT_LEG,
    SMOKE_OUTFIT_LEGC
};

struct outfit_set {
    bool tried;
    struct kv6_t parts[SMOKE_OUTFIT_PARTS];
    struct kv6_t spade, pickaxe; /* the set's own held tools */
};

static struct outfit_set sets[sizeof(set_folders) / sizeof(*set_folders)];

/* A set loads once, on first use; a missing file leaves its part empty
   and the pick falls back. */
static void outfit_set_load(int idx) {
    struct outfit_set* set = &sets[idx];
    if(set->tried)
        return;
    set->tried = true;
    for(int i = 0; i < SMOKE_OUTFIT_PARTS; i++) {
        char path[96];
        snprintf(path, sizeof(path), "TowerDefense/kv6/Player/%s/%s", set_folders[idx], part_files[i]);
        kv6_reload(&set->parts[i], path, 0.1F);
    }
    /* The held tools ride the folder too, at the stock tool's scale:
       the spade the set digs with, the pickaxe its bash. */
    char tool[96];
    snprintf(tool, sizeof(tool), "TowerDefense/kv6/Player/%s/Spade.kv6", set_folders[idx]);
    kv6_reload(&set->spade, tool, 0.05F);
    snprintf(tool, sizeof(tool), "TowerDefense/kv6/Player/%s/Pickaxe.kv6", set_folders[idx]);
    kv6_reload(&set->pickaxe, tool, 0.05F);
    /* One line in the log names what the folder gave: a set that loaded
       nothing falls back part by part. */
    int parts = 0;
    for(int i = 0; i < SMOKE_OUTFIT_PARTS; i++)
        if(set->parts[i].voxels)
            parts++;
    log_info("Outfit set %s: %d/%d parts", set_folders[idx], parts, SMOKE_OUTFIT_PARTS);
}

static struct outfit_set* outfit_set_for(unsigned char outfit, int player_id) {
    switch(outfit) {
        case 64: /* Zombie: the grunts rotate by player id */
            return &sets[(unsigned)player_id % 3];
        case 65: return &sets[3]; /* Spitter */
        case 66: return &sets[4]; /* Leaper */
        case 67: return &sets[5]; /* Caller */
        case 68: return &sets[6]; /* Breaker */
        case 69: return &sets[7]; /* Toppler */
        case 70: return &sets[8]; /* Boomer */
        default: return NULL;
    }
}

struct kv6_t* smoke_ext_outfits_part(unsigned char outfit, int player_id, int part,
                                     struct kv6_t* undead, struct kv6_t* usual) {
    if(part < 0 || part >= SMOKE_OUTFIT_PARTS || !undead || !usual)
        return usual;
    struct outfit_set* set = outfit_set_for(outfit, player_id);
    if(set) {
        outfit_set_load((int)(set - sets));
        struct kv6_t* model = &set->parts[part];
        if(!model->voxels)
            model = &set->parts[stand_in[part]];
        if(model->voxels)
            return model;
    }
    if(outfit == 1 && undead->voxels)
        return undead;
    return usual;
}

/* The outfit's own held spade: the set's file first, its pickaxe in
   the file's place, then nothing, and the caller stands the usual
   tool in. */
struct kv6_t* smoke_ext_outfits_tool(unsigned char outfit, int player_id) {
    struct outfit_set* set = outfit_set_for(outfit, player_id);
    if(!set)
        return NULL;
    outfit_set_load((int)(set - sets));
    if(set->spade.voxels)
        return &set->spade;
    if(set->pickaxe.voxels)
        return &set->pickaxe;
    return NULL;
}

/* One special's head for the mode's own page: the skin folder its
   name points at, the same reading XRspades' page gives the cards.
   A name with no folder here keeps its square empty. */
struct kv6_t* smoke_ext_outfits_intro_head(const char* name) {
    if(!name) return NULL;
    static const struct {
        const char* name;
        int set;
    } heads[] = {
        {"Grunt", 0},   {"Tank", 7},  {"Spitter", 3},
        {"Leaper", 4},  {"Boomer", 8}, {"Breaker", 6},
        {"Healer", 5},
    };
    char base[32];
    size_t n = 0;
    while(name[n] && name[n] != ' ' && n < sizeof(base) - 1) {
        base[n] = name[n];
        n++;
    }
    base[n] = '\0';
    for(size_t k = 0; k < sizeof(heads) / sizeof(*heads); ++k) {
        if(strcmp(base, heads[k].name) == 0) {
            outfit_set_load(heads[k].set);
            struct kv6_t* model = &sets[heads[k].set].parts[SMOKE_OUTFIT_HEAD];
            return model->voxels ? model : NULL;
        }
    }
    return NULL;
}
