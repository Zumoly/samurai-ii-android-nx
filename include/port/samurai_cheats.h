#ifndef SAMURAI_CHEATS_H
#define SAMURAI_CHEATS_H

#define SAMURAI_CONTROLS_HINT \
    "L3 MOUSE   ZR CLICK   MINUS RATIO   R3 CHEATS\n" \
    "ZL+Y SPLIT   ZL+X BEHEAD"

enum samurai_cheat_action {
    SAMURAI_REFILL, SAMURAI_INFINITE, SAMURAI_KARMA, SAMURAI_COMBOS,
    SAMURAI_HALF, SAMURAI_BEHEAD
};
int samurai_cheat(enum samurai_cheat_action action);
int samurai_infinite_hp(void);
// Nonzero while the in-game pause menu or the shop is open.
int samurai_menu_open(void);
void samurai_cheat_tick(void);
void *samurai_register_icall(const char *name, const void *implementation);

#ifdef PORT_QEMU
void samurai_test_spawn_enemy(void);
#endif

#endif
