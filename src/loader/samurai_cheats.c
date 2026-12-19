#include "port/samurai_cheats.h"
#include "port/so_loader.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct vector3 { float x, y, z; };

static struct {
    void *(*domain)(void);
    void *(*open)(void *, const char *);
    void *(*image)(void *);
    void *(*find)(void *, const char *, const char *);
    void *(*method)(void *, const char *, int);
    void *(*field)(void *, const char *);
    void (*get_static)(void *, void *);
    void (*get_field)(void *, void *, void *);
    void (*set_field)(void *, void *, void *);
    void *(*invoke)(const void *, void *, void **, void **);
    void *(*unbox)(void *);
    uintptr_t (*array_length)(void *);
    void *(*object_class)(void *);
    void *(*field_object)(void *, void *);
    void *(*resolve)(const char *);
    void *player, *mission, *game, *owner, *board, *invulnerable, *combo_levels;
    void *heal, *get_money, *set_money, *unlock, *get_combo, *transform;
    void *is_alive, *is_player, *position, *critical, *current_zone, *enemies, *game_state;
    int horizontal, beheaded, half, combo_max, state_menu, state_shop;
    int ready;
} api;

static int infinite_hp, old_invulnerability;
static void *last_board;
static uintptr_t critical_random_return;
static __thread int forced_roll = -1;
static int (*unity_random_range)(int, int);

static int special_random_range(int low, int high)
{
    if (forced_roll >= 0 && low == 0 && high == 100 &&
        (uintptr_t)__builtin_return_address(0) == critical_random_return) {
        int value = forced_roll;
        forced_roll = -1;
        return value;
    }
    return unity_random_range(low, high);
}

void *samurai_register_icall(const char *name, const void *implementation)
{
    if (!strcmp(name, "UnityEngine.Random::RandomRangeInt")) {
        unity_random_range = implementation;
        return special_random_range;
    }
    return (void *)implementation;
}

static void *invoke(void *method, void *object, void **arguments, int *ok)
{
    void *exception = NULL;
    void *result = api.invoke(method, object, arguments, &exception);
    *ok = !exception;
    return result;
}

static void *klass(void *image, const char *name)
{
    return api.find(image, "", name);
}

static int enum_value(void *type, const char *name, int *value)
{
    void *field = api.field(type, name);
    void *box = field ? api.field_object(field, NULL) : NULL;
    if (!box) { fprintf(stderr, "Cheat enum missing %s\n",name); return 0; }
    *value = *(int *)api.unbox(box);
    return 1;
}

static int bind(void)
{
    if (api.ready) return 1;
    so_module *module = so_find("libil2cpp.so");
    if (!module) return 0;
#define SYMBOL(member, name) do { api.member = so_symbol(module, "il2cpp_" name); if (!api.member) { fprintf(stderr, "Cheat binding missing %s\n", name); return 0; } } while (0)
    SYMBOL(domain, "domain_get");
    SYMBOL(open, "domain_assembly_open");
    SYMBOL(image, "assembly_get_image");
    SYMBOL(find, "class_from_name");
    SYMBOL(method, "class_get_method_from_name");
    SYMBOL(field, "class_get_field_from_name");
    SYMBOL(get_static, "field_static_get_value");
    SYMBOL(get_field, "field_get_value");
    SYMBOL(set_field, "field_set_value");
    SYMBOL(invoke, "runtime_invoke");
    SYMBOL(unbox, "object_unbox");
    SYMBOL(array_length, "array_length");
    SYMBOL(object_class, "object_get_class");
    SYMBOL(field_object, "field_get_value_object");
    SYMBOL(resolve, "resolve_icall");
#undef SYMBOL
    void *assembly = api.open(api.domain(), "Assembly-CSharp");
    void *engine = api.open(api.domain(), "UnityEngine.CoreModule");
    if (!assembly || !engine) { fprintf(stderr, "Cheat assemblies %d %d\n", !!assembly, !!engine); return 0; }
    void *image = api.image(assembly);
    void *player = klass(image, "Player"), *component = klass(image, "ComponentPlayer");
    void *mission = klass(image, "Mission"), *game = klass(image, "Game");
    void *board = klass(image, "BlackBoard"), *agent = klass(image, "Agent");
    void *transform = api.find(api.image(engine), "UnityEngine", "Transform");
    void *critical_type = klass(image, "E_CriticalHitType");
    void *body_type = klass(image, "E_DeadBodyType");
    void *combo_type = klass(image, "E_ComboLevel");
    void *state_type = klass(image, "E_GameState");
    if (!player || !component || !mission || !game || !board || !agent ||
        !critical_type || !body_type || !combo_type || !state_type || !transform) {
        fprintf(stderr, "Cheat classes %d%d%d%d%d%d%d%d%d%d\n", !!player, !!component, !!mission, !!game,
                !!board, !!agent, !!critical_type, !!body_type, !!combo_type, !!transform);
        return 0;
    }
#define FIELD(member, cls, name) do { api.member = api.field(cls, name); if (!api.member) { fprintf(stderr, "Cheat binding missing %s\n", name); return 0; } } while (0)
#define METHOD(member, cls, name, count) do { api.member = api.method(cls, name, count); if (!api.member) { fprintf(stderr, "Cheat binding missing %s\n", name); return 0; } } while (0)
    FIELD(player, player, "Instance");
    FIELD(mission, mission, "Instance");
    FIELD(game, game, "_Instance");
    FIELD(owner, component, "Owner");
    FIELD(board, agent, "BlackBoard");
    FIELD(transform, agent, "Transform");
    FIELD(invulnerable, board, "Invulnerable");
    FIELD(combo_levels, game, "ComboLevel");
    FIELD(game_state, game, "_GameState");
    METHOD(heal, component, "HealToFullHealth", 0);
    METHOD(get_money, game, "get_Money", 0);
    METHOD(set_money, game, "set_Money", 1);
    METHOD(unlock, game, "UnlockCombo", 2);
    METHOD(get_combo, game, "GetUnlockedCombo", 1);
    METHOD(is_alive, agent, "get_IsAlive", 0);
    METHOD(is_player, agent, "get_IsPlayer", 0);
    METHOD(position, agent, "get_Position", 0);
    METHOD(critical, agent, "ReceiveCriticalHit", 3);
    FIELD(current_zone, mission, "CurrentGameZone");
    FIELD(enemies, klass(image, "GameZoneBaze"), "_Enemies");
#undef METHOD
#undef FIELD
    if (!enum_value(critical_type, "Horizontal", &api.horizontal) ||
        !enum_value(body_type, "Beheaded", &api.beheaded) || !enum_value(body_type, "HalfBody", &api.half) ||
        !enum_value(combo_type, "Three", &api.combo_max) ||
        !enum_value(state_type, "IngameMenu", &api.state_menu) || !enum_value(state_type, "Shop", &api.state_shop)) return 0;
    // Android v1.5.0's horizontal critical-hit branch selects a body prefab
    // with Random.Range(0, 100). Only override the roll from that call site.
    critical_random_return = module->base + 0x3ff8d4;
#ifdef PORT_QEMU
    fprintf(stderr, "Cheat managed bindings: horizontal=%d beheaded=%d half=%d comboMax=%d\n",
            api.horizontal, api.beheaded, api.half, api.combo_max);
#endif
    api.ready = 1;
    return 1;
}

static void *singleton(void *field)
{
    void *object = NULL;
    api.get_static(field, &object);
    return object;
}

static void *object_field(void *object, void *field)
{
    void *value = NULL;
    if (object && field) api.get_field(object, field, &value);
    return value;
}

static int predicate(void *method, void *instance)
{
    int ok;
    void *box = invoke(method, instance, NULL, &ok);
    return ok && box && *(const uint8_t *)api.unbox(box);
}

static void apply_infinite_hp(void *board)
{
    uint8_t value = 0;
    if (board != last_board) {
        last_board = board;
        if (board) api.get_field(board, api.invulnerable, &value);
        old_invulnerability = value;
    }
    if (board) {
        value = 1;
        api.set_field(board, api.invulnerable, &value);
    }
}

int samurai_infinite_hp(void) { return infinite_hp; }

int samurai_menu_open(void)
{
    // Binding needs Assembly-CSharp loaded: retry about once a second until it is.
    static unsigned attempts;
    if (!api.ready && (attempts++ % 60 || !bind())) return 0;
    void *game = singleton(api.game);
    int state = -1;
    if (game) api.get_field(game, api.game_state, &state);
    return state == api.state_menu || state == api.state_shop;
}

void samurai_cheat_tick(void)
{
    if (!infinite_hp || !api.ready) return;
    if (!singleton(api.mission)) {
        last_board = NULL;
        return;
    }
    void *player = singleton(api.player);
    void *agent = object_field(player, api.owner);
    if (infinite_hp) apply_infinite_hp(object_field(agent, api.board));

}

static int get_position(void *agent, struct vector3 *position)
{
    int ok;
    void *box = invoke(api.position, agent, NULL, &ok);
    if (!box || !ok) return 0;
    memcpy(position, api.unbox(box), sizeof *position);
    return 1;
}

static int special_action(enum samurai_cheat_action action, void *player)
{
    struct vector3 from;
    if (!get_position(player, &from)) return 0;
    int ok;
    void *zone = object_field(singleton(api.mission), api.current_zone);
    void *list = object_field(zone, api.enemies);
    int count = 0;
    void **agents = NULL;
    if (list) {
        void *list_class = api.object_class(list);
        void *size = api.field(list_class, "_size");
        void *array = object_field(list, api.field(list_class, "_items"));
        if (size && array) {
            api.get_field(list, size, &count);
            if (count < 0 || (uintptr_t)count > api.array_length(array)) return 0;
            // The AArch32 IL2CPP array header is four words, followed by references.
            agents = (void **)((char *)array + 4 * sizeof(uintptr_t));
        }
    }
#ifdef PORT_QEMU
    fprintf(stderr, "Cheat current zone=%d enemy count=%d\n", !!zone, count);
#endif
    float best = 25.0f;
    void *target = NULL;
    for (int i = 0; i < count; ++i) {
        void *agent = agents[i];
        if (!agent || agent == player || predicate(api.is_player, agent) || !predicate(api.is_alive, agent))
            continue;
        struct vector3 pos;
        if (!get_position(agent, &pos)) continue;
        struct vector3 offset = {pos.x - from.x, pos.y - from.y, pos.z - from.z};
        float distance = offset.x * offset.x + offset.y * offset.y + offset.z * offset.z;
        if (distance < best) {
            best = distance;
            target = agent;
        }
    }
    if (!target || !unity_random_range) return 0;
    int variant = action == SAMURAI_HALF ? api.half : api.beheaded;
    static const int rolls[] = {10, 45, 80};
    if (variant < 0 || variant > 2) return 0;
    forced_roll = rolls[variant];
    uint8_t effect_only = 0;
    void *hit_args[] = {player, &api.horizontal, &effect_only};
    invoke(api.critical, target, hit_args, &ok);
    int consumed = forced_roll < 0;
    forced_roll = -1;
    return ok && consumed;
}

int samurai_cheat(enum samurai_cheat_action action)
{
    if (!bind()) return 0;
    void *game = singleton(api.game);
    if (!game) return 0;
    int ok;
    if (action == SAMURAI_KARMA) {
        void *box = invoke(api.get_money, game, NULL, &ok);
        if (!box || !ok) return 0;
        int money = *(int *)api.unbox(box);
        int value = money > INT_MAX - 1000 ? INT_MAX : money + 1000;
        void *args[] = {&value};
        invoke(api.set_money, game, args, &ok);
        return ok;
    }
    if (action == SAMURAI_COMBOS) {
        void *levels = object_field(game, api.combo_levels);
        uintptr_t count = levels ? api.array_length(levels) : 0;
        if (!count || count > 64) return 0;
        for (int i = 0; i < (int)count; ++i) {
            void *args[] = {&i, &api.combo_max};
            invoke(api.unlock, game, args, &ok);
            if (!ok) return 0;
            void *box = invoke(api.get_combo, game, args, &ok);
            if (!ok || !box || *(int *)api.unbox(box) < api.combo_max) return 0;
            int *equipped_levels = (int *)((char *)levels + 4 * sizeof(uintptr_t));
            equipped_levels[i] = api.combo_max;
        }
        return 1;
    }
    if (!singleton(api.mission)) return 0;
    void *player = singleton(api.player);
    void *agent = object_field(player, api.owner);
    void *board = object_field(agent, api.board);
    if (!board || !predicate(api.is_alive, agent)) return 0;
    switch (action) {
    case SAMURAI_REFILL:
        invoke(api.heal, player, NULL, &ok);
        return ok;
    case SAMURAI_INFINITE:
        infinite_hp = !infinite_hp;
        if (infinite_hp) {
            last_board = NULL;
            apply_infinite_hp(board);
        } else if (last_board == board) {
            uint8_t value = old_invulnerability;
            api.set_field(board, api.invulnerable, &value);
            last_board = NULL;
        }
        return 1;
    default:
        return special_action(action, agent);
    }
}


#ifdef PORT_QEMU
void samurai_test_spawn_enemy(void)
{
    if (!bind()) return;
    void *mission = singleton(api.mission);
    void *agent = object_field(singleton(api.player), api.owner);
    void *zone = object_field(mission, api.current_zone);
    void *list = object_field(zone, api.enemies);
    if (!agent || !list) return;
    void *transform = object_field(agent, api.transform);
    int ok;
    void *image = api.image(api.open(api.domain(), "Assembly-CSharp"));
    void *cache_array = object_field(mission, api.field(klass(image, "Mission"), "HumansCache"));
    if (!cache_array || !api.array_length(cache_array)) return;
    void **caches = (void **)((char *)cache_array + 4 * sizeof(uintptr_t));
    int enemy_type;
    api.get_field(caches[0], api.field(api.object_class(caches[0]), "EnemyType"), &enemy_type);
    void *spawn = api.method(api.object_class(mission), "GetHuman", 2);
    void *spawn_args[] = {&enemy_type, transform};
    void *object = spawn ? invoke(spawn, mission, spawn_args, &ok) : NULL;
    if (!object || !ok) {
        fprintf(stderr, "Cheat test spawn failed for type %d\n", enemy_type);
        return;
    }
    so_module *module = so_find("libil2cpp.so");
    void *(*class_type)(void *) = so_symbol(module, "il2cpp_class_get_type");
    void *(*type_object)(void *) = so_symbol(module, "il2cpp_type_get_object");
    void (*get_component)(void *, void *, void **) = api.resolve("UnityEngine.GameObject::GetComponentFastPath");
    void *target = NULL;
    if (get_component)
        get_component(object, type_object(class_type(klass(image, "Agent"))), &target + 1);
    void *add = api.method(api.object_class(list), "Add", 1);
    if (target && add) {
        void *add_args[] = {target};
        invoke(add, list, add_args, &ok);
    }
    fprintf(stderr, "Cheat test spawn target=%d add=%d result=%d\n", !!target, !!add, ok);
}
#endif
