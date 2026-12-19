// Boundary between the GLES emulation layer and deko3D.
// The GL layer tracks API state; only renderer_deko3d.c may include <deko3d.h>.
// That keeps the GL logic testable on a host with a recording backend.
#ifndef PORT_RENDERER_H
#define PORT_RENDERER_H

#define PORT_HANDHELD_WIDTH 1280
#define PORT_HANDHELD_HEIGHT 720
#define PORT_DOCKED_WIDTH 1920
#define PORT_DOCKED_HEIGHT 1080

// Unity draws at the display size.  It is larger than the output (swapchain) size when
// the port supersamples: the present blit filters it down, which smooths the edges the
// game's MSAA would have, since the GLES layer offers no multisampled surface.
#define PORT_SUPERSAMPLED_HANDHELD_WIDTH 1920
#define PORT_SUPERSAMPLED_HANDHELD_HEIGHT 1080
#define PORT_SUPERSAMPLED_DOCKED_WIDTH 2560
#define PORT_SUPERSAMPLED_DOCKED_HEIGHT 1440

extern int port_display_width;
extern int port_display_height;
extern int port_output_width;
extern int port_output_height;

int renderer_init(void);
void renderer_shutdown(void);

// Clears the next swapchain image and presents it.
void renderer_present_clear(float r, float g, float b);

#endif
