/* The store's own cards, the wire's own catalogue: 38 items the
   server names by index. The shelf shows the weapon tiers alone -
   the dresses the ladder climbs - while every index keeps its wire
   meaning, hidden or shown. The pak's words stand in for the labels,
   the server's prices stand over the pak's.
 */
#ifndef SMOKE_EXT_STORE_H
#define SMOKE_EXT_STORE_H

#define SMOKE_STORE_CATALOG 38

enum smoke_store_category {
    SMOKE_STORE_GUNS = 0,
    SMOKE_STORE_PERKS = 1,
    SMOKE_STORE_CORE = 2,
    SMOKE_STORE_CATEGORIES = 3
};

struct smoke_store_item {
    const char* sku; /* the wire token, bought with /buy */
    char name[64]; /* the card's caption */
    char desc[192]; /* one short line under the caption */
    unsigned char category; /* the shelf the wire stands it on */
    short price; /* the pak's own word, the server may say another */
    unsigned char shown; /* the tiers the window itself puts up */
};

int smoke_ext_store_count(void);
const struct smoke_store_item* smoke_ext_store_item(int index);

struct kv6_t;

/* The card's own model, loaded lazily from TowerDefense/kv6/WeaponMods/
   the first time the window draws its square. NULL when the card has
   no model of its own or the pak gives it none. */
struct kv6_t* smoke_ext_store_thumb(int index);

/* The dress the store's word has the local player wear: a class wears
   the highest tier its owner has bought, the stock shape standing in
   until then. gun: 0 rifle, 1 SMG, 2 shotgun, 3 spade, 4 grenade.
   NULL when the wire has said nothing or the pak gives no model. */
struct kv6_t* smoke_ext_store_dress(int gun);

/* The highest tier the local player owns for the gun, the dress ladder's
   own rung: 0 when the wire names none, -1 when no store has been
   heard. The weapon's numbers (the clip, the reserve) climb the same
   ladder the server fights by. */
int smoke_ext_store_tier(int gun);

#endif
