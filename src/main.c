// Mount the Android game files and bring up Unity over the native renderer.
#include <stdio.h>
#include <switch.h>
#include <unistd.h>

#include "port/android_input.h"
#include "port/bionic_thread.h"
#include "port/gl_shim.h"
#include "port/gles_backend.h"
#include "port/renderer.h"
#include "port/vfs.h"

#define ROOT "sdmc:/switch/samurai_ii_android"

int game_load(FILE *log);
int game_run(FILE *log, int frames);
extern int port_log_fd;
extern b_pthread_t port_main_thread;
void watchdog_start(void);

static void sync_log(FILE *log)
{
    if (log) {
        fflush(log);
        fsync(fileno(log));
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    b_thread_init();
    port_main_thread = b_pthread_self();
    FILE *log = fopen(ROOT "/boot.log", "w");
    if (log) {
        extern volatile uint32_t __dcr_reloc_path __attribute__((visibility("hidden")));
        fprintf(log, "Samurai II Android NX 0.1.0, relocation path %u\n", (unsigned)__dcr_reloc_path);
        sync_log(log);
    }

    // The libraries report through stderr, which libnx otherwise discards.
    freopen(ROOT "/game.log", "w", stderr);
    // Sending each JNI log line separately to the SD service serializes
    // Unity's startup threads behind stdio. Flush at startup milestones.
    static char game_log_buffer[64 * 1024];
    setvbuf(stderr, game_log_buffer, _IOFBF, sizeof game_log_buffer);
    port_log_fd = fileno(stderr);

    int vfs = vfs_init(ROOT);
    if (log) {
        fprintf(log, "vfs_init: %d\n", vfs);
        sync_log(log);
    }

    int docked = appletGetOperationMode() == AppletOperationMode_Console &&
        R_SUCCEEDED(nwindowSetDimensions(nwindowGetDefault(), PORT_DOCKED_WIDTH, PORT_DOCKED_HEIGHT));
    port_output_width = docked ? PORT_DOCKED_WIDTH : PORT_HANDHELD_WIDTH;
    port_output_height = docked ? PORT_DOCKED_HEIGHT : PORT_HANDHELD_HEIGHT;
    // Supersampled by default; an empty file named native_resolution turns it off.
    int supersample = access(ROOT "/native_resolution", F_OK) != 0;
    port_display_width = !supersample ? port_output_width :
        docked ? PORT_SUPERSAMPLED_DOCKED_WIDTH : PORT_SUPERSAMPLED_HANDHELD_WIDTH;
    port_display_height = !supersample ? port_output_height :
        docked ? PORT_SUPERSAMPLED_DOCKED_HEIGHT : PORT_SUPERSAMPLED_HANDHELD_HEIGHT;
    input_set_screen_size(port_display_width, port_display_height);
    int gfx = renderer_init();
    if (log) {
        fprintf(log, "Display target: %dx%d, output %dx%d\n", port_display_width, port_display_height,
                port_output_width, port_output_height);
        fprintf(log, "renderer_init: %d\n", gfx);
        sync_log(log);
    }
    if (gfx == 0)
        renderer_present_clear(0.0f, 0.0f, 0.0f);
    if (access(ROOT "/watch", F_OK) == 0)
        watchdog_start();

    if (log) {
        int loaded = vfs == 0 && gfx == 0 ? game_load(log) : -1;
        fprintf(log, "game_load: %d\n", loaded);
        sync_log(log);
        if (loaded == 0) {
            fprintf(log, "game_run: %d\n", game_run(log, 0));
            sync_log(log);
        }
        fclose(log);
        fflush(stderr);
    }
    fsdevUnmountAll();
    return 0;
}
