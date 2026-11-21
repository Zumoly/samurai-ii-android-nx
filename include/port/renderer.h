// Boundary between the GLES emulation layer and deko3D.
// The GL layer tracks API state; only renderer_deko3d.c may include <deko3d.h>.
// That keeps the GL logic testable on a host with a recording backend.
#ifndef PORT_RENDERER_H
#define PORT_RENDERER_H

#define PORT_HANDHELD_WIDTH 1280
#define PORT_HANDHELD_HEIGHT 720
#define PORT_DOCKED_WIDTH 1920
#define PORT_DOCKED_HEIGHT 1080

extern int port_display_width;
extern int port_display_height;

int renderer_init(void);
void renderer_shutdown(void);

// Clears the next swapchain image and presents it.
void renderer_present_clear(float r, float g, float b);

#endif
