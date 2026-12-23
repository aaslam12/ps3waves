/**
 * Wayland layer-shell wallpaper backend for ps3waves.
 *
 * GLFW cannot create layer surfaces, so --wallpaper talks Wayland directly: wl_compositor +
 * zwlr_layer_shell_v1 for a background surface per output, wayland-egl + EGL for a GL context shared
 * across them. The same Scene (src/scene.hpp) that the window uses renders each output.
 *
 * The backend owns context creation: it connects to Wayland, makes an EGL context current, inits
 * GLEW, then calls scene.init(qrcPath). The caller sets scene.tune before calling.
 *
 * All outputs are one desktop: src/layout.hpp places them in millimetres on a shared camera's image
 * plane and each output renders its own off-axis sub-frustum, so the wave continues across monitors.
 * The scene is updated once per frame and every output draws that same instant.
 */
#pragma once

#include "scene.hpp"
#include <set>
#include <string>

struct WallpaperConfig
{
    std::string           qrcPath;
    std::string           configPath;           // empty = ~/.config/ps3waves/config
    int                   month = -1;           // <1 = live clock
    int                   day   = -1;           // <1 = live clock
    float                 hour  = -1.0f;        // <0 = live clock
    std::set<std::string> flagKeys;             // config keys given as flags: the file must not override them
    int                   msaa = -1, ssaa = -1; // command-line override of the config file / defaults (-1 = unset)
    // Debug: render every output once at t = dumpAt, write <dumpDir>/<output>.ppm and exit.
    std::string dumpDir;
    // true: all monitors draw the same instant (lock step, at the slowest refresh rate);
    // false: each monitor draws at its own refresh rate.
    bool  lockStep    = true;
    bool  lockStepSet = false; // whether --own-rate was given on the command line
    float maxFps      = 0.0f;  // > 0: draw at most this many frames per second (0 = the monitors' rate)
    float dumpAt      = 20.0f;
};

// Connects to Wayland, creates layer surfaces and a shared EGL/GL context, initialises the Scene,
// then runs the frame-callback event loop until the display disconnects. Returns a process exit code.
int runWallpaper(Scene &scene, const WallpaperConfig &cfg);
