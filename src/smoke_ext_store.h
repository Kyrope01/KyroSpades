/* The store's own cards, the wire's own catalogue: 38 items the
   server names by index. The pak's words stand in for the labels,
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
    unsigned char category; /* the shelf it stands on */
    short price; /* the pak's own word, the server may say another */
};

int smoke_ext_store_count(void);
const struct smoke_store_item* smoke_ext_store_item(int index);

#endif
