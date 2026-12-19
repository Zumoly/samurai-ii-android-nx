#include "port/bionic_thread.h"
#include "port/fake_jni.h"
#include "port/gles_backend.h"
#include "port/so_loader.h"
#include "port/samurai_cheats.h"

#include <stdio.h>
#include <string.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

#ifdef PORT_QEMU
#define GAME_ROOT "host:/sd"
#else
#define GAME_ROOT "sdmc:/switch/samurai_ii_android"
#endif

void b_libc_init(void);
int b_gc_bridge_init(const so_module *);
volatile int port_frame = -1;
b_pthread_t port_main_thread;
static const char *const libraries[] = { "libmain.so", "libil2cpp.so", "libunity.so" };
enum { library_count = sizeof libraries / sizeof libraries[0] };
static so_module *modules[library_count];

static int use_native_display_clock(so_module *unity)
{
    // Unity 2019.4.40f1 calls Android's Choreographer during the splash
    // transition. That thread requires a Java Looper. Horizon already paces
    // EGL swaps via the deko3D swapchain, so omit only its setup call.
    static const uint8_t expected[] = {0x04, 0xf0, 0x5d, 0xf9, 0x0a, 0xf0, 0x19, 0xfe, 0x20, 0x78};
    static const uint8_t thumb_nop[] = {0xaf, 0xf3, 0x00, 0x80};
    const unsigned offset = 0x20b126;
    if (unity->span < offset + sizeof expected) return -1;
    uint8_t *sequence = (uint8_t *)(unity->load + offset);
    if (memcmp(sequence, expected, sizeof expected)) return -1;
    memcpy(sequence + 4, thumb_nop, sizeof thumb_nop);
    return 0;
}

static int use_local_save_storage(so_module *il2cpp)
{
    // GameLoaderScene.Start already handles a missing remote save service.
    // On Horizon, Google Play has no service to call the completion delegate.
    // Leave r0 null at the provider lookup so the game's local path runs.
    static const uint32_t expected[] = {0xe3a00000, 0xebfdc9e0, 0xe3500000, 0xe5840010, 0x0a000007};
    const unsigned offset = 0x3043b8;
    if (il2cpp->span < offset + sizeof expected) return -1;
    uint32_t *sequence = (uint32_t *)(il2cpp->load + offset);
    if (memcmp(sequence, expected, sizeof expected)) return -1;
    sequence[1] = 0xe320f000; // ARM NOP
    return 0;
}

int game_load(FILE *log)
{
    b_libc_init();
    so_set_lib_dir(GAME_ROOT "/lib");
    for (unsigned i = 0; i < library_count; ++i) {
        char path[128];
        snprintf(path, sizeof path, GAME_ROOT "/lib/%s", libraries[i]);
        modules[i] = so_load(libraries[i], path);
        if (!modules[i]) {
            fprintf(log, "ELF load failed: %s\n", libraries[i]);
            return -1;
        }
    }
    for (unsigned i = 0; i < library_count; ++i) {
        if (so_relocate(modules[i])) return -1;
        so_patch_kuser(modules[i]);
        fprintf(log, "Relocated %s (%u unresolved)\n", libraries[i], modules[i]->unresolved);
    }
    unsigned unresolved = so_unresolved_count();
    for (unsigned i = 0; i < unresolved; ++i) fprintf(log, "Missing import: %s\n", so_unresolved_name(i));
    if (b_gc_bridge_init(modules[1])) return -1;
    if (use_native_display_clock(modules[2])) {
        fprintf(log, "Unsupported Unity display-clock sequence\n");
        return -1;
    }
    fprintf(log, "Using the Horizon display clock\n");
    if (use_local_save_storage(modules[1])) {
        fprintf(log, "Unsupported Unity remote save setup\n");
        return -1;
    }
    fprintf(log, "Using the game's local save path\n");
    for (unsigned i = 0; i < library_count; ++i) {
        if (so_finalize(modules[i])) return -1;
    }
    for (unsigned i = 0; i < library_count; ++i) {
        fprintf(log, "Running constructors: %s\n", libraries[i]);
        fflush(log);
        so_run_init(modules[i]);
    }
    return 0;
}

static uint32_t pad_buttons, pad_changed;
static float pad_x, pad_y;
static unsigned pad_input_bindings;
static void (*register_guest_icall)(const char *, const void *);
static unsigned char (*original_held)(int), (*original_down)(int), (*original_up)(int);
static float (*original_axis)(void *), (*original_raw_axis)(void *);

static uint32_t pad_bit(int key)
{
    if (key >= 350 && key < 370) key -= 20;
    return key >= 330 && key < 350 ? 1u << (key - 330) : 0;
}

static unsigned char port_key_held(int key)
{
    return (pad_buttons & pad_bit(key)) != 0 || original_held(key);
}

static unsigned char port_key_down(int key)
{
    return (pad_buttons & pad_changed & pad_bit(key)) != 0 || original_down(key);
}

static unsigned char port_key_up(int key)
{
    return (~pad_buttons & pad_changed & pad_bit(key)) != 0 || original_up(key);
}

static float port_axis(void *string, float (*original)(void *))
{
    int (*length)(void *) = so_symbol(modules[1], "il2cpp_string_length");
    const uint16_t *(*chars)(void *) = so_symbol(modules[1], "il2cpp_string_chars");
    if (string && length && chars) {
        static const uint16_t horizontal[] = {'H','o','r','i','z','o','n','t','a','l'};
        static const uint16_t vertical[] = {'V','e','r','t','i','c','a','l'};
        int count = length(string);
        const uint16_t *name = chars(string);
        if (count == 10 && pad_x && !memcmp(name, horizontal, sizeof horizontal)) return pad_x;
        if (count == 8 && pad_y && !memcmp(name, vertical, sizeof vertical)) return pad_y;
    }
    return original(string);
}

static float port_axis_smooth(void *name) { return port_axis(name, original_axis); }
static float port_axis_raw(void *name) { return port_axis(name, original_raw_axis); }

static int (*read_preference)(void *, int);
static unsigned char (*write_preference)(void *, int);

static void managed_text(void *string, char *label, size_t size)
{
    if (!size) return;
    label[0] = 0;
    int (*length)(void *) = so_symbol(modules[1], "il2cpp_string_length");
    const uint16_t *(*chars)(void *) = so_symbol(modules[1], "il2cpp_string_chars");
    if (!string || !length || !chars) return;
    const uint16_t *input = chars(string);
    int count = length(string);
    size_t i = 0;
    for (; i + 1 < size && i < (size_t)count; ++i)
        label[i] = input[i] <= 127 ? (char)input[i] : '?';
    label[i] = 0;
}

// StartNewGame sets firstTime before opening the tutorial. The Android
// preferences backend loses that value during the empty-scene transition.
// Remember the successful write so Done can resume the same campaign.
static int first_time_written;

static int port_read_preference(void *key, int fallback)
{
    int value = read_preference(key, fallback);
    if (value != 0 || !first_time_written) return value;
    char label[24];
    managed_text(key, label, sizeof label);
    if (!strcmp(label, "firstTime")) return first_time_written;
    return value;
}

static unsigned char port_write_preference(void *key, int value)
{
    unsigned char accepted = write_preference(key, value);
    char label[24];
    managed_text(key, label, sizeof label);
    if (accepted && !strcmp(label, "firstTime")) first_time_written = value;
    return accepted;
}

#ifdef __SWITCH__
static int show_menu_hints;
#endif

static void *(*load_scene)(void *, int, const void *, unsigned char);

static void *trace_scene(void *name, int index, const void *parameters, unsigned char immediate)
{
    char label[96];
    managed_text(name, label, sizeof label);
    fprintf(stderr, "Unity request scene '%s' index=%d frame=%d\n", label, index, port_frame);
    fflush(stderr);
    void *operation = load_scene(name, index, parameters, immediate);
#ifdef __SWITCH__
    if (operation) {
        show_menu_hints = !strcmp(label, "MainMenu");
        gb_set_hint(show_menu_hints ? SAMURAI_CONTROLS_HINT : NULL);
    }
#endif
    fprintf(stderr, "Unity scene request %s\n", operation ? "accepted" : "rejected");
    fflush(stderr);
    return operation;
}

static void register_port_icall(const char *name, const void *fn)
{
    if (!strcmp(name, "UnityEngine.PlayerPrefs::GetInt")) {
        read_preference = fn;
        fn = port_read_preference;
    } else if (!strcmp(name, "UnityEngine.PlayerPrefs::TrySetInt")) {
        write_preference = fn;
        fn = port_write_preference;
    } else if (!strcmp(name, "UnityEngine.SceneManagement.SceneManagerAPIInternal::LoadSceneAsyncNameIndexInternal_Injected")) {
        load_scene = fn;
        fn = trace_scene;
    } else if (!strcmp(name, "UnityEngine.Input::GetKeyInt")) {
        original_held = fn;
        fn = port_key_held;
        pad_input_bindings |= 1;
    } else if (!strcmp(name, "UnityEngine.Input::GetKeyDownInt")) {
        original_down = fn;
        fn = port_key_down;
        pad_input_bindings |= 2;
    } else if (!strcmp(name, "UnityEngine.Input::GetKeyUpInt")) {
        original_up = fn;
        fn = port_key_up;
        pad_input_bindings |= 4;
    } else if (!strcmp(name, "UnityEngine.Input::GetAxis")) {
        original_axis = fn;
        fn = port_axis_smooth;
        pad_input_bindings |= 8;
    } else if (!strcmp(name, "UnityEngine.Input::GetAxisRaw")) {
        original_raw_axis = fn;
        fn = port_axis_raw;
        pad_input_bindings |= 16;
    }
    register_guest_icall(name, samurai_register_icall(name, fn));
}

void *game_intercept_registration(const char *name, void *address)
{
    if (address && !strcmp(name, "il2cpp_add_internal_call")) {
        register_guest_icall = address;
        return register_port_icall;
    }
    return address;
}

#ifdef PORT_QEMU
// Writes every Assembly-CSharp class with its fields and method RVAs, for disassembly.
static void dump_class(FILE *out, void *c, const so_module *il, int depth)
{
    const so_module *m = il;
    const char *(*cname)(void *) = so_symbol(m, "il2cpp_class_get_name");
    const char *(*cns)(void *) = so_symbol(m, "il2cpp_class_get_namespace");
    void *(*methods)(void *, void **) = so_symbol(m, "il2cpp_class_get_methods");
    void *(*fields)(void *, void **) = so_symbol(m, "il2cpp_class_get_fields");
    void *(*nested)(void *, void **) = so_symbol(m, "il2cpp_class_get_nested_types");
    const char *(*mname)(void *) = so_symbol(m, "il2cpp_method_get_name");
    int (*mparams)(void *) = so_symbol(m, "il2cpp_method_get_param_count");
    const char *(*fname)(void *) = so_symbol(m, "il2cpp_field_get_name");
    size_t (*foffset)(void *) = so_symbol(m, "il2cpp_field_get_offset");
    void *(*parent)(void *) = so_symbol(m, "il2cpp_class_get_parent");
    void *p = parent(c);
    fprintf(out, "%*sclass %s.%s : %s\n", depth * 2, "", cns(c), cname(c), p ? cname(p) : "-");
    void *it = NULL, *x;
    while ((x = fields(c, &it))) fprintf(out, "%*s  field %s @0x%x\n", depth * 2, "", fname(x), (unsigned)foffset(x));
    it = NULL;
    while ((x = methods(c, &it))) {
        uintptr_t ptr = *(uintptr_t *)x;
        fprintf(out, "%*s  method %s/%d rva=0x%x\n", depth * 2, "", mname(x), mparams(x),
                ptr ? (unsigned)(ptr - il->load) : 0);
    }
    it = NULL;
    while ((x = nested(c, &it))) dump_class(out, x, il, depth + 1);
}

static void dump_il2cpp(FILE *log)
{
    FILE *probe = fopen("host:/sd/dump_il2cpp", "r");
    if (!probe) return;
    fclose(probe);
    const so_module *il = modules[1];
    void *(*domain)(void) = so_symbol(il, "il2cpp_domain_get");
    void *(*open)(void *, const char *) = so_symbol(il, "il2cpp_domain_assembly_open");
    void *(*image)(void *) = so_symbol(il, "il2cpp_assembly_get_image");
    size_t (*count)(void *) = so_symbol(il, "il2cpp_image_get_class_count");
    void *(*get)(void *, size_t) = so_symbol(il, "il2cpp_image_get_class");
    FILE *out = fopen("host:/sd/il2cpp_dump.txt", "w");
    void *a = open(domain(), "Assembly-CSharp");
    if (!out || !a || !count || !get) return;
    void *img = image(a);
    size_t n = count(img);
    for (size_t i = 0; i < n; ++i) dump_class(out, get(img, i), il, 0);
    fclose(out);
    fprintf(log, "il2cpp dump: %u classes\n", (unsigned)n);
}

// With host:/sd/test_resume present: save the running campaign, then resume it the way the
// main menu's Resume button does.
static void test_resume(FILE *log)
{
    FILE *probe = fopen("host:/sd/test_resume", "r");
    if (!probe) return;
    fclose(probe);
    const so_module *il = modules[1];
    void *(*domain)(void) = so_symbol(il, "il2cpp_domain_get");
    void *(*open)(void *, const char *) = so_symbol(il, "il2cpp_domain_assembly_open");
    void *(*image)(void *) = so_symbol(il, "il2cpp_assembly_get_image");
    void *(*find)(void *, const char *, const char *) = so_symbol(il, "il2cpp_class_from_name");
    void *(*method)(void *, const char *, int) = so_symbol(il, "il2cpp_class_get_method_from_name");
    void *(*invoke)(void *, void *, void **, void **) = so_symbol(il, "il2cpp_runtime_invoke");
    void *a = open(domain(), "Assembly-CSharp");
    void *c = a ? find(image(a), "", "Game") : NULL;
    void *getter = c ? method(c, "get_Instance", 0) : NULL;
    void *exception = NULL;
    void *game = getter ? invoke(getter, NULL, NULL, &exception) : NULL;
    const char *steps[] = {"Save_Save", "ResumeSinglePlayer"};
    for (unsigned i = 0; game && i < 2; ++i) {
        void *m = method(c, steps[i], 0);
        exception = NULL;
        if (m) invoke(m, game, NULL, &exception);
        fprintf(log, "Test resume %s: found=%d exception=%d\n", steps[i], m != NULL, exception != NULL);
    }
}

static void test_start_new_game(FILE *log)
{
    const so_module *il = modules[1];
    void *(*domain)(void) = so_symbol(il, "il2cpp_domain_get");
    void *(*open)(void *, const char *) = so_symbol(il, "il2cpp_domain_assembly_open");
    void *(*image)(void *) = so_symbol(il, "il2cpp_assembly_get_image");
    void *(*find)(void *, const char *, const char *) = so_symbol(il, "il2cpp_class_from_name");
    void *(*method)(void *, const char *, int) = so_symbol(il, "il2cpp_class_get_method_from_name");
    void *(*invoke)(void *, void *, void **, void **) = so_symbol(il, "il2cpp_runtime_invoke");
    void *a = open(domain(), "Assembly-CSharp");
    void *c = a ? find(image(a), "", "Game") : NULL;
    void *getter = c ? method(c, "get_Instance", 0) : NULL;
    void *start = c ? method(c, "StartNewGame", 1) : NULL;
    void *exception = NULL;
    void *game = getter ? invoke(getter, NULL, NULL, &exception) : NULL;
    fprintf(log, "Test campaign instance=%d entry=%d\n", game != NULL, start != NULL);
    if (game && start && !exception) {
        int difficulty = 0;
        void *arguments[] = {&difficulty};
        invoke(start, game, arguments, &exception);
        fprintf(log, "Test campaign request exception=%d\n", exception != NULL);
    }
}
#endif

int game_run(FILE *log, int frames)
{
    jni_init();
    const unsigned jni_libraries[] = { 0, 2 };
    for (unsigned i = 0; i < sizeof jni_libraries / sizeof jni_libraries[0]; ++i) {
        unsigned library = jni_libraries[i];
        int (*initialize)(void *, void *) = so_symbol(modules[library], "JNI_OnLoad");
        if (!initialize) return -1;
        fprintf(log, "Calling JNI_OnLoad: %s\n", libraries[library]);
        fflush(log);
        int version = initialize(jni_vm(), NULL);
        fprintf(log, "JNI_OnLoad %s returned %#x\n", libraries[library], version);
        if (version < 0) return -1;
    }
    void *env = jni_env();
    void *player = jni_object("com/unity3d/player/UnityPlayer");
    void *activity = jni_object("android/app/Activity");
    void *surface = jni_object("android/view/Surface");
    void (*init)(void *, void *, void *) = jni_native("initJni");
    void (*display)(void *, void *, int, void *) = jni_native("nativeRecreateGfxState");
    void (*surface_changed)(void *, void *) = jni_native("nativeSendSurfaceChangedEvent");
    void (*focus)(void *, void *, unsigned char) = jni_native("nativeFocusChanged");
    void (*resume)(void *, void *) = jni_native("nativeResume");
    unsigned char (*render)(void *, void *) = jni_native("nativeRender");
    if (!init || !display || !surface_changed || !focus || !resume || !render) return -1;
    fprintf(log, "Starting Unity activity\n");
    fflush(log);
    init(env, player, activity);
    fprintf(log, "Unity activity initialized\n");
    fflush(log);
    display(env, player, 0, surface);
    fprintf(log, "Unity surface attached\n");
    fflush(log);
    surface_changed(env, player);
    focus(env, player, 1);
    resume(env, player);
    fflush(stderr);
    fprintf(log, "Unity resumed\n");
    fflush(log);
#ifdef __SWITCH__
    hidInitializeTouchScreen();
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    float touch_x = 0, touch_y = 0;
    int active_source = 0;
    float cursor_x = 640, cursor_y = 360;
    int cursor_visible = 0, narrow = 0;
    int cheat_menu = 0, cheat_selection = 0, special_combos = 0;
    const char *cheat_status = "";

#endif
    int frame = 0;
    for (; frames <= 0 || frame < frames; ++frame) {
#ifdef __SWITCH__
        if (!appletMainLoop()) break;
        padUpdate(&pad);
        HidAnalogStickState stick = padGetStickPos(&pad, 0);
        uint64_t held = padGetButtons(&pad);
        HidTouchScreenState touch = {0};
        int physical_touch = hidGetTouchScreenStates(&touch, 1) > 0 && touch.count > 0;
        uint64_t down = padGetButtonsDown(&pad);
        int menu_edge = (down & HidNpadButton_StickR) != 0;
        if (menu_edge) {
            cheat_menu = !cheat_menu;
            cheat_status = "";
        }
        if (cheat_menu && !menu_edge) {
            if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) cheat_selection = (cheat_selection + 4) % 5;
            if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) cheat_selection = (cheat_selection + 1) % 5;
            if (down & HidNpadButton_B) cheat_menu = 0;
            else if (down & HidNpadButton_A) {
                if (cheat_selection == 4) {
                    special_combos = !special_combos;
                    cheat_status = special_combos ? "SPECIAL COMBOS ENABLED" : "SPECIAL COMBOS DISABLED";
                } else {
                    cheat_status = samurai_cheat((enum samurai_cheat_action)cheat_selection) ?
                        "APPLIED" : "AVAILABLE DURING GAMEPLAY";
                }
            }
        }
        if (cheat_menu) {
            const char *const items[] = {"REFILL LIFE",
                samurai_infinite_hp() ? "INFINITE HP ON" : "INFINITE HP OFF",
                "ADD 1000 KARMA", "UNLOCK ALL COMBOS",
                special_combos ? "SPECIAL COMBOS ON" : "SPECIAL COMBOS OFF"};
            const char *const notes[] = {"ZL+Y INSTANT SPLIT", "ZL+X INSTANT BEHEAD"};
            gb_set_menu(1, "SAMURAI II CHEATS", items, 5, cheat_selection, cheat_status,
                        "A SELECT   B OR R3 CLOSE", notes, 2);
        } else {
            gb_set_menu(0, NULL, NULL, 0, 0, NULL, NULL, NULL, 0);
        }
        gb_set_hint(show_menu_hints ? SAMURAI_CONTROLS_HINT : NULL);
        samurai_cheat_tick();
        if (cheat_menu || menu_edge) {
            held = 0;
            down = 0;
            stick = (HidAnalogStickState){0};
            physical_touch = 0;
        }
        if (special_combos && (held & HidNpadButton_ZL)) {
            uint64_t combo = (down & HidNpadButton_ZL) ? held : down;
            if (combo & HidNpadButton_Y) samurai_cheat(SAMURAI_HALF);
            else if (combo & HidNpadButton_X) samurai_cheat(SAMURAI_BEHEAD);
            held &= ~(HidNpadButton_X | HidNpadButton_Y);
        }
        if (down & HidNpadButton_StickL) cursor_visible = !cursor_visible;
        // The pause menu and the shop are touch screens: show the pointer while either is
        // open, and let A click as well as ZR.  It hides again when the game resumes.
        int menu_open = frame > 120 && samurai_menu_open();
        int pointer = cursor_visible || menu_open;
        uint64_t click = menu_open ? (HidNpadButton_ZR | HidNpadButton_A) : HidNpadButton_ZR;
        if (down & HidNpadButton_Minus) gb_set_narrow_aspect(narrow = !narrow);
        // Active Wireless Controller profile: joystick buttons 0, 1, 2, 3, and 10.
        uint32_t buttons = 0;
        if (held & HidNpadButton_Y) buttons |= 1u << 0;
        if (held & HidNpadButton_X) buttons |= 1u << 1;
        if (held & HidNpadButton_B) buttons |= 1u << 2;
        if (held & HidNpadButton_L) buttons |= 1u << 3;
        if (held & HidNpadButton_Plus) buttons |= 1u << 10;
        pad_changed = buttons ^ pad_buttons;
        pad_buttons = buttons;
        pad_x = pointer || (stick.x > -4500 && stick.x < 4500) ? 0 : stick.x / 32768.0f;
        pad_y = pointer || (stick.y > -4500 && stick.y < 4500) ? 0 : stick.y / 32768.0f;
        if (pointer && !physical_touch &&
            (stick.x < -4500 || stick.x > 4500 || stick.y < -4500 || stick.y > 4500)) {
            cursor_x += stick.x / 2300.0f;
            cursor_y -= stick.y / 2300.0f;
            if (cursor_x < 0) cursor_x = 0;
            if (cursor_x > 1279) cursor_x = 1279;
            if (cursor_y < 0) cursor_y = 0;
            if (cursor_y > 719) cursor_y = 719;
        }
        gb_set_cursor(pointer && !cheat_menu, narrow ? 160 + (int)(cursor_x * 0.75f) : (int)cursor_x, (int)cursor_y);
        int source = physical_touch ? 1 : pointer && (held & click) ? 2 : 0;
        if (active_source && active_source != source)
            jni_touch_event(player, 1, touch_x, touch_y);
        if (source) {
            float x = physical_touch ? (float)touch.touches[0].x : cursor_x;
            if (physical_touch && narrow) {
                x = (x - 160) / 0.75f;
                if (x < 0) x = 0;
                if (x > 1279) x = 1279;
            }
            float y = physical_touch ? (float)touch.touches[0].y : cursor_y;
            if (active_source != source || x != touch_x || y != touch_y)
                jni_touch_event(player, active_source == source ? 2 : 0, x, y);
            touch_x = x;
            touch_y = y;
        }
        active_source = source;
#else
        if (frame == 60) dump_il2cpp(log);
        if (frame == 1100) test_resume(log);
        if (frame == 240) test_start_new_game(log);
        if (frame == 180) fprintf(log, "Cheat test karma at menu: %d\n", samurai_cheat(SAMURAI_KARMA));
        if (frame == 1040) {
            for (int action = SAMURAI_REFILL; action <= SAMURAI_BEHEAD; ++action) {
                if (action >= SAMURAI_HALF) samurai_test_spawn_enemy();
                fprintf(log, "Cheat test action %d: %d\n", action, samurai_cheat(action));
            }
        }
        samurai_cheat_tick();
        uint32_t buttons = frame >= 420 && frame < 1080 && (frame % 35 == 0) ? 1u : 0;
        // With host:/sd/test_menu present, Plus opens the pause menu at 950 and again at 1030,
        // and each change of the pointer's menu state is logged.
        static int menu_test = -1, last_menu = -1;
        if (menu_test < 0) {
            FILE *probe = fopen("host:/sd/test_menu", "r");
            menu_test = probe != NULL;
            if (probe) fclose(probe);
        }
        if (menu_test) {
            if ((frame >= 950 && frame < 953) || (frame >= 1030 && frame < 1033)) buttons = 1u << 10;
            int menu_now = frame > 120 ? samurai_menu_open() : 0;
            if (frame >= 900 && frame < 1099 && menu_now != last_menu)
                fprintf(log, "Test menu open at frame %d: %d\n", frame, menu_now);
            last_menu = menu_now;
        }
        pad_changed = buttons ^ pad_buttons;
        pad_buttons = buttons;
#endif
        port_frame = frame;
        if (!frame) {
            fprintf(log, "Entering first Unity frame\n");
            fflush(log);
        }
        if (!render(env, player)) break;
        if (!frame) fprintf(log, "Unity controller callbacks installed: 0x%x\n", pad_input_bindings);
        if (frame < 5 || frame % 120 == 0) {
            fflush(stderr);
            fprintf(log, "Unity frame %d\n", frame);
            fflush(log);
        }
    }
    fprintf(log, "Unity rendered %d frames\n", frame);
    fflush(log);
    return frames > 0 && frame < frames ? -1 : 0;
}
