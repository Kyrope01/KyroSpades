/* The store's own cards: the catalogue stands on its own, the pak's
   TowerDefense/Store/items.txt may reword it. A line reads "sku | name |
   description | price", a line whose sku the catalogue does not
   know is passed over, a field a line leaves out falls back to the
   catalogue's default.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "log.h"
#include "file.h"
#include "smoke_ext_store.h"

struct store_card {
    const char* sku;
    const char* label;
    unsigned char category;
    short price;
};

/* The catalogue, the wire's own indices: StoreCatalog.h's shape. */
static const struct store_card store_cards[SMOKE_STORE_CATALOG] = {
{"rifle", "Rifle", SMOKE_STORE_GUNS, 0},
{"smg", "SMG", SMOKE_STORE_GUNS, 20},
{"shotgun", "Shotgun", SMOKE_STORE_GUNS, 30},
{"rifle_dmg1", "Rifle: heavy round", SMOKE_STORE_PERKS, 25},
{"rifle_dmg2", "Rifle: heaviest", SMOKE_STORE_PERKS, 40},
{"smg_dmg1", "SMG: heavy round", SMOKE_STORE_PERKS, 30},
{"smg_dmg2", "SMG: heaviest", SMOKE_STORE_PERKS, 45},
{"shotgun_dmg1", "Shotgun: buck shot", SMOKE_STORE_PERKS, 35},
{"shotgun_dmg2", "Shotgun: slug", SMOKE_STORE_PERKS, 50},
{"ammo", "Ammo refill", SMOKE_STORE_PERKS, 5},
{"grenades", "Grenade", SMOKE_STORE_PERKS, 6},
{"hp1", "Tough skin I", SMOKE_STORE_PERKS, 15},
{"hp2", "Tough skin II", SMOKE_STORE_PERKS, 25},
{"hp3", "Tough skin III", SMOKE_STORE_PERKS, 40},
{"speed1", "Light feet I", SMOKE_STORE_PERKS, 20},
{"speed2", "Light feet II", SMOKE_STORE_PERKS, 35},
{"health", "Field dressing", SMOKE_STORE_PERKS, 8},
{"blocks", "Block bundle", SMOKE_STORE_PERKS, 4},
{"repair", "Patch the core", SMOKE_STORE_CORE, 12},
{"core_hp1", "Core plating I", SMOKE_STORE_CORE, 18},
{"core_hp2", "Core plating II", SMOKE_STORE_CORE, 30},
{"core_hp3", "Core plating III", SMOKE_STORE_CORE, 50},
{"turret1", "Sentry: SMG", SMOKE_STORE_CORE, 5},
{"turret2", "Sentry: MG", SMOKE_STORE_CORE, 10},
{"turret3", "Sentry: Minigun", SMOKE_STORE_CORE, 30},
{"rifle_lvl1", "M14 Battle Rifle", SMOKE_STORE_GUNS, 0},
{"rifle_lvl2", "Ballista", SMOKE_STORE_GUNS, 100},
{"rifle_lvl3", "Rifolver", SMOKE_STORE_GUNS, 150},
{"smg_lvl1", "MP5K", SMOKE_STORE_GUNS, 0},
{"smg_lvl2", "AK-47", SMOKE_STORE_GUNS, 100},
{"smg_lvl3", "M4 Magpul", SMOKE_STORE_GUNS, 150},
{"shotgun_lvl2", "SPAS-12", SMOKE_STORE_GUNS, 60},
{"shotgun_lvl3", "Remington", SMOKE_STORE_GUNS, 120},
{"spade_lvl2", "Bastard Sword", SMOKE_STORE_GUNS, 30},
{"spade_lvl3", "Lightsaber", SMOKE_STORE_GUNS, 60},
{"rpg", "RPG-7", SMOKE_STORE_GUNS, 120},
{"rifle_lvl4", "SV99 Forest Camo", SMOKE_STORE_GUNS, 200},
{"smg_lvl4", "M134 Minigun", SMOKE_STORE_GUNS, 200}
};

static struct smoke_store_item store_items[SMOKE_STORE_CATALOG];
static bool store_tried = false;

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
        it->category = store_cards[i].category;
        it->price = store_cards[i].price;
    }
    bytes = file_load_sized("TowerDefense/Store/items.txt", &size);
    if(!bytes) {
        log_info("Mode store: no TowerDefense/Store/items.txt, the catalogue stands");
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
    log_info("Mode store: %d cards read from TowerDefense/Store/items.txt", cards);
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
