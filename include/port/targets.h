// The restaurant's elements on screen (src/targets.c), for the controller shortcuts.
#ifndef PORT_TARGETS_H
#define PORT_TARGETS_H

#include "port/so_loader.h"

enum {
    TARGET_TABLE,  // tables and bar seats
    TARGET_FOOD,   // the counter where plates come out
    TARGET_TICKET, // where orders go to the chef
    TARGET_DISH,   // the dish cart (bus tub / dish washer)
    TARGET_PODIUM,
    TARGET_OTHER,  // drink, snack, dessert, flower... stations
    TARGET_PARTY,  // customers waiting at the door
    TARGET_DRINK,  // the drink station (the coffee pot)
    TARGET_GAME,   // the TGame window itself (not listed)
    TARGET_BOOST_UI,  // the powerups button and list (not listed)
    TARGET_MAIN_MENU, // the title screen (not listed)
};

struct target {
    int kind;
    int x, y;                      // centre, screen pixels
    int left, top, right, bottom;  // screen pixels
    int ready;                     // TARGET_FOOD: a plate is waiting
    int raw_l, raw_t, raw_r, raw_b; // the game's own rect
    void *self;
};

int targets_install(so_module *libgame); // after relocation, before the library is finalized
void targets_frame_end(void);            // after each drawFrame
int targets_list(struct target *out, int max); // what the last frame drew; 0 outside a level
int targets_toggle_boosts(void);   // opens or closes the powerups list; 0 when it is not on screen
int targets_main_menu_shown(void); // the last frame drew the title screen and no level
int targets_restore_fixed(void);    // TGameData::RestoreGameState is safe to call
void *targets_game(void);          // the TGame the last frame drew, NULL outside a level
// The first of the named game buttons on the screen in front, its centre in screen pixels.
int targets_find_button(const char *const *names, int count, int *x, int *y);

#endif
