/* The store's own cards: the catalogue stands on its own, the pak's
   TowerDefense/store/items.txt may reword it. A line reads "sku | name |
   description | price", a line whose sku the catalogue does not
   know is passed over, a field a line leaves out falls back to the
   catalogue's default. The shelf puts up the weapon tiers alone, but
   every wire index keeps its place; the dresses a class wears and the
   squares the cards stand in come from the same table.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "common.h"
#include "log.h"
#include "file.h"
#include "model.h"
#include "smoke_ext.h"
#include "smoke_ext_store.h"

struct store_card {
    const char* sku;
    const char* label;
    const char* desc;
    unsigned char category;
    unsigned char shown;
    short price;
    const char* model; /* under TowerDefense/kv6/WeaponMods/, or NULL */
};

/* The catalogue, the wire's own indices: StoreCatalog.h's shape. The
   shown flag marks the weapon tiers the window puts up; the rest keep
   their wire places, bought and priced, without a card. */
static const struct store_card store_cards[SMOKE_STORE_CATALOG] = {
{"rifle", "Rifle", "", SMOKE_STORE_GUNS, 0, 0, NULL},
{"smg", "SMG", "", SMOKE_STORE_GUNS, 0, 20, NULL},
{"shotgun", "Shotgun", "", SMOKE_STORE_GUNS, 0, 30, NULL},
{"rifle_dmg1", "Rifle: heavy round", "", SMOKE_STORE_PERKS, 0, 25, NULL},
{"rifle_dmg2", "Rifle: heaviest", "", SMOKE_STORE_PERKS, 0, 40, NULL},
{"smg_dmg1", "SMG: heavy round", "", SMOKE_STORE_PERKS, 0, 30, NULL},
{"smg_dmg2", "SMG: heaviest", "", SMOKE_STORE_PERKS, 0, 45, NULL},
{"shotgun_dmg1", "Shotgun: buck shot", "", SMOKE_STORE_PERKS, 0, 35, NULL},
{"shotgun_dmg2", "Shotgun: slug", "", SMOKE_STORE_PERKS, 0, 50, NULL},
{"ammo", "Ammo refill", "", SMOKE_STORE_PERKS, 0, 5, NULL},
{"grenades", "Grenade", "", SMOKE_STORE_PERKS, 0, 6, NULL},
{"hp1", "Tough skin I", "", SMOKE_STORE_PERKS, 0, 15, NULL},
{"hp2", "Tough skin II", "", SMOKE_STORE_PERKS, 0, 25, NULL},
{"hp3", "Tough skin III", "", SMOKE_STORE_PERKS, 0, 40, NULL},
{"speed1", "Light feet I", "", SMOKE_STORE_PERKS, 0, 20, NULL},
{"speed2", "Light feet II", "", SMOKE_STORE_PERKS, 0, 35, NULL},
{"health", "Field dressing", "", SMOKE_STORE_PERKS, 0, 8, NULL},
{"blocks", "Block bundle", "", SMOKE_STORE_PERKS, 0, 4, NULL},
{"repair", "Patch the core", "", SMOKE_STORE_CORE, 0, 12, NULL},
{"core_hp1", "Core plating I", "", SMOKE_STORE_CORE, 0, 18, NULL},
{"core_hp2", "Core plating II", "", SMOKE_STORE_CORE, 0, 30, NULL},
{"core_hp3", "Core plating III", "", SMOKE_STORE_CORE, 0, 50, NULL},
{"turret1", "Sentry: SMG", "", SMOKE_STORE_CORE, 0, 5, NULL},
{"turret2", "Sentry: MG", "", SMOKE_STORE_CORE, 0, 10, NULL},
{"turret3", "Sentry: Minigun", "", SMOKE_STORE_CORE, 0, 30, NULL},
{"rifle_lvl1", "M14 Battle Rifle", "", SMOKE_STORE_GUNS, 0, 0, NULL},
{"rifle_lvl2", "Ballista", "Rifle, tier 2 of 4.", SMOKE_STORE_GUNS, 1, 100, "RifleLvl2/Weapon.kv6"},
{"rifle_lvl3", "Rifolver", "Rifle, tier 3 of 4.", SMOKE_STORE_GUNS, 1, 250, "RifleLvl3/Weapon.kv6"},
{"smg_lvl1", "MP5K", "", SMOKE_STORE_GUNS, 0, 0, NULL},
{"smg_lvl2", "AK-47", "SMG, tier 2 of 4.", SMOKE_STORE_GUNS, 1, 100, "SMGLvl2/Weapon.kv6"},
{"smg_lvl3", "M4 Magpul", "SMG, tier 3 of 4.", SMOKE_STORE_GUNS, 1, 250, "SMGLvl3/Weapon.kv6"},
{"shotgun_lvl2", "SPAS-12", "Shotgun, tier 2 of 3.", SMOKE_STORE_GUNS, 1, 100, "ShotgunLvl2/Weapon.kv6"},
{"shotgun_lvl3", "Remington", "Shotgun, tier 3 of 3.", SMOKE_STORE_GUNS, 1, 300, "ShotgunLvl3/Weapon.kv6"},
{"spade_lvl2", "Bastard Sword", "Spade, tier 2 of 3.", SMOKE_STORE_GUNS, 1, 300, "SpadeLvl2/Spade.kv6"},
{"spade_lvl3", "Lightsaber", "Spade, tier 3 of 3.", SMOKE_STORE_GUNS, 1, 600, "SpadeLvl3/Spade.kv6"},
{"rpg", "RPG-7", "The grenade's own tier.", SMOKE_STORE_GUNS, 1, 400, "GrenadeRPG/Weapon.kv6"},
{"rifle_lvl4", "SV99 Forest Camo", "Rifle, tier 4 of 4.", SMOKE_STORE_GUNS, 1, 500, "RifleLvl4/Weapon.kv6"},
{"smg_lvl4", "M134 Minigun", "SMG, tier 4 of 4.", SMOKE_STORE_GUNS, 1, 500, "SMGLvl4/Weapon.kv6"}
};

static struct smoke_store_item store_items[SMOKE_STORE_CATALOG];
static bool store_tried = false;

/* The card squares' own models, one a card, loaded the first time the
   window asks for them. */
static struct kv6_t store_thumbs[SMOKE_STORE_CATALOG];
static bool thumb_tried[SMOKE_STORE_CATALOG];

static int store_find(const char* sku, size_t len) {
    int i;
    for(i = 0; i < SMOKE_STORE_CATALOG; ++i) {
        const char* known = store_cards[i].sku;
        if(strlen(known) == len && memcmp(known, sku, len) == 0)
            return i;
    }
    return -1;
}

/* Trim spaces and tabs off both ends of a slice. */
static void store_trim(const char** s, size_t* len) {
    while(*len > 0 && (**s == ' ' || **s == '\t')) { (*s)++; (*len)--; }
    while(*len > 0 && ((*s)[*len - 1] == ' ' || (*s)[*len - 1] == '\t'))
        (*len)--;
}

static void store_copy(char* dst, size_t cap, const char* s, size_t len) {
    if(len >= cap) len = cap - 1;
    memcpy(dst, s, len);
    dst[len] = '\0';
}

/* One line: "sku | name | description | price". Returns 1 when the
   catalogue knows the sku and the line reworded its card. */
static int store_line(const char* line, size_t len) {
    const char* fields[4];
    size_t flen[4];
    int nf = 0;
    size_t start = 0;
    size_t k;
    int idx;
    for(k = 0; k <= len; ++k) {
        if(k == len || line[k] == '|') {
            const char* f = line + start;
            size_t fl = k - start;
            store_trim(&f, &fl);
            if(nf < 4) {
                fields[nf] = f;
                flen[nf] = fl;
            }
            nf++;
            start = k + 1;
        }
    }
    if(nf == 0 || flen[0] == 0)
        return 0;
    idx = store_find(fields[0], flen[0]);
    if(idx < 0)
        return 0;
    {
        struct smoke_store_item* it = &store_items[idx];
        if(nf > 1 && flen[1] > 0)
            store_copy(it->name, sizeof(it->name), fields[1], flen[1]);
        if(nf > 2 && flen[2] > 0)
            store_copy(it->desc, sizeof(it->desc), fields[2], flen[2]);
        if(nf > 3 && flen[3] > 0) {
            char price[16];
            store_copy(price, sizeof(price), fields[3], flen[3]);
            it->price = (short)atoi(price);
        }
    }
    return 1;
}

/* The pak's own words, read once: a field a line leaves out stands
   as the catalogue wrote it. */
static void store_load(void) {
    size_t size = 0;
    unsigned char* bytes;
    const char* p;
    const char* end;
    char line[512];
    int cards = 0;
    int i;
    store_tried = true;
    for(i = 0; i < SMOKE_STORE_CATALOG; ++i) {
        struct smoke_store_item* it = &store_items[i];
        memset(it, 0, sizeof(*it));
        it->sku = store_cards[i].sku;
        store_copy(it->name, sizeof(it->name), store_cards[i].label,
                   strlen(store_cards[i].label));
        store_copy(it->desc, sizeof(it->desc), store_cards[i].desc,
                   strlen(store_cards[i].desc));
        it->category = store_cards[i].category;
        it->price = store_cards[i].price;
        it->shown = store_cards[i].shown;
    }
    bytes = file_load_sized("TowerDefense/store/items.txt", &size);
    if(!bytes) {
        log_info("Mode store: no TowerDefense/store/items.txt, the catalogue stands");
        return;
    }
    p = (const char*)bytes;
    end = p + size;
    while(p < end) {
        const char* nl = memchr(p, '\n', (size_t)(end - p));
        const char* s = p;
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        const char* t;
        size_t tl;
        p = nl ? nl + 1 : end;
        if(len > 0 && s[len - 1] == '\r')
            len--;
        if(len >= sizeof(line))
            len = sizeof(line) - 1;
        memcpy(line, s, len);
        line[len] = '\0';
        t = line;
        tl = len;
        store_trim(&t, &tl);
        if(tl == 0 || t[0] == '#')
            continue;
        cards += store_line(line, len);
    }
    free(bytes);
    log_info("Mode store: %d cards read from TowerDefense/store/items.txt", cards);
}

int smoke_ext_store_count(void) {
    return SMOKE_STORE_CATALOG;
}

const struct smoke_store_item* smoke_ext_store_item(int index) {
    if(!store_tried)
        store_load();
    if(index < 0 || index >= SMOKE_STORE_CATALOG)
        return NULL;
    return &store_items[index];
}

/* The card's square: the tier's own model from the pak's WeaponMods
   tree, tried once, NULL when the pak gives none. */
struct kv6_t* smoke_ext_store_thumb(int index) {
    if(index < 0 || index >= SMOKE_STORE_CATALOG)
        return NULL;
    if(!store_tried)
        store_load();
    if(!thumb_tried[index]) {
        thumb_tried[index] = true;
        if(store_cards[index].model) {
            char path[96];
            snprintf(path, sizeof(path), "TowerDefense/kv6/WeaponMods/%s",
                     store_cards[index].model);
            kv6_reload(&store_thumbs[index], path, 0.1F);
        }
    }
    return store_thumbs[index].voxels ? &store_thumbs[index] : NULL;
}

/* The dresses, one ladder rung a row: the wire index that owns it, the
   class it dresses, the rung it is and the pak folder that carries it.
   The tier 1 rungs are granted at spawn, so a class wears its floor
   from the first breath; the shotgun and the spade climb from their
   stock shape and the grenade has the one rung. */
struct store_dress {
    int index;
    int gun;
    int tier;
    const char* folder;
    const char* file;
};

static const struct store_dress store_dresses[] = {
{25, 0, 1, "RifleLvl1", "Weapon.kv6"},
{26, 0, 2, "RifleLvl2", "Weapon.kv6"},
{27, 0, 3, "RifleLvl3", "Weapon.kv6"},
{36, 0, 4, "RifleLvl4", "Weapon.kv6"},
{28, 1, 1, "SMGLvl1", "Weapon.kv6"},
{29, 1, 2, "SMGLvl2", "Weapon.kv6"},
{30, 1, 3, "SMGLvl3", "Weapon.kv6"},
{37, 1, 4, "SMGLvl4", "Weapon.kv6"},
{31, 2, 2, "ShotgunLvl2", "Weapon.kv6"},
{32, 2, 3, "ShotgunLvl3", "Weapon.kv6"},
{33, 3, 2, "SpadeLvl2", "Spade.kv6"},
{34, 3, 3, "SpadeLvl3", "Spade.kv6"},
{35, 4, 1, "GrenadeRPG", "Weapon.kv6"}
};

static struct kv6_t dress_models[sizeof(store_dresses) / sizeof(*store_dresses)];
static bool dress_tried[sizeof(store_dresses) / sizeof(*store_dresses)];

/* The stock model a class falls back to, whose scale the dress wears. */
static const struct kv6_t* dress_stock(int gun) {
    switch(gun) {
        case 0: return &model_semi;
        case 1: return &model_smg;
        case 2: return &model_shotgun;
        case 3: return &model_spade;
        default: return &model_grenade;
    }
}

/* The rung the store's word has the class climb to: the highest tier
   owned for the gun, 0 when the wire names none. -1 when no store has
   been heard at all, so a world the store never stood in keeps the
   stock table. The weapon's own numbers (the clip, the reserve) read
   the same ladder the server fights by, rung by rung. */
int smoke_ext_store_tier(int gun) {
    const struct smoke_store* store = smoke_ext_store();
    if(!store || !store->received)
        return -1;
    int best = 0;
    for(size_t k = 0; k < sizeof(store_dresses) / sizeof(*store_dresses); ++k) {
        if(store_dresses[k].gun != gun)
            continue;
        int owned = 0;
        for(int j = 0; j < store->owned_count; ++j)
            if(store->owned[j].index == (uint8_t)store_dresses[k].index
               && store->owned[j].level >= 1)
                owned = 1;
        if(owned && store_dresses[k].tier > best)
            best = store_dresses[k].tier;
    }
    return best;
}

/* The dresser's own fitter, read warm while the game draws: the pak's
   TowerDefense/kv6/WeaponMods/scale.txt, polled once a second, so a
   model's size is tuned without a rebuild or a restart. A line reads
   a multiplier on its own, worn by every dress, or "<folder>
   multiplier", worn by that dress alone; a line that opens with a
   word the table does not know, or says no number, is passed over.
   No file leaves the stock scale standing; a file taken away leaves
   the last fit it said standing too. */
static char dress_scale_text[4096];
static time_t dress_scale_at = 0;
static float dress_scale_all = 1.0F;
static float dress_scale_one[sizeof(store_dresses) / sizeof(*store_dresses)];

/* The fits the code itself hands the dresses, the fitter's own
   defaults: each dress's size is said here, worn before any line of
   scale.txt says another (a dress's own line overrules, a bare number
   scales every one of them together). */
static const float dress_scale_defaults[sizeof(store_dresses) / sizeof(*store_dresses)] = {
    1.0F,    /* RifleLvl1 */
    1.15F,   /* RifleLvl2 */
    5.0F,    /* RifleLvl3 */
    1.0F,    /* RifleLvl4 */
    1.0F,    /* SMGLvl1 */
    1.0F,    /* SMGLvl2 */
    0.51F,   /* SMGLvl3 */
    1.0F,    /* SMGLvl4 */
    0.3F,    /* ShotgunLvl2 */
    1.2F,    /* ShotgunLvl3 */
    1.0F,    /* SpadeLvl2 */
    1.0F,    /* SpadeLvl3 */
    1.2F,    /* GrenadeRPG */
};

static float dress_scale(int dress) {
    if(dress_scale_one[dress] > 0.0F)
        return dress_scale_one[dress];
    return dress_scale_all * dress_scale_defaults[dress];
}

static void dress_reload(int dress) {
    char path[96];
    const float fit = dress_scale(dress);
    snprintf(path, sizeof(path), "TowerDefense/kv6/WeaponMods/%s/%s",
             store_dresses[dress].folder, store_dresses[dress].file);
    kv6_reload(&dress_models[dress], path,
               dress_stock(store_dresses[dress].gun)->scale * fit);
    /* the fitter's own word, so a size the eye does not see is read
       in the console instead of guessed at */
    if(fit != 1.0F)
        log_info("Mode store: %s dress wears %.2f",
                 store_dresses[dress].folder, fit);
}

static void dress_scale_poll(void) {
    size_t size = 0;
    unsigned char* bytes;
    char text[4096];
    float all = dress_scale_all;
    float one[sizeof(store_dresses) / sizeof(*store_dresses)];
    time_t at = time(NULL);
    char* p;
    char* end;
    size_t k;
    if(at == dress_scale_at)
        return;
    dress_scale_at = at;
    bytes = file_load_sized("TowerDefense/kv6/WeaponMods/scale.txt", &size);
    if(!bytes)
        return;
    if(size >= sizeof(text))
        size = sizeof(text) - 1;
    memcpy(text, bytes, size);
    text[size] = '\0';
    free(bytes);
    if(strcmp(text, dress_scale_text) == 0)
        return;
    /* the lines, read one by one: a bare number fits every dress, a
       word before the number fits the dress that bears the word */
    memset(one, 0, sizeof(one));
    p = text;
    end = text + size;
    while(p < end) {
        const char* nl = memchr(p, '\n', (size_t)(end - p));
        const char* s = p;
        char line[80];
        char word[64];
        float value;
        char* q;
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        p = (char*)(nl ? nl + 1 : end);
        if(len > 0 && s[len - 1] == '\r')
            len--;
        if(len >= sizeof(line))
            len = sizeof(line) - 1;
        memcpy(line, s, len);
        line[len] = '\0';
        q = line;
        while(*q == ' ' || *q == '\t' || *q == '\r')
            q++;
        if(*q == '\0' || *q == '#')
            continue;
        if(*q == '-' || *q == '.' || (*q >= '0' && *q <= '9')) {
            /* a bare number fits every dress; a number it cannot read
               leaves the fit it had */
            float read;
            if(sscanf(q, "%f", &read) == 1 && isfinite(read) && read > 0.0F)
                all = read;
            continue;
        }
        if(sscanf(q, "%63s %f", word, &value) != 2)
            continue;
        /* A size the eye cannot see is no size at all: an infinite or
           nonsensical fit would be worn as it stands, so it leaves the
           fit the dress had. */
        if(!isfinite(value) || value <= 0.0F)
            continue;
        for(k = 0; k < sizeof(store_dresses) / sizeof(*store_dresses); ++k)
            if(strcmp(store_dresses[k].folder, word) == 0)
                one[k] = value;
    }
    memcpy(dress_scale_text, text, strlen(text) + 1);
    dress_scale_all = all;
    memcpy(dress_scale_one, one, sizeof(one));
    for(k = 0; k < sizeof(store_dresses) / sizeof(*store_dresses); ++k)
        if(dress_tried[k])
            dress_reload(k);
}

struct kv6_t* smoke_ext_store_dress(int gun) {
    const struct smoke_store* store = smoke_ext_store();
    if(!store || !store->received)
        return NULL;
    dress_scale_poll();
    int best = -1;
    for(size_t k = 0; k < sizeof(store_dresses) / sizeof(*store_dresses); ++k) {
        if(store_dresses[k].gun != gun)
            continue;
        int owned = 0;
        for(int j = 0; j < store->owned_count; ++j)
            if(store->owned[j].index == (uint8_t)store_dresses[k].index
               && store->owned[j].level >= 1)
                owned = 1;
        if(!owned)
            continue;
        if(best < 0 || store_dresses[k].tier > store_dresses[best].tier)
            best = (int)k;
    }
    if(best < 0)
        return NULL;
    if(!dress_tried[best]) {
        dress_tried[best] = true;
        dress_reload(best);
    }
    return dress_models[best].voxels ? &dress_models[best] : NULL;
}
