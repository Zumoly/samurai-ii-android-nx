#include "port/renderer.h"
#include "port/android_input.h"
#include "port/bionic_thread.h"
#include "port/fake_jni.h"
#include "port/gles_backend.h"
#include "port/so_loader.h"
#include "port/vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006
#define MEDIA_STATE_END 2 // EasyMovieTexture MEDIAPLAYER_STATE
#define MOGA_ACTION_UP 1  // com.bda.controller.ControllerListener: ACTION_DOWN is 0
#define SEEN_BITS 65536
#define DISPLAY_DPI 237.0f // the Switch's 6.2-inch panel

enum { OBJ_CLASS, OBJ_STRING, OBJ_INSTANCE, OBJ_ARRAY };

struct jobj {
    int kind;
    const char *name; // class name, or string text
    int length;       // arrays
    void *data;
};

struct jmethod {
    const char *cls, *name, *sig;
    int is_static;
};

extern char jni_thunks[]; // src/jni/jni_thunks.S
static void *g_env_table[240];
static void *g_vm_table[8];
static void **g_env = g_env_table;
static void **g_vm = g_vm_table;

#define MAX_NATIVES 128
static struct {
    const char *name, *sig;
    void *fn;
} g_natives[MAX_NATIVES];
static int g_native_count;

const char *jni_package_code_path(void) { return VFS_GUEST_APK; }
const char *jni_obb_path(void) { return VFS_GUEST_OBB; }
const char *jni_data_dir(void) { return VFS_GUEST_DATA; }

void *jni_vm(void) { return &g_vm; }
void *jni_env(void) { return &g_env; }

void *jni_string(const char *text)
{
    struct jobj *o = calloc(1, sizeof *o);
    o->kind = OBJ_STRING;
    o->name = strdup(text);
    return o;
}

void *jni_object(const char *class_name)
{
    struct jobj *o = calloc(1, sizeof *o);
    o->kind = OBJ_INSTANCE;
    o->name = class_name;
    return o;
}

struct touch_event {
    int action;
    float x, y;
    int64_t time_ms, down_ms;
    int joystick, keycode;
};

static int inject_input(void *player, const char *class_name, struct touch_event *data)
{
    unsigned char (*inject)(void *, void *, void *) = jni_native("nativeInjectEvent");
    if (!inject) return 0;
    struct jobj object = {OBJ_INSTANCE, class_name, 0, data};
    return inject(jni_env(), player, &object);
}

int jni_touch_event(void *player, int action, float x, float y)
{
    static int64_t down_ms;
    int64_t time_ms = b_monotonic_ns() / 1000000;
    if (action == 0) down_ms = time_ms;
    struct touch_event touch = {.action=action, .x=x * input_screen_width() / PORT_HANDHELD_WIDTH,
                                .y=y * input_screen_height() / PORT_HANDHELD_HEIGHT, .time_ms=time_ms, .down_ms=down_ms};
    return inject_input(player, "android/view/MotionEvent", &touch);
}

int jni_gamepad_axis(void *player, float x, float y)
{
    struct touch_event event = {.action=2, .x=x, .y=y, .time_ms=b_monotonic_ns()/1000000, .joystick=1};
    return inject_input(player, "android/view/MotionEvent", &event);
}

int jni_gamepad_key(void *player, int keycode, int pressed)
{
    // Unity retains KeyEvents with NewGlobalRef. Each key state is immutable.
    static struct touch_event keys[2][120];
    static struct jobj objects[2][120];
    if (keycode < 0 || keycode >= 120) return 0;
    unsigned state = pressed != 0;
    struct touch_event *event = &keys[state][keycode];
    struct jobj *object = &objects[state][keycode];
    if (!object->data) {
        event->action = !state;
        event->keycode = keycode;
        *object = (struct jobj){OBJ_INSTANCE, "android/view/KeyEvent", 0, event};
    }
    unsigned char (*inject)(void *, void *, void *) = jni_native("nativeInjectEvent");
    return inject ? inject(jni_env(), player, object) : 0;
}

static const char boot_config[] =
    "wait-for-native-debugger=0\n"
    "vr-enabled=0\n"
    "hdr-display-enabled=0\n"
    "androidStartInFullscreen=1\n"
    "androidRenderOutsideSafeArea=1\n"
    "buildDate=638169961828819240\n"
    "job-worker-count=2\n"
    "gfx-disable-mt-rendering=1\n"
    "androidUseSwappy=0\n";

static int g_resize_requested;

int jni_take_resize_request(void)
{
    int r = g_resize_requested;
    g_resize_requested = 0;
    return r;
}

// java.nio.ByteBuffer.allocateDirect: native code reads its address back through slot 230.
void *jni_direct_buffer(void *data, size_t size)
{
    struct jobj *o = jni_object("java/nio/ByteBuffer");
    o->data = data;
    o->length = (int)size;
    return o;
}

void *jni_native(const char *name)
{
    for (int i = 0; i < g_native_count; i++)
        if (strcmp(g_natives[i].name, name) == 0)
            return g_natives[i].fn;
    return NULL;
}

void jni_missing(unsigned slot)
{
    fprintf(stderr, "jni: unimplemented JNIEnv slot %u, called from %p\n", slot, __builtin_return_address(0));
    fflush(stderr);
    abort();
}

static struct jobj *make_obj(int kind, const char *name)
{
    struct jobj *o = calloc(1, sizeof *o);
    o->kind = kind;
    o->name = name;
    return o;
}

// Objects the fake Java layer hands out are never freed (DeleteLocalRef is a no-op), and Unity
// polls the controller through it every frame: getDevice, getName, getMotionRange, GetMethodID,
// GetObjectClass...  Each call made new objects and strdup'd names, ~360 a second; after 14 minutes
// the heap was full and returning to the main menu ran out (run 17).  Classes, strings, stateless
// instances and method ids are now made once per distinct value and shared.  Java strings are
// immutable and these instances keep no state, so sharing them changes nothing the game can see.
#define SHARED_SLOTS 4096
static struct shared {
    uint32_t hash;
    int kind;
    int length;
    const void *data;
    void *value; // struct jobj or struct jmethod
} g_shared[SHARED_SLOTS];
static uint32_t g_shared_lock;

static void shared_lock(void)
{
    while (__atomic_exchange_n(&g_shared_lock, 1, __ATOMIC_ACQUIRE))
        ;
}

static void shared_unlock(void) { __atomic_store_n(&g_shared_lock, 0, __ATOMIC_RELEASE); }

static uint32_t hash_str(uint32_t h, const char *s)
{
    for (; s && *s; s++)
        h = (h ^ (uint8_t)*s) * 16777619u;
    return (h ^ 0xFF) * 16777619u; // separates consecutive strings
}

static int same_str(const char *a, const char *b) { return a == b || (a && b && strcmp(a, b) == 0); }

// kind -1 marks a method id: name/sig/cls in the jmethod.
static struct jobj *shared_obj(int kind, const char *name, int length, const void *data)
{
    uint32_t h = hash_str(2166136261u + (uint32_t)kind * 31u + (uint32_t)length, name) ^ (uint32_t)(uintptr_t)data;
    shared_lock();
    unsigned i = h % SHARED_SLOTS;
    for (int n = 0; n < SHARED_SLOTS; n++, i = (i + 1) % SHARED_SLOTS) {
        struct shared *s = &g_shared[i];
        if (!s->value) {
            struct jobj *o = make_obj(kind, strdup(name ? name : ""));
            o->length = length;
            o->data = (void *)data;
            s->hash = h;
            s->kind = kind;
            s->length = length;
            s->data = data;
            s->value = o;
            shared_unlock();
            return o;
        }
        struct jobj *o = s->value;
        if (s->hash == h && s->kind == kind && s->length == length && s->data == data && same_str(o->name, name)) {
            shared_unlock();
            return o;
        }
    }
    shared_unlock();
    struct jobj *o = make_obj(kind, strdup(name ? name : "")); // table full: as before
    o->length = length;
    o->data = (void *)data;
    return o;
}

// ---- JNIEnv -----------------------------------------------------------------

static int j_GetVersion(void *e) { (void)e; return JNI_VERSION_1_6; }

static void *j_FindClass(void *e, const char *name)
{
    (void)e;
    fprintf(stderr, "jni: FindClass %s\n", name);
    return shared_obj(OBJ_CLASS, name, 0, NULL);
}

static void *j_null(void *e) { (void)e; return NULL; }
static void j_void(void *e) { (void)e; }
static int j_zero(void *e) { (void)e; return 0; }
static void *j_self(void *e, void *o) { (void)e; return o; }
static void j_drop(void *e, void *o) { (void)e; (void)o; }

static int j_IsSameObject(void *e, void *a, void *b) { (void)e; return a == b; }

static void *j_GetObjectClass(void *e, struct jobj *o)
{
    (void)e;
    return shared_obj(OBJ_CLASS, o && o->name ? o->name : "java/lang/Object", 0, NULL);
}

static void *make_method(struct jobj *cls, const char *name, const char *sig, int is_static)
{
    if (!name || !sig) return NULL;
    const char *cname = cls && cls->name ? cls->name : "?";
    uint32_t h = hash_str(hash_str(hash_str(0x9E3779B9u + (uint32_t)is_static, cname), name), sig);
    shared_lock();
    unsigned i = h % SHARED_SLOTS;
    for (int n = 0; n < SHARED_SLOTS; n++, i = (i + 1) % SHARED_SLOTS) {
        struct shared *s = &g_shared[i];
        if (s->value && s->kind == -1 && s->hash == h) {
            struct jmethod *m = s->value;
            if (m->is_static == is_static && same_str(m->cls, cname) && same_str(m->name, name) &&
                same_str(m->sig, sig)) {
                shared_unlock();
                return m;
            }
            continue;
        }
        if (!s->value) {
            struct jmethod *m = calloc(1, sizeof *m);
            m->cls = strdup(cname);
            m->name = strdup(name);
            m->sig = strdup(sig);
            m->is_static = is_static;
            s->hash = h;
            s->kind = -1;
            s->value = m;
            shared_unlock();
            return m;
        }
    }
    shared_unlock();
    struct jmethod *m = calloc(1, sizeof *m);
    m->cls = cname;
    m->name = strdup(name);
    m->sig = strdup(sig);
    m->is_static = is_static;
    return m;
}

// True the first time a method is seen.  A hash collision only loses one log line.
static int first_sighting(const struct jmethod *m)
{
    static uint32_t seen[SEEN_BITS / 32];
    uint32_t hash = 2166136261u;
    const char *const parts[3] = {m->cls, m->name, m->sig};
    for (int i = 0; i < 3; i++)
        for (const char *c = parts[i]; *c; c++)
            hash = (hash ^ (uint8_t)*c) * 16777619u;
    uint32_t bit = hash % SEEN_BITS, mask = 1u << (bit % 32);
    return !(__atomic_fetch_or(&seen[bit / 32], mask, __ATOMIC_RELAXED) & mask);
}

static void *j_GetMethodID(void *e, struct jobj *c, const char *n, const char *s)
{
    (void)e;
    return make_method(c, n, s, 0);
}

static void *j_GetStaticMethodID(void *e, struct jobj *c, const char *n, const char *s)
{
    (void)e;
    return make_method(c, n, s, 1);
}

// Answers the Java layer would have given.  Everything else falls to the signature.
static const struct {
    const char *method;
    const char *value;
} g_strings[] = {
    {"getPackageName", VFS_PACKAGE},
    {"getPackageCodePath", VFS_GUEST_APK},
    {"sourceDir", VFS_GUEST_APK},
    {"publicSourceDir", VFS_GUEST_APK},
    {"dataDir", VFS_GUEST_DATA},
    {"nativeLibraryDir", VFS_GUEST_DATA "/lib"},
    {"MEDIA_MOUNTED", "mounted"},
    {"versionName", "1.5.0"},
    {"getAbsolutePath", VFS_GUEST_DATA "/files"},
    {"getPath", VFS_GUEST_DATA "/files"},
    {"getCanonicalPath", VFS_GUEST_DATA "/files"},
    {"getLanguage", "en"},
    {"getCountry", "US"},
    {"getDisplayLanguage", "English"},
    {"getExternalStorageState", "mounted"},
    {"getProperty", ""},
    {"getExternalAppStorageDirectory", VFS_GUEST_EXT "/files"},
    {"getAppTempStorageDirectory", VFS_GUEST_DATA "/cache"},
    {"getLanguageSetting", "en"},
    {"getAndroidVersion", "4.0.3"},
    {"getDeviceName", "Nintendo Switch"},
    {"getDeviceCellularCarrierName", ""},
    {"getWifiIPAddress", "0.0.0.0"},
    {"getWifiMacAddress", "02:00:00:00:00:00"},
    {"getInstallerPackageName", ""},
    {"getCookieValue", ""},
};

// Declared return types say only "Object" when C# calls through reflection, so results
// that later calls depend on are typed by member name.
static const struct {
    const char *member;
    const char *cls;
} g_returns[] = {
    {"currentActivity", "android/app/Activity"},
    {"getPackageManager", "android/content/pm/PackageManager"},
    {"getPackageInfo", "android/content/pm/PackageInfo"},
    {"getApplicationContext", "android/content/Context"},
    {"getIntent", "android/content/Intent"},
};

static const struct {
    const char *member;
    const char *path;
} g_files[] = {
    {"getExternalStorageDirectory", "/mnt/sdcard"},
    {"getFilesDir", VFS_GUEST_DATA "/files"},
    {"getCacheDir", VFS_GUEST_DATA "/cache"},
    {"getExternalFilesDir", VFS_GUEST_EXT "/files"},
    {"getExternalCacheDir", VFS_GUEST_EXT "/cache"},
    {"getObbDir", "/mnt/sdcard/Android/obb/" VFS_PACKAGE},
};

static uint64_t ref(void *o)
{
    return (uint32_t)(uintptr_t)o;
}

// The controller Unity is shown.  The axes are chosen for Unity's numbering: with no AXIS_RX on
// the device, X Y Z RZ HAT_X HAT_Y become 0 to 5, and the game reads 4 and 5 as its triggers.
// src/jni/android_input.c puts them there.  D-pad presses arrive as keys.
#define PAD_NAME "Sony Interactive Entertainment Wireless Controller"
#define SOURCE_JOYSTICK 0x01000010
#define PAD_SOURCES 0x01000411
static const int g_pad_axes[] = {0, 1, 11, 14, 15, 16};
#define PAD_AXIS_COUNT ((int)(sizeof g_pad_axes / sizeof *g_pad_axes))

static uint32_t float_bits(float f)
{
    uint32_t v;
    memcpy(&v, &f, sizeof v);
    return v;
}

static void *motion_range(int axis)
{
    return shared_obj(OBJ_INSTANCE, "android/view/InputDevice$MotionRange", axis, NULL);
}

// Returns 1 when the call belonged to the input classes.
static int answer_input(const struct jmethod *m, struct jobj *self, const uint64_t *args, uint64_t *out)
{
    const char *n = m->name;
    if (strcmp(m->cls, "android/view/InputDevice") == 0) {
        if (strcmp(n, "getDeviceIds") == 0) {
            static struct jobj *ids;
            if (!ids) {
                ids = calloc(1, sizeof *ids);
                ids->kind = OBJ_ARRAY;
                ids->length = 1;
                ids->data = calloc(1, sizeof(int));
                *(int *)ids->data = INPUT_DEVICE_ID;
            }
            *out = ref(ids);
        } else if (strcmp(n, "getDevice") == 0) {
            *out = args && (int)args[0] == INPUT_DEVICE_ID
                       ? ref(shared_obj(OBJ_INSTANCE, "android/view/InputDevice", 0, NULL))
                       : 0;
        } else if (strcmp(n, "getName") == 0) {
            *out = ref(shared_obj(OBJ_STRING, PAD_NAME, 0, NULL));
        } else if (strcmp(n, "getDescriptor") == 0) {
            *out = ref(shared_obj(OBJ_STRING, "switch-pad-1", 0, NULL));
        } else if (strcmp(n, "getSources") == 0) {
            *out = PAD_SOURCES;
        } else if (strcmp(n, "getId") == 0) {
            *out = INPUT_DEVICE_ID;
        } else if (strcmp(n, "getMotionRange") == 0) {
            *out = 0;
            for (int i = 0; args && i < PAD_AXIS_COUNT; i++)
                if (g_pad_axes[i] == (int)args[0])
                    *out = ref(motion_range(g_pad_axes[i]));
        } else if (strcmp(n, "getMotionRanges") == 0) {
            *out = ref(shared_obj(OBJ_INSTANCE, "java/util/List", 0, NULL));
        } else {
            return 0;
        }
        return 1;
    }
    if (strcmp(m->cls, "android/view/InputDevice$MotionRange") == 0) {
        if (strcmp(n, "getAxis") == 0)
            *out = self ? (uint32_t)self->length : 0;
        else if (strcmp(n, "getSource") == 0)
            *out = SOURCE_JOYSTICK;
        else if (strcmp(n, "getMin") == 0)
            *out = float_bits(-1.0f);
        else if (strcmp(n, "getMax") == 0)
            *out = float_bits(1.0f);
        else if (strcmp(n, "getRange") == 0)
            *out = float_bits(2.0f);
        else if (strcmp(n, "getFlat") == 0 || strcmp(n, "getFuzz") == 0)
            *out = float_bits(0.0f);
        else
            return 0;
        return 1;
    }
    if (strcmp(n, "iterator") == 0 && strcmp(m->cls, "java/util/List") == 0) {
        // One iterator, restarted by each iterator() call: Unity walks the list in one go.
        struct jobj *it = shared_obj(OBJ_INSTANCE, "java/util/Iterator", 0, NULL);
        it->length = 0;
        *out = ref(it);
        return 1;
    }
    if (strcmp(n, "iterator") == 0 && strcmp(m->cls, "java/util/Set") == 0) {
        // SharedPreferences.getAll().entrySet(): Unity looks for keys from an older
        // PlayerPrefs layout.  There are none, so the walk ends at once.
        struct jobj *it = shared_obj(OBJ_INSTANCE, "java/util/Iterator", 1, NULL);
        it->length = PAD_AXIS_COUNT;
        *out = ref(it);
        return 1;
    }
    if (strcmp(m->cls, "java/util/Iterator") == 0 && self) {
        if (strcmp(n, "hasNext") == 0) {
            *out = self->length < PAD_AXIS_COUNT;
            return 1;
        }
        if (strcmp(n, "next") == 0) {
            *out = self->length < PAD_AXIS_COUNT ? ref(motion_range(g_pad_axes[self->length++])) : 0;
            return 1;
        }
    }
    return 0;
}

// Unity uses SharedPreferences for startup settings and PlayerPrefs, and the game keeps its
// campaign save (current level, karma, upgrades) in PlayerPrefs.  Writes are visible at once,
// and apply/commit writes the whole table to the SD card so a save survives a relaunch.
// Samurai II stores well over 256 keys (one set per game type), so the table grows on demand:
// a capped table silently dropped the later writes, among them the level Resume loads.
enum { PREF_INT = 'i', PREF_LONG = 'l', PREF_FLOAT = 'f', PREF_STRING = 's' };
struct preference {
    const char *space;
    const char *key;
    uint64_t value;
    int type;
};
static struct preference *preferences;
static unsigned preference_count, preference_capacity;
static int preferences_loaded, preferences_dirty;

static const char *preferences_path(void)
{
    static char path[VFS_PATH_MAX];
    if (!path[0] && vfs_resolve(VFS_GUEST_DATA "/shared_prefs.txt", path, sizeof path, 0))
        path[0] = 0;
    return path;
}

static int preference_type(const char *put)
{
    if (!strcmp(put, "putString")) return PREF_STRING;
    if (!strcmp(put, "putFloat")) return PREF_FLOAT;
    if (!strcmp(put, "putLong")) return PREF_LONG;
    return PREF_INT; // putInt, putBoolean
}

static struct preference *preference_slot(const char *space, const char *key, int create)
{
    for (unsigned i = 0; i < preference_count; ++i)
        if (!strcmp(preferences[i].space, space) && !strcmp(preferences[i].key, key))
            return &preferences[i];
    if (!create) return NULL;
    if (preference_count == preference_capacity) {
        unsigned capacity = preference_capacity ? preference_capacity * 2 : 512;
        struct preference *grown = realloc(preferences, capacity * sizeof *grown);
        if (!grown) return NULL;
        preferences = grown;
        preference_capacity = capacity;
    }
    struct preference *p = &preferences[preference_count++];
    p->space = shared_obj(OBJ_STRING, space, 0, NULL)->name;
    p->key = shared_obj(OBJ_STRING, key, 0, NULL)->name;
    p->value = 0;
    p->type = PREF_INT;
    return p;
}

// One line a value: type, space, key, value, tab separated; \\ \t \n are escaped.
static void write_escaped(FILE *f, const char *text)
{
    for (; *text; ++text) {
        if (*text == '\\') fputs("\\\\", f);
        else if (*text == '\t') fputs("\\t", f);
        else if (*text == '\n') fputs("\\n", f);
        else if (*text == '\r') fputs("\\r", f);
        else fputc(*text, f);
    }
}

static void save_preferences(void)
{
    const char *path = preferences_path();
    if (!preferences_dirty || !path[0]) return;
    char temporary[VFS_PATH_MAX + 8];
    snprintf(temporary, sizeof temporary, "%s.new", path);
    FILE *f = fopen(temporary, "w");
    if (!f) {
        fprintf(stderr, "prefs: cannot write %s\n", temporary);
        return;
    }
    for (unsigned i = 0; i < preference_count; ++i) {
        const struct preference *p = &preferences[i];
        fprintf(f, "%c\t", p->type);
        write_escaped(f, p->space);
        fputc('\t', f);
        write_escaped(f, p->key);
        fputc('\t', f);
        if (p->type == PREF_STRING) {
            const struct jobj *text = (const struct jobj *)(uintptr_t)(uint32_t)p->value;
            if (text && text->kind == OBJ_STRING) write_escaped(f, text->name);
            else fputs("\\0", f); // null string
        } else {
            fprintf(f, "%llu", (unsigned long long)p->value);
        }
        fputc('\n', f);
    }
    int failed = ferror(f);
    if (fclose(f) || failed) {
        remove(temporary);
        return;
    }
    remove(path);
    if (rename(temporary, path)) {
        fprintf(stderr, "prefs: cannot replace %s\n", path);
        return;
    }
    preferences_dirty = 0;
    fprintf(stderr, "prefs: saved %u values\n", preference_count);
}

// Splits at the next tab or the end and unescapes in place.  Returns the field, or NULL
// for a null string.
static char *next_field(char **cursor)
{
    char *start = *cursor, *in = start, *out = start;
    int null = 0;
    while (*in && *in != '\t' && *in != '\n') {
        if (*in == '\\' && in[1]) {
            ++in;
            *out++ = *in == 't' ? '\t' : *in == 'n' ? '\n' : *in == 'r' ? '\r' : *in;
            if (*in == '0') null = 1;
            ++in;
        } else {
            *out++ = *in++;
        }
    }
    *cursor = *in == '\t' ? in + 1 : in;
    *out = 0;
    return null && out == start + 1 ? NULL : start;
}

static void load_preferences(void)
{
    if (preferences_loaded) return;
    preferences_loaded = 1;
    const char *path = preferences_path();
    FILE *f = path[0] ? fopen(path, "r") : NULL;
    if (!f) return;
    static char line[16384];
    unsigned loaded = 0;
    while (fgets(line, sizeof line, f)) {
        char *cursor = line + 2;
        int type = line[0];
        if (line[1] != '\t') continue;
        char *space = next_field(&cursor), *key = next_field(&cursor), *value = next_field(&cursor);
        if (!space || !key) continue;
        struct preference *p = preference_slot(space, key, 1);
        if (!p) break;
        p->type = type;
        if (type == PREF_STRING) p->value = value ? ref(shared_obj(OBJ_STRING, value, 0, NULL)) : 0;
        else p->value = value ? strtoull(value, NULL, 10) : 0;
        ++loaded;
    }
    fclose(f);
    fprintf(stderr, "prefs: loaded %u values from %s\n", loaded, path);
}

static int answer_preferences(const struct jmethod *m, struct jobj *self,
                              const uint64_t *args, uint64_t *out)
{
    const char *name = m->name;
    const char *cls = m->cls;
    if (!strcmp(name, "getSharedPreferences") && args) {
        const struct jobj *space = (const struct jobj *)(uintptr_t)args[0];
        const struct jobj *label = shared_obj(OBJ_STRING,
            space && space->kind == OBJ_STRING ? space->name : "", 0, NULL);
        load_preferences();
        *out = ref(shared_obj(OBJ_INSTANCE, "android/content/SharedPreferences", 0, label->name));
        return 1;
    }
    if (!self || !self->data || strncmp(cls, "android/content/SharedPreferences", 33))
        return 0;
    const char *space = self->data;
    load_preferences();
    if (!strcmp(name, "edit")) {
        *out = ref(shared_obj(OBJ_INSTANCE, "android/content/SharedPreferences$Editor", 0, space));
        return 1;
    }
    if (!strcmp(name, "apply") || !strcmp(name, "commit")) {
        save_preferences();
        *out = 1;
        return 1;
    }
    if (!strcmp(name, "clear")) {
        unsigned kept = 0;
        for (unsigned i = 0; i < preference_count; ++i)
            if (strcmp(preferences[i].space, space)) preferences[kept++] = preferences[i];
        preferences_dirty |= kept != preference_count;
        preference_count = kept;
        *out = ref(self);
        return 1;
    }
    if (!args) return 0;
    const struct jobj *key = (const struct jobj *)(uintptr_t)args[0];
    if (!key || key->kind != OBJ_STRING) return 0;
    if (!strncmp(name, "put", 3)) {
        struct preference *p = preference_slot(space, key->name, 1);
        if (p) {
            int type = preference_type(name);
            uint64_t value = type == PREF_LONG ? args[1] : (uint32_t)args[1];
            preferences_dirty |= p->type != type || p->value != value;
            p->type = type;
            p->value = value;
        } else {
            fprintf(stderr, "prefs: no room for %s\n", key->name);
        }
        *out = ref(self);
        return 1;
    }
    struct preference *p = preference_slot(space, key->name, 0);
    if (!strcmp(name, "contains")) {
        *out = p != NULL;
        return 1;
    }
    if (!strcmp(name, "remove")) {
        if (p) {
            *p = preferences[--preference_count];
            preferences_dirty = 1;
        }
        *out = ref(self);
        return 1;
    }
    if (!strncmp(name, "get", 3) && strcmp(name, "getAll")) {
        *out = p ? p->value : args[1];
        return 1;
    }
    return 0;
}

// android.net.Uri.encode: UTF-8 bytes, letters, digits and _-!.~'()* kept, the rest %XX.
static char *uri_encode(const char *text)
{
    static const char hex[] = "0123456789ABCDEF";
    char *out = malloc(strlen(text) * 3 + 1), *o = out;
    if (!out) return NULL;
    for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
            strchr("_-!.~'()*", *c)) {
            *o++ = (char)*c;
        } else {
            *o++ = '%';
            *o++ = hex[*c >> 4];
            *o++ = hex[*c & 15];
        }
    }
    *o = 0;
    return out;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// android.net.Uri.decode: %XX sequences become bytes; '+' stays as it is.
static char *uri_decode(const char *text)
{
    char *out = malloc(strlen(text) + 1), *o = out;
    if (!out) return NULL;
    for (const char *c = text; *c; ++c) {
        int high, low;
        if (*c == '%' && (high = hex_digit(c[1])) >= 0 && (low = hex_digit(c[2])) >= 0) {
            *o++ = (char)(high * 16 + low);
            c += 2;
        } else {
            *o++ = *c;
        }
    }
    *o = 0;
    return out;
}

// Every Java call and field read passes through here, so the log lists what Unity needs.
// args is a jvalue array when the caller used one, otherwise NULL.
static uint64_t answer(const char *kind, const struct jmethod *m, struct jobj *self, const uint64_t *args)
{
    if (args && !strcmp(m->cls, "android/view/MotionEvent") && !strcmp(m->name, "obtain") &&
        !strcmp(m->sig, "(Landroid/view/MotionEvent;)Landroid/view/MotionEvent;")) {
        const struct jobj *event = (const struct jobj *)(uintptr_t)args[0];
        if (!event || !event->data) return 0;
        struct jobj *copy = jni_object("android/view/MotionEvent");
        struct touch_event *data = malloc(sizeof *data);
        if (!copy || !data) {
            free(copy);
            free(data);
            return 0;
        }
        *data = *(const struct touch_event *)event->data;
        copy->data = data;
        return ref(copy);
    }
    if (self && self->data && !strcmp(self->name, "android/view/MotionEvent")) {
        const struct touch_event *touch = self->data;
        const char *name = m->name;
        if (!strcmp(name, "recycle")) {
            free(self->data);
            free(self);
            return 0;
        }
        if (!strcmp(name, "getAction") || !strcmp(name, "getActionMasked")) return touch->action;
        if (!strcmp(name, "getSource")) return touch->joystick ? SOURCE_JOYSTICK : 0x1002;
        if (!strcmp(name, "getDeviceId")) return INPUT_DEVICE_ID + !touch->joystick;
        if (!strcmp(name, "getPointerCount") || !strcmp(name, "getToolType")) return 1;
        if (!strcmp(name, "getEventTime")) return touch->time_ms;
        if (!strcmp(name, "getDownTime")) return touch->down_ms;
        if (!strcmp(name, "getX") || !strcmp(name, "getRawX")) return float_bits(touch->x);
        if (!strcmp(name, "getY") || !strcmp(name, "getRawY")) return float_bits(touch->y);
        if (!strcmp(name, "getPressure")) return float_bits(touch->action == 1 ? 0.0f : 1.0f);
        if (!strcmp(name, "getAxisValue") && args && args[0] < 2)
            return float_bits(args[0] == 0 ? touch->x : touch->y);
        return 0;
    }

    if (self && self->data && !strcmp(self->name, "android/view/KeyEvent")) {
        const struct touch_event *event = self->data;
        if (!strcmp(m->name, "getSource")) return 0x401;
        if (!strcmp(m->name, "getDeviceId")) return INPUT_DEVICE_ID;
        if (!strcmp(m->name, "getAction")) return event->action;
        if (!strcmp(m->name, "getKeyCode")) return event->keycode;
        return 0;
    }
    // Video playback is skipped for now: reporting END moves the game past each clip.
    if (strcmp(m->name, "GetStatus") == 0 && strstr(m->cls, "EasyMovieTexture"))
        return MEDIA_STATE_END;

    // The MOGA SDK answers ACTION_DOWN, which is 0, for a held button.  The default answer of 0
    // would mean every button of a MOGA pad is held, and the game believes that over Unity.
    if (strcmp(m->name, "getKeyCode") == 0)
        return MOGA_ACTION_UP;

    // TBFUtils.IsHighMemoryAndroidDevice wants more than 1700 MB; with 0 the game first classes the
    // console as AndroidLow and makes start-up choices for a low-end phone.  MB, as Java's reader gives.
    if (strcmp(m->name, "readTotalRam") == 0)
        return 3584;

    // Once each: many of these are polled every frame, and writing to the SD card stalls the game.
    if (first_sighting(m))
        fprintf(stderr, "jni: %s %s.%s %s\n", kind, m->cls, m->name, m->sig);
    uint64_t preference_result;
    if (answer_preferences(m, self, args, &preference_result)) return preference_result;
    const char *ret = strrchr(m->sig, ')');
    ret = ret ? ret + 1 : m->sig;

    if (self && self->kind == OBJ_STRING) {
        if (!strcmp(m->name, "length")) return strlen(self->name);
        if (!strcmp(m->name, "isEmpty")) return !self->name[0];
        if (!strcmp(m->name, "equals") && args) {
            struct jobj *other = (struct jobj *)(uintptr_t)args[0];
            return other && other->kind == OBJ_STRING && !strcmp(self->name, other->name);
        }
    }
    if (!strcmp(m->cls, "android/os/Bundle") && !strcmp(m->name, "getString")) return 0;

    if (!strcmp(m->cls, "com/unity3d/player/PlayAssetDeliveryUnityWrapper") &&
        !strcmp(m->name, "playCoreApiMissing"))
        return 1; // the supplied APK contains the assets, and Horizon has no Play Core
    if (!strcmp(m->cls, "com/unity3d/player/UnityPlayer") &&
        !strcmp(m->name, "getNetworkProxySettings"))
        return ref(shared_obj(OBJ_STRING, "", 0, NULL));
    if (args && !strcmp(m->cls, "android/content/res/AssetManager") &&
        !strcmp(m->name, "open")) {
        const struct jobj *asset = (const struct jobj *)(uintptr_t)args[0];
        if (asset && asset->kind == OBJ_STRING) {
            fprintf(stderr, "Unity Java asset open: %s\n", asset->name);
            if (!strcmp(asset->name, "bin/Data/boot.config"))
                return ref(shared_obj(OBJ_INSTANCE, "java/io/InputStream", 0, boot_config));
        }
    }
    if (self && self->data == boot_config && !strcmp(m->cls, "java/util/Scanner")) {
        if (!strcmp(m->name, "useDelimiter")) return ref(self);
        if (!strcmp(m->name, "next")) {
            fprintf(stderr, "Unity boot configuration supplied\n");
            return ref(shared_obj(OBJ_STRING, boot_config, 0, NULL));
        }
    }

    if (args && !strcmp(m->cls, "android/media/AudioManager") && !strcmp(m->name, "getProperty")) {
        const struct jobj *key = (const struct jobj *)(uintptr_t)args[0];
        if (!key || key->kind != OBJ_STRING) return 0;
        if (!strcmp(key->name, "android.media.property.OUTPUT_SAMPLE_RATE"))
            return ref(shared_obj(OBJ_STRING, "48000", 0, NULL));
        if (!strcmp(key->name, "android.media.property.OUTPUT_FRAMES_PER_BUFFER"))
            return ref(shared_obj(OBJ_STRING, "1024", 0, NULL));
        return 0;
    }
    if (!strcmp(m->cls, "android/media/AudioManager")) {
        if (!strcmp(m->name, "STREAM_MUSIC")) return 3;
        if (!strcmp(m->name, "getStreamVolume")) return 12;
        if (!strcmp(m->name, "getStreamMaxVolume")) return 15;
    }
    if (!strcmp(m->cls, "android/media/AudioManager") && !strcmp(kind, "field")) {
        if (!strcmp(m->name, "PROPERTY_OUTPUT_SAMPLE_RATE"))
            return ref(shared_obj(OBJ_STRING, "android.media.property.OUTPUT_SAMPLE_RATE", 0, NULL));
        if (!strcmp(m->name, "PROPERTY_OUTPUT_FRAMES_PER_BUFFER"))
            return ref(shared_obj(OBJ_STRING, "android.media.property.OUTPUT_FRAMES_PER_BUFFER", 0, NULL));
    }
    if (args && !strcmp(m->cls, "java/lang/Integer") && !strcmp(m->name, "parseInt")) {
        const struct jobj *string = (const struct jobj *)(uintptr_t)args[0];
        return string && string->kind == OBJ_STRING ? (uint32_t)strtol(string->name, NULL, 10) : 0;
    }

    if (args && !strcmp(m->name, "findLibrary")) {
        struct jobj *library = (struct jobj *)(uintptr_t)args[0];
        if (!library || library->kind != OBJ_STRING) return 0;
        if (!strcmp(library->name, "il2cpp")) return ref(jni_string(VFS_GUEST_DATA "/lib/libil2cpp.so"));
        if (!strcmp(library->name, "unity")) return ref(jni_string(VFS_GUEST_DATA "/lib/libunity.so"));
        if (!strcmp(library->name, "main")) return ref(jni_string(VFS_GUEST_DATA "/lib/libmain.so"));
        fprintf(stderr, "Java library lookup unavailable: %s\n", library->name);
        return 0;
    }
    if (args && !strcmp(m->cls, "android/app/AlertDialog$Builder") && !strcmp(m->name, "setMessage")) {
        struct jobj *message = (struct jobj *)(uintptr_t)args[0];
        if (message && message->kind == OBJ_STRING) fprintf(stderr, "Unity alert: %s\n", message->name);
    }

    uint64_t input_result;
    if (answer_input(m, self, args, &input_result))
        return input_result;

    // Java answers this later, from its own thread, with nativeResize.  Unity ignores a size
    // given any earlier, and its screen stays at a default of 128x128.
    if (strcmp(m->name, "triggerResizeCall") == 0) {
        g_resize_requested = 1;
        return 0;
    }

    // Android resizes the surface and scales it up, and Unity has already adopted the size.
    if (strcmp(m->name, "setScreenSize") == 0 && args) {
        fprintf(stderr, "jni: game screen size %dx%d\n", (int)args[0], (int)args[1]);
        // -1 means "keep the current size".
        if ((int)args[0] > 0 && (int)args[1] > 0) {
            gb_set_screen_size((int)args[0], (int)args[1]);
            input_set_screen_size((int)args[0], (int)args[1]);
        }
        return 0;
    }

    // Android runs a library's JNI_OnLoad here, which is where it keeps the JavaVM.
    if (strcmp(m->name, "loadLibrary") == 0 && args) {
        const struct jobj *wanted = (const struct jobj *)(uintptr_t)(uint32_t)args[0];
        void *library = wanted ? b_dlopen(wanted->name, 0) : NULL;
        int (*on_load)(void *, void *) = library ? (int (*)(void *, void *))b_dlsym(library, "JNI_OnLoad") : NULL;
        fprintf(stderr, "jni: loadLibrary %s: handle %p, JNI_OnLoad %p\n", wanted ? wanted->name : "?", library,
                (void *)on_load);
        if (on_load)
            on_load(jni_vm(), NULL);
        return 0;
    }

    // Other getters (Bundle and Intent extras) find their default.
    if (args && (strcmp(m->name, "getString") == 0 || strcmp(m->name, "getInt") == 0 ||
                 strcmp(m->name, "getBoolean") == 0 || strcmp(m->name, "getLong") == 0))
        return args[1];

    if (strcmp(m->name, "forName") == 0 && args) {
        const struct jobj *wanted = (const struct jobj *)(uintptr_t)(uint32_t)args[0];
        char *name = strdup(wanted ? wanted->name : "java/lang/Object");
        for (char *c = name; *c; c++)
            if (*c == '.')
                *c = '/';
        struct jobj *cls = shared_obj(OBJ_CLASS, name, 0, NULL);
        free(name);
        return ref(cls);
    }
    if (strcmp(m->name, "getClass") == 0)
        return ref(shared_obj(OBJ_CLASS, self && self->name ? self->name : "java/lang/Object", 0, NULL));
    if (strcmp(m->name, "getName") == 0 && self && self->name) {
        char *name = strdup(self->name);
        for (char *c = name; *c; c++)
            if (*c == '/')
                *c = '.';
        struct jobj *s = shared_obj(OBJ_STRING, name, 0, NULL);
        free(name);
        return ref(s);
    }
    for (size_t i = 0; i < sizeof g_files / sizeof *g_files; i++)
        if (strcmp(m->name, g_files[i].member) == 0)
            return ref(shared_obj(OBJ_INSTANCE, "java/io/File", 0, g_files[i].path));
    if ((strcmp(m->name, "getPath") == 0 || strcmp(m->name, "getAbsolutePath") == 0 ||
         strcmp(m->name, "getCanonicalPath") == 0) && self && self->data)
        return ref(shared_obj(OBJ_STRING, self->data, 0, NULL));
    if (!strcmp(m->cls, "java/io/File") && !strcmp(m->name, "getParent") && self && self->data) {
        const char *path = self->data;
        const char *end = strrchr(path, '/');
        if (!end) return 0;
        char parent[256];
        size_t length = (size_t)(end - path);
        if (length >= sizeof parent) return 0;
        memcpy(parent, path, length);
        parent[length] = 0;
        return ref(shared_obj(OBJ_STRING, parent, 0, NULL));
    }
    // Unity encodes each PlayerPrefs key (and string value) with Uri.encode.  The generic
    // String answer below made every key the same word, so all of the game's save collapsed
    // into one entry and Resume asked for a scene with that name.
    if (args && !strcmp(m->cls, "android/net/Uri") &&
        (!strcmp(m->name, "encode") || !strcmp(m->name, "decode"))) {
        const struct jobj *text = (const struct jobj *)(uintptr_t)(uint32_t)args[0];
        if (!text || text->kind != OBJ_STRING) return 0;
        char *converted = m->name[0] == 'e' ? uri_encode(text->name) : uri_decode(text->name);
        if (!converted) return ref((void *)text);
        uint64_t result = ref(shared_obj(OBJ_STRING, converted, 0, NULL));
        free(converted);
        return result;
    }
    for (size_t i = 0; i < sizeof g_returns / sizeof *g_returns; i++)
        if (strcmp(m->name, g_returns[i].member) == 0)
            return ref(shared_obj(OBJ_INSTANCE, g_returns[i].cls, 0, NULL));

    if (strcmp(ret, "Ljava/lang/String;") == 0) {
        for (size_t i = 0; i < sizeof g_strings / sizeof *g_strings; i++)
            if (strcmp(m->name, g_strings[i].method) == 0)
                return ref(shared_obj(OBJ_STRING, g_strings[i].value, 0, NULL));
        return ref(shared_obj(OBJ_STRING, strcmp(m->name, "versionName") == 0 ? "1.5.0" : "switch", 0, NULL));
    }
    if (ret[0] == 'L') {
        // Keeps chained calls such as getContext().getResources() going.
        char *cls = strdup(ret + 1);
        cls[strlen(cls) - 1] = '\0';
        struct jobj *o = shared_obj(OBJ_INSTANCE, cls, 0, NULL);
        free(cls);
        return ref(o);
    }
    // Left at zero, these make Unity fall back to a 128x128 screen.
    if (strcmp(m->name, "getWidth") == 0 || strcmp(m->name, "getRawWidth") == 0 ||
        strcmp(m->name, "widthPixels") == 0)
        return port_display_width;
    if (strcmp(m->name, "getHeight") == 0 || strcmp(m->name, "getRawHeight") == 0 ||
        strcmp(m->name, "heightPixels") == 0)
        return port_display_height;
    if (!strcmp(m->cls, "android/view/Display")) {
        if (!strcmp(m->name, "getRefreshRate")) return float_bits(60.0f);
        if (!strcmp(m->name, "getPresentationDeadlineNanos")) return 16666667;
    }
    if (!strcmp(m->name, "densityDpi")) return (int)DISPLAY_DPI;
    if (strcmp(m->name, "xdpi") == 0 || strcmp(m->name, "ydpi") == 0)
        return float_bits(DISPLAY_DPI);
    if (strcmp(m->name, "SDK_INT") == 0)
        return 23;
    if (strcmp(m->name, "versionCode") == 0)
        return 150000037; // copied from the APK manifest
    return 0;
}

// The varargs forms carry the same arguments as a jvalue array.  Only the first two are
// ever read: forName and loadLibrary take an object, and preference getters a default.
static uint64_t call_with_list(struct jmethod *m, void *o, va_list a)
{
    uint64_t args[2] = {0, 0};
    if (strncmp(m->sig, "(I", 2) == 0 && (strstr(m->cls, "InputDevice") || !strcmp(m->cls, "android/view/MotionEvent") || strcmp(m->name, "setScreenSize") == 0)) {
        args[0] = (uint32_t)va_arg(a, uint32_t);
        if (m->sig[2] == 'I')
            args[1] = (uint32_t)va_arg(a, uint32_t);
        return answer("call", m, o, args);
    }
    if (strncmp(m->sig, "(L", 2) == 0) {
        args[0] = (uint32_t)(uintptr_t)va_arg(a, void *);
        const char *next = strchr(m->sig, 59); // past the first ";"
        if (next && (next[1] == 'L' || next[1] == 'I' || next[1] == 'Z'))
            args[1] = (uint32_t)va_arg(a, uint32_t);
        else if (next && next[1] == 'F')
            args[1] = float_bits((float)va_arg(a, double));
        else if (next && next[1] == 'J')
            args[1] = va_arg(a, uint64_t);
        return answer("call", m, o, args);
    }
    return answer("call", m, o, NULL);
}

static uint64_t j_call(void *e, void *o, struct jmethod *m, ...)
{
    (void)e;
    va_list a;
    va_start(a, m);
    uint64_t r = call_with_list(m, o, a);
    va_end(a);
    return r;
}

static uint64_t j_callv(void *e, void *o, struct jmethod *m, va_list a)
{
    (void)e;
    return call_with_list(m, o, a);
}

// Called with a jvalue array: 8 bytes per argument, object references in the low word.
// ReflectionHelper is how C# finds Java members, so its lookups must return real ids,
// which come back through FromReflectedMethod/Field (slots 7 and 8).
static uint64_t j_calla(void *e, void *o, struct jmethod *m, const uint64_t *args)
{
    (void)e;
    if (args && !strcmp(m->cls, "com/unity3d/player/ReflectionHelper") &&
        !strcmp(m->name, "getFieldSignature")) {
        const struct jobj *handle = (const struct jobj *)(uintptr_t)args[0];
        const struct jmethod *field = handle ? handle->data : NULL;
        return field ? ref(shared_obj(OBJ_STRING, field->sig, 0, NULL)) : 0;
    }
    if (strcmp(m->cls, "com/unity3d/player/ReflectionHelper") == 0 && strncmp(m->name, "get", 3) == 0 && args) {
        struct jobj *cls = (struct jobj *)(uintptr_t)(uint32_t)args[0];
        struct jobj *name = (struct jobj *)(uintptr_t)(uint32_t)args[1];
        int is_ctor = strcmp(m->name, "getConstructorID") == 0;
        struct jobj *sig = is_ctor ? name : (struct jobj *)(uintptr_t)(uint32_t)args[2];
        const char *member = is_ctor ? "<init>" : name && name->kind == OBJ_STRING ? name->name : NULL;
        const char *signature = sig && sig->kind == OBJ_STRING ? sig->name : NULL;
        if (cls && member && !strcmp(cls->name, "com/unity3d/player/UnityPlayer") &&
            !strcmp(member, "currentActivity"))
            signature = "Landroid/app/Activity;";
        if (!cls || !member || !signature) {
            fprintf(stderr, "jni: invalid reflection request %s (%s, %s)\n", m->name,
                    member ? member : "no member", signature ? signature : "no signature");
            return 0;
        }
        struct jobj *handle = jni_object("java/lang/reflect/Member");
        handle->data = make_method(cls, member, signature, 0);
        return (uint32_t)(uintptr_t)handle;
    }
    return answer("call", m, o, args);
}

static void *j_FromReflected(void *e, struct jobj *o)
{
    (void)e;
    return o ? o->data : NULL;
}

// The game makes a DisplayMetrics every frame (11,000 log lines and as many leaked objects in a
// five-minute session).  Its fields are answered by name, so one shared object does for all.
// Nothing frees fake objects (DeleteLocalRef is a no-op), so sharing is safe.
static struct jobj *new_instance(const char *cls, const char *sig)
{
    static struct jobj *metrics;
    if (cls && strcmp(cls, "android/util/DisplayMetrics") == 0) {
        if (!metrics) {
            fprintf(stderr, "jni: new %s %s (shared from now on)\n", cls, sig);
            metrics = make_obj(OBJ_INSTANCE, cls);
        }
        return metrics;
    }
    fprintf(stderr, "jni: new %s %s\n", cls ? cls : "?", sig);
    return make_obj(OBJ_INSTANCE, cls ? cls : "?");
}

static int is_scanner(const struct jobj *type, const struct jmethod *method)
{
    return type && method && !strcmp(type->name, "java/util/Scanner") &&
           !strncmp(method->sig, "(Ljava/io/InputStream;", 22);
}

static void *construct_scanner(const struct jobj *stream)
{
    return stream && stream->data == boot_config ?
        shared_obj(OBJ_INSTANCE, "java/util/Scanner", 0, boot_config) :
        new_instance("java/util/Scanner", "(Ljava/io/InputStream;Ljava/lang/String;)V");
}

static void *j_NewObjectA(void *e, struct jobj *c, struct jmethod *m, const uint64_t *a)
{
    (void)e;
    if (a && is_scanner(c, m)) return construct_scanner((void *)(uintptr_t)a[0]);
    return new_instance(c ? c->name : NULL, m ? m->sig : "(null method)");
}

static uint64_t j_get_field(void *e, void *o, struct jmethod *f)
{
    (void)e;
    return answer("field", f, o, NULL);
}

static void j_set_field(void *e, void *o, struct jmethod *f)
{
    (void)e;
    (void)o;
    (void)f;
}

static void *j_NewObject(void *e, struct jobj *c, struct jmethod *m, ...)
{
    (void)e;
    if (is_scanner(c, m)) {
        va_list args;
        va_start(args, m);
        const struct jobj *stream = va_arg(args, const struct jobj *);
        va_end(args);
        return construct_scanner(stream);
    }
    return new_instance(c->name, m->sig);
}

static void *j_NewObjectV(void *e, struct jobj *c, struct jmethod *m, va_list a)
{
    (void)e;
    if (is_scanner(c, m)) return construct_scanner(va_arg(a, const struct jobj *));
    if (!m) {
        char where[96];
        fprintf(stderr, "jni: new %s with a null method id, from %s\n", c ? c->name : "?",
                so_describe((uintptr_t)__builtin_return_address(0), where, sizeof where));
        return NULL;
    }
    return new_instance(c->name, m->sig);
}

static int j_GetArrayLength(void *e, struct jobj *a)
{
    (void)e;
    return a ? a->length : 0;
}

// One implementation per element width: bool/byte, char/short, int/float, long/double.
static void *new_array(int length, int width)
{
    struct jobj *a = calloc(1, sizeof *a);
    a->kind = OBJ_ARRAY;
    a->length = length;
    a->data = calloc((size_t)(length ? length : 1), (size_t)width);
    return a;
}

static void *j_NewArray1(void *e, int n) { (void)e; return new_array(n, 1); }
static void *j_NewArray2(void *e, int n) { (void)e; return new_array(n, 2); }
static void *j_NewArray4(void *e, int n) { (void)e; return new_array(n, 4); }
static void *j_NewArray8(void *e, int n) { (void)e; return new_array(n, 8); }

static void *j_NewObjectArray(void *e, int n, void *c, void *init)
{
    (void)e;
    (void)c;
    struct jobj *a = new_array(n, sizeof(void *));
    void **slots = a->data;
    for (int i = 0; i < n; i++)
        slots[i] = init;
    return a;
}

// Java would throw for a range outside the array; here it would read or write past the block.
static int region_ok(const struct jobj *a, int at, int n, const char *what)
{
    if (a && a->data && at >= 0 && n >= 0 && (int64_t)at + n <= a->length)
        return 1;
    static int shown;
    if (shown++ < 10)
        fprintf(stderr, "jni: %s %d+%d outside an array of %d: ignored\n", what, at, n, a ? a->length : -1);
    return 0;
}

static void *j_GetObjectArrayElement(void *e, struct jobj *a, int i)
{
    (void)e;
    return region_ok(a, i, 1, "GetObjectArrayElement") ? ((void **)a->data)[i] : NULL;
}

static void j_SetObjectArrayElement(void *e, struct jobj *a, int i, void *v)
{
    (void)e;
    if (region_ok(a, i, 1, "SetObjectArrayElement"))
        ((void **)a->data)[i] = v;
}

static void *j_GetArrayElements(void *e, struct jobj *a, uint8_t *copy)
{
    (void)e;
    if (copy)
        *copy = 0;
    return a->data;
}

static void j_ReleaseArrayElements(void *e, void *a, void *p, int mode)
{
    (void)e;
    (void)a;
    (void)p;
    (void)mode;
}

#define REGION(width)                                                                          \
    static void j_GetRegion##width(void *e, struct jobj *a, int at, int n, void *out)          \
    {                                                                                          \
        (void)e;                                                                               \
        if (region_ok(a, at, n, "Get<Type>ArrayRegion"))                                       \
            memcpy(out, (char *)a->data + at * (width), (size_t)n * (width));                  \
    }                                                                                          \
    static void j_SetRegion##width(void *e, struct jobj *a, int at, int n, const void *in)     \
    {                                                                                          \
        (void)e;                                                                               \
        if (region_ok(a, at, n, "Set<Type>ArrayRegion"))                                       \
            memcpy((char *)a->data + at * (width), in, (size_t)n * (width));                   \
    }

REGION(1)
REGION(2)
REGION(4)
REGION(8)

static int j_IsInstanceOf(void *e, void *object, void *class_ref)
{
    (void)e;
    const struct jobj *o = object, *c = class_ref;
    if (o && c && (!strcmp(o->name, "android/view/MotionEvent") || !strcmp(o->name, "android/view/KeyEvent")))
        return !strcmp(c->name, o->name) || !strcmp(c->name, "android/view/InputEvent") ||
               !strcmp(c->name, "java/lang/Object");
    return 1;
}

static void *j_NewString(void *env, const uint16_t *chars, int length)
{
    (void)env;
    if (length < 0 || (size_t)length > (SIZE_MAX - 1) / 3 || (!chars && length))
        return NULL;
    char *text = malloc((size_t)length * 3 + 1);
    if (!text) return NULL;
    char *out = text;
    for (int i = 0; i < length; ++i) {
        unsigned c = chars[i];
        if (c > 0 && c < 0x80) {
            *out++ = (char)c;
        } else if (c < 0x800) {
            *out++ = (char)(0xc0 | (c >> 6));
            *out++ = (char)(0x80 | (c & 63));
        } else {
            *out++ = (char)(0xe0 | (c >> 12));
            *out++ = (char)(0x80 | ((c >> 6) & 63));
            *out++ = (char)(0x80 | (c & 63));
        }
    }
    *out = 0;
    void *object = shared_obj(OBJ_STRING, text, 0, NULL);
    free(text);
    return object;
}

static int j_GetStringLength(void *env, const struct jobj *string)
{
    (void)env;
    int length = 0;
    if (string) {
        const unsigned char *p = (const unsigned char *)string->name;
        for (; *p; ++p)
            length += (*p & 0xc0u) != 0x80u;
    }
    return length;
}

static const uint16_t *j_GetStringChars(void *env, const struct jobj *string, uint8_t *is_copy)
{
    if (!string) return NULL;
    int length = j_GetStringLength(env, string);
    uint16_t *chars = malloc(((size_t)length + 1) * sizeof *chars);
    if (!chars) return NULL;
    const unsigned char *p = (const unsigned char *)string->name;
    for (int i = 0; i < length; ++i) {
        unsigned c = *p++;
        if ((c & 0xe0) == 0xc0 && *p) {
            c = ((c & 31) << 6) | (*p++ & 63);
        } else if ((c & 0xf0) == 0xe0 && p[0] && p[1]) {
            c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63);
            p += 2;
        }
        chars[i] = (uint16_t)c;
    }
    chars[length] = 0;
    if (is_copy) *is_copy = 1;
    return chars;
}

static void j_ReleaseStringChars(void *env, const struct jobj *string, const uint16_t *chars)
{
    (void)env;
    (void)string;
    free((void *)chars);
}

static void *j_NewStringUTF(void *e, const char *s)
{
    (void)e;
    return s ? shared_obj(OBJ_STRING, s, 0, NULL) : NULL;
}

static int j_GetStringUTFLength(void *e, struct jobj *s)
{
    (void)e;
    return (int)strlen(s->name);
}

static const char *j_GetStringUTFChars(void *e, struct jobj *s, uint8_t *copy)
{
    (void)e;
    if (copy)
        *copy = 0;
    return s->name;
}

static void j_ReleaseStringUTFChars(void *e, void *s, const char *c)
{
    (void)e;
    (void)s;
    (void)c;
}

static int j_RegisterNatives(void *e, struct jobj *c, const void *methods, int n)
{
    (void)e;
    const struct {
        const char *name, *sig;
        void *fn;
    } *m = methods;
    for (int i = 0; i < n && g_native_count < MAX_NATIVES; i++) {
        fprintf(stderr, "jni: native %s.%s %s\n", c ? c->name : "?", m[i].name, m[i].sig);
        g_natives[g_native_count].name = m[i].name;
        g_natives[g_native_count].sig = m[i].sig;
        g_natives[g_native_count++].fn = m[i].fn;
    }
    return JNI_OK;
}

static void *j_GetDirectBufferAddress(void *e, struct jobj *o)
{
    (void)e;
    return o ? o->data : NULL;
}

static int64_t j_GetDirectBufferCapacity(void *e, struct jobj *o)
{
    (void)e;
    return o ? o->length : -1;
}

static int j_GetJavaVM(void *e, void **vm)
{
    (void)e;
    *vm = jni_vm();
    return JNI_OK;
}

// ---- JavaVM -----------------------------------------------------------------

static int v_ok(void *vm) { (void)vm; return JNI_OK; }

static int v_GetEnv(void *vm, void **env, int version)
{
    (void)vm;
    (void)version;
    *env = jni_env();
    return JNI_OK;
}

static int v_Attach(void *vm, void **env, void *args)
{
    (void)vm;
    (void)args;
    *env = jni_env();
    return JNI_OK;
}

#define SET(slot, fn) g_env_table[slot] = (void *)(fn)

// Slot numbers are JNI's, which every JNIEnv* caller is compiled against.
void jni_init(void)
{
    for (int i = 0; i < 240; i++)
        g_env_table[i] = jni_thunks + i * 8;
    for (int i = 0; i < 8; i++)
        g_vm_table[i] = jni_thunks + (232 + i) * 8;

    SET(4, j_GetVersion);
    SET(6, j_FindClass);
    SET(15, j_null); // ExceptionOccurred
    SET(16, j_void); // ExceptionDescribe
    SET(17, j_void); // ExceptionClear
    SET(19, j_zero); // PushLocalFrame
    SET(20, j_self); // PopLocalFrame
    SET(21, j_self); // NewGlobalRef
    SET(22, j_drop); // DeleteGlobalRef
    SET(23, j_drop); // DeleteLocalRef
    SET(24, j_IsSameObject);
    SET(25, j_self); // NewLocalRef
    SET(26, j_zero); // EnsureLocalCapacity
    SET(28, j_NewObject);
    SET(29, j_NewObjectV);
    SET(31, j_GetObjectClass);
    SET(32, j_IsInstanceOf);
    SET(33, j_GetMethodID);
    SET(94, j_GetMethodID); // GetFieldID: same record, typed by its signature
    for (int i = 95; i <= 103; i++)
        SET(i, j_get_field);
    for (int i = 104; i <= 112; i++)
        SET(i, j_set_field);
    SET(144, j_GetStaticMethodID); // GetStaticFieldID
    for (int i = 145; i <= 153; i++)
        SET(i, j_get_field);
    for (int i = 154; i <= 162; i++)
        SET(i, j_set_field);
    SET(171, j_GetArrayLength);
    SET(172, j_NewObjectArray);
    SET(173, j_GetObjectArrayElement);
    SET(174, j_SetObjectArrayElement);
    // Order within each family: boolean byte char short int long float double.
    static void *const news[8] = {j_NewArray1, j_NewArray1, j_NewArray2, j_NewArray2,
                                  j_NewArray4, j_NewArray8, j_NewArray4, j_NewArray8};
    static void *const gets[8] = {j_GetRegion1, j_GetRegion1, j_GetRegion2, j_GetRegion2,
                                  j_GetRegion4, j_GetRegion8, j_GetRegion4, j_GetRegion8};
    static void *const sets[8] = {j_SetRegion1, j_SetRegion1, j_SetRegion2, j_SetRegion2,
                                  j_SetRegion4, j_SetRegion8, j_SetRegion4, j_SetRegion8};
    for (int i = 0; i < 8; i++) {
        SET(175 + i, news[i]);
        SET(183 + i, j_GetArrayElements);
        SET(191 + i, j_ReleaseArrayElements);
        SET(199 + i, gets[i]);
        SET(207 + i, sets[i]);
    }
    SET(222, j_GetArrayElements);     // GetPrimitiveArrayCritical
    SET(223, j_ReleaseArrayElements); // ReleasePrimitiveArrayCritical
    for (int base = 34; base <= 61; base += 3) { // Call<Type>Method, V, A
        SET(base, j_call);
        SET(base + 1, j_callv);
        SET(base + 2, j_calla);
    }
    SET(7, j_FromReflected); // FromReflectedMethod
    SET(8, j_FromReflected); // FromReflectedField
    SET(30, j_NewObjectA);
    SET(113, j_GetStaticMethodID);
    for (int base = 114; base <= 141; base += 3) { // CallStatic<Type>Method, V, A
        SET(base, j_call);
        SET(base + 1, j_callv);
        SET(base + 2, j_calla);
    }
    SET(163, j_NewString);
    SET(164, j_GetStringLength);
    SET(165, j_GetStringChars);
    SET(166, j_ReleaseStringChars);
    SET(167, j_NewStringUTF);
    SET(168, j_GetStringUTFLength);
    SET(169, j_GetStringUTFChars);
    SET(170, j_ReleaseStringUTFChars);
    SET(215, j_RegisterNatives);
    SET(217, j_zero); // MonitorEnter
    SET(218, j_zero); // MonitorExit
    SET(219, j_GetJavaVM);
    SET(226, j_self); // NewWeakGlobalRef
    SET(227, j_drop); // DeleteWeakGlobalRef
    SET(228, j_zero); // ExceptionCheck
    SET(230, j_GetDirectBufferAddress);
    SET(231, j_GetDirectBufferCapacity);

    g_vm_table[3] = (void *)v_ok;    // DestroyJavaVM
    g_vm_table[4] = (void *)v_Attach;
    g_vm_table[5] = (void *)v_ok;    // DetachCurrentThread
    g_vm_table[6] = (void *)v_GetEnv;
    g_vm_table[7] = (void *)v_Attach; // AttachCurrentThreadAsDaemon
}
