// The cheat menu's actions (src/cheats.c), run with the game's own functions.
#ifndef PORT_CHEATS_H
#define PORT_CHEATS_H

#include "port/so_loader.h"

enum {
    CHEAT_NONE,
    CHEAT_REWIND,     // the level as it was 15 seconds ago
    CHEAT_BUY_PACKS,  // every store item answered as bought
    CHEAT_UNLOCK,     // every level beaten with its goal star only, every restaurant open
    CHEAT_MONEY,      // +10000 tips
    CHEAT_BOOSTS,     // +50 of every powerup
    CHEAT_FREE_STORE, // toggle: the store's Buy buttons succeed without paying
};

void cheats_init(so_module *libgame);
int cheats_enabled(void);              // off when sdmc:/switch/dinerdash/no_cheats exists
void cheats_request(int action);       // from the menu; runs at the next cheats_update
void cheats_update(void *env, void *cls); // game thread, between frames
int cheats_free_store(void);
int cheats_money(void);                // the current tips, -1 when unknown
int cheats_sku_count(void);
const char *cheats_status(void);       // what the last action did

#endif
