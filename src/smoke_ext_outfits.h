/* The outfit ids name whole model sets (extension 0x35): 64 Zombie
   through 70 Boomer, one folder of parts each, resolved the way
   PlayerOutfit.cpp does in XRSpades. KyroSpades is GPL-3.0-or-later.
   See LICENSE.
 */

#ifndef SMOKE_EXT_OUTFITS_H
#define SMOKE_EXT_OUTFITS_H

struct kv6_t;

/* The parts follow the player model's own file naming. */
enum smoke_outfit_part {
    SMOKE_OUTFIT_DEAD = 0,
    SMOKE_OUTFIT_HEAD,
    SMOKE_OUTFIT_TORSO,
    SMOKE_OUTFIT_TORSOC,
    SMOKE_OUTFIT_ARMS,
    SMOKE_OUTFIT_LEG,
    SMOKE_OUTFIT_LEGC,
    SMOKE_OUTFIT_LEGRIGHT,
    SMOKE_OUTFIT_LEGRIGHTC,
    SMOKE_OUTFIT_PARTS
};

/* Picks the outfit's own part, then its stand-in, then the undead
   model, then the usual one. Never returns NULL. */
struct kv6_t* smoke_ext_outfits_part(unsigned char outfit, int player_id, int part,
                                     struct kv6_t* undead, struct kv6_t* usual);

/* The outfit's own held spade: the set's Spade.kv6, then its
   Pickaxe.kv6, then NULL for the usual tool. The zombies dig with
   their own tools, whatever the store dressed. */
struct kv6_t* smoke_ext_outfits_tool(unsigned char outfit, int player_id);

/* One special's head for the mode's own page: the skin folder its
   name points at, or NULL when the pak gives it none. */
struct kv6_t* smoke_ext_outfits_intro_head(const char* name);

#endif
