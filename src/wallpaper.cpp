// Wayland layer-shell wallpaper backend. See wallpaper.hpp.
#include "wallpaper.hpp"
#include "layout.hpp"
#include "config.hpp"

#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <GL/glew.h>

// wayland-scanner's C client header names a parameter `namespace`, a C++ keyword. Rename it for the
// duration of the include; we never call that argument by name.
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "xdg-output-unstable-v1-client-protocol.h"

#include <poll.h>
#include <sys/stat.h>

#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace
{

volatile std::sig_atomic_t g_stop = 0;

void onSignal(int)
{
    g_stop = 1;
}

// An output that has not had a frame callback for this long is treated as hidden (covered by a
// fullscreen window, or switched off) and no longer holds back the others.
const int64_t STALL_MS = 250;
// Near plane of the shared camera (the wave camera's near, see scene.hpp).
const float CAM_NEAR = 0.1f, CAM_FAR = 1000.0f;

int64_t nowMs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

struct App;

// One desktop output: its wl_output, logical geometry and physical size, the layer surface, and the
// EGL/GL surface we render into.
struct Output
{
    App *app = nullptr;

    wl_output      *wl   = nullptr;
    uint32_t        name = 0; // wl registry name
    std::string     connector, make, model;
    int32_t         logicalX = 0, logicalY = 0; // xdg_output logical position (px)
    int32_t         logicalW = 0, logicalH = 0; // xdg_output logical size (px)
    int32_t         modeW = 0, modeH = 0;       // current wl_output mode (px)
    int32_t         physMmW = 0, physMmH = 0;   // wl_output geometry physical size (mm, whole cm)
    int32_t         scale     = 1;
    zxdg_output_v1 *xdgOutput = nullptr;

    zwlr_layer_surface_v1 *layer   = nullptr;
    wl_surface            *surface = nullptr;
    wl_egl_window         *eglWin  = nullptr;
    EGLSurface             eglSurf = EGL_NO_SURFACE;

    int     pixW = 0, pixH = 0; // buffer size in pixels (layer configure size * scale)
    bool    configured      = false;
    bool    swapIntervalSet = false;
    bool    framePending    = false; // a wl_surface.frame callback is outstanding
    int64_t pendingSince    = 0;

    ViewTargets targets; // per-output render targets (own glare/blur buffers)
};

struct App
{
    WallpaperConfig cfg;
    WallpaperConfig cliCfg;          // the command-line values, so a config reload keeps the flags' precedence
    Tuning          baseTune;        // scene.tune as main.cpp settled it (defaults + flags); reload starts here
    int64_t         lastFrameMs = 0; // --fps cap
    LayoutConfig    layoutCfg;
    Scene          *scene = nullptr;

    wl_display             *display      = nullptr;
    wl_registry            *registry     = nullptr;
    wl_compositor          *compositor   = nullptr;
    zwlr_layer_shell_v1    *layerShell   = nullptr;
    zxdg_output_manager_v1 *xdgOutputMgr = nullptr;

    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    EGLConfig  eglConfig  = nullptr;
    EGLContext eglContext = EGL_NO_CONTEXT;

    std::vector<std::unique_ptr<Output>> outputs;
    std::string                          cfgPath;
    time_t                               cfgMtime   = 0;
    int64_t                              cfgCheckMs = 0;
    bool                                 sceneReady = false;
    int                                  year       = 2020;
    int64_t                              startMs    = 0;
    bool                                 dumpDone   = false;
};

// ---- wl_output geometry/mode/scale/name ----
void outGeometry(void *data, wl_output *, int32_t, int32_t, int32_t pmw, int32_t pmh, int32_t, const char *make,
                 const char *model, int32_t)
{
    Output *o  = static_cast<Output *>(data);
    o->physMmW = pmw;
    o->physMmH = pmh;
    if (make)
        o->make = make;
    if (model)
        o->model = model;
}

void outMode(void *data, wl_output *, uint32_t flags, int32_t w, int32_t h, int32_t)
{
    if (flags & WL_OUTPUT_MODE_CURRENT)
    {
        Output *o = static_cast<Output *>(data);
        o->modeW = w, o->modeH = h;
    }
}

void outDone(void *, wl_output *) {}

void outScale(void *data, wl_output *, int32_t s)
{
    static_cast<Output *>(data)->scale = s;
}

void outName(void *data, wl_output *, const char *name)
{
    if (name)
        static_cast<Output *>(data)->connector = name;
}

void outDescription(void *, wl_output *, const char *) {}

const wl_output_listener kOutputListener = {outGeometry, outMode, outDone, outScale, outName, outDescription};

// ---- xdg_output: logical position and size (what Hyprland reports) ----
void xdgLogicalPos(void *data, zxdg_output_v1 *, int32_t x, int32_t y)
{
    Output *o   = static_cast<Output *>(data);
    o->logicalX = x, o->logicalY = y;
}

void xdgLogicalSize(void *data, zxdg_output_v1 *, int32_t w, int32_t h)
{
    Output *o   = static_cast<Output *>(data);
    o->logicalW = w, o->logicalH = h;
}

void xdgDone(void *, zxdg_output_v1 *) {}

void xdgName(void *data, zxdg_output_v1 *, const char *name)
{
    if (name)
        static_cast<Output *>(data)->connector = name;
}

void xdgDescription(void *, zxdg_output_v1 *, const char *) {}

const zxdg_output_v1_listener kXdgOutputListener = {xdgLogicalPos, xdgLogicalSize, xdgDone, xdgName, xdgDescription};

// ---- layout: all outputs -> millimetres on the shared image plane ----
std::vector<OutputGeom> geometries(const App *app)
{
    std::vector<OutputGeom> g;
    for (auto &o : app->outputs)
    {
        OutputGeom e;
        e.name = o->connector.empty() ? o->model : o->connector;
        e.lx = o->logicalX, e.ly = o->logicalY, e.lw = o->logicalW, e.lh = o->logicalH;
        e.pixW = o->logicalW > 0 ? o->logicalW * o->scale : o->modeW;
        e.pixH = o->logicalH > 0 ? o->logicalH * o->scale : o->modeH;
        if (e.lw == 0)
            e.lw = o->modeW / std::max(1, o->scale), e.lh = o->modeH / std::max(1, o->scale);
        e.mmW = (float)o->physMmW, e.mmH = (float)o->physMmH;
        g.push_back(e);
    }
    return g;
}

// The off-axis sub-frustum of the shared camera for one output. The union's height (divided by zoom)
// spans the camera's 53 degree vertical FOV; every output is its physical rectangle on that plane.
void makeView(const Layout &L, size_t idx, const Output *o, RenderView &v)
{
    const MmRect &r       = L.rect[idx];
    const float   tanHalf = std::tan(scene_cfg::WAVE_FOVY * 0.5f * (float)M_PI / 180.0f);
    const float   k       = 2.0f * CAM_NEAR * tanHalf / L.refH; // image-plane size at the near plane per mm
    const float   l = (r.x0 - L.cx) * k, rr = (r.x1 - L.cx) * k;
    const float   t = (L.cy - r.y0) * k, b = (L.cy - r.y1) * k;
    Mat4          proj = withEyeBack(frustum(l, rr, b, t, CAM_NEAR, CAM_FAR));

    v.dstFbo = 0;
    v.dstW = o->pixW, v.dstH = o->pixH;
    v.vpX = 0, v.vpY = 0, v.vpW = o->pixW, v.vpH = o->pixH;
    for (int i = 0; i < 16; ++i)
        v.proj[i] = proj.m[i];
    v.tanHalfFovY = (t - b) / (2.0f * CAM_NEAR);
    // Background UV over the whole desktop (v = 0 at the bottom, like the single-screen case).
    v.uv0x     = (r.x0 - L.uni.x0) / L.uni.w();
    v.uv1x     = (r.x1 - L.uni.x0) / L.uni.w();
    v.uv0y     = (L.uni.y1 - r.y1) / L.uni.h();
    v.uv1y     = (L.uni.y1 - r.y0) / L.uni.h();
    v.unionMmW = L.uni.w(), v.unionMmH = L.uni.h();
}

bool writePPM(const std::string &path, int w, int h)
{
    std::vector<uint8_t> px((size_t)w * h * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y)
        std::fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f);
    std::fclose(f);
    return true;
}

// ---- config: read at start, and again whenever the file changes ----
// Both the layout keys (LayoutConfig) and the appearance/start-up/pacing keys (AppConfig) are read
// from the one file. The scene's Tuning starts from app->baseTune, the values main.cpp settled from
// the defaults and the command-line flags; the file's keys then layer on top, so a live edit shows
// up without losing the flags the user passed that the file does not mention. Command-line
// --msaa/--ssaa still win outright over the file.
void loadConfig(App *app, bool announce)
{
    app->layoutCfg = LayoutConfig();
    bool ok        = !app->cfgPath.empty() && app->layoutCfg.load(app->cfgPath);
    if (ok && announce)
        std::cout << "read config " << app->cfgPath << std::endl;

    // baseTune is defaults + the command-line flags (as settled at start-up). The file's keys layer
    // on top each reload, so adding or changing a key takes effect live. Removing a key reverts it at
    // the next restart, not on the live edit (it is not tracked which keys the file last set).
    Tuning &t = app->scene->tune;
    t         = app->baseTune;
    AppConfig ac;
    if (!app->cfgPath.empty())
        ac.load(app->cfgPath, t); // applies the appearance/start-up keys present in the file

    // Wallpaper pacing from the file (command-line values, if any, were kept in app->cliCfg).
    if (app->cliCfg.maxFps <= 0.0f && ac.setFps)
        app->cfg.maxFps = ac.fps;
    else
        app->cfg.maxFps = app->cliCfg.maxFps;
    if (!app->cliCfg.lockStepSet && ac.setOwnRate)
        app->cfg.lockStep = !ac.ownRate;
    else
        app->cfg.lockStep = app->cliCfg.lockStep;

    // msaa/ssaa precedence: command line, then the file, then the wallpaper defaults (4 / 1).
    t.msaa = app->cliCfg.msaa >= 0 ? app->cliCfg.msaa : app->layoutCfg.msaa >= 0 ? app->layoutCfg.msaa : 4;
    t.ssaa = app->cliCfg.ssaa >= 1 ? app->cliCfg.ssaa : app->layoutCfg.ssaa >= 1 ? app->layoutCfg.ssaa : 1;
}

// Check the config file's modification time at most twice a second.
void reloadConfigIfChanged(App *app)
{
    int64_t now = nowMs();
    if (app->cfgPath.empty() || now - app->cfgCheckMs < 500)
        return;
    app->cfgCheckMs = now;
    struct stat st;
    time_t      m = stat(app->cfgPath.c_str(), &st) == 0 ? st.st_mtime : 0;
    if (m != app->cfgMtime)
    {
        app->cfgMtime = m;
        loadConfig(app, true);
    }
}

// ---- frame pacing ----
void frameDone(void *data, wl_callback *cb, uint32_t)
{
    wl_callback_destroy(cb);
    static_cast<Output *>(data)->framePending = false;
}

const wl_callback_listener kFrameListener = {frameDone};

void requestFrame(Output *o)
{
    if (o->framePending)
        return;
    wl_callback *cb = wl_surface_frame(o->surface);
    wl_callback_add_listener(cb, &kFrameListener, o);
    o->framePending = true;
    o->pendingSince = nowMs();
}

// Update the scene once and draw that same instant into every output in `targets`.
void renderOutputs(App *app, const std::vector<Output *> &targets)
{
    std::vector<Output *> live;
    for (Output *o : targets)
        if (o->configured && o->eglSurf != EGL_NO_SURFACE && o->pixW > 0 && o->pixH > 0)
            live.push_back(o);
    if (live.empty())
        return;

    eglMakeCurrent(app->eglDisplay, live[0]->eglSurf, live[0]->eglSurf, app->eglContext);
    if (!app->sceneReady)
    {
        glewExperimental = GL_TRUE;
        GLenum e         = glewInit();
#ifdef GLEW_ERROR_NO_GLX_DISPLAY
        if (e == GLEW_ERROR_NO_GLX_DISPLAY)
            e = GLEW_OK;
#endif
        if (e != GLEW_OK)
        {
            std::cerr << "glewInit failed: " << glewGetErrorString(e) << std::endl;
            g_stop = 1;
            return;
        }
        app->scene->init(app->cfg.qrcPath);
        app->sceneReady = true;
    }

    // The instant to draw: live clock unless overridden.
    std::time_t now   = std::time(nullptr);
    std::tm     lt    = *std::localtime(&now);
    int         month = app->cfg.month >= 1 ? app->cfg.month : lt.tm_mon + 1;
    int         day   = app->cfg.day >= 1 ? app->cfg.day : lt.tm_mday;
    float       hour  = app->cfg.hour >= 0.0f ? app->cfg.hour : lt.tm_hour + lt.tm_min / 60.0f + lt.tm_sec / 3600.0f;
    float       t     = app->cfg.dumpDir.empty() ? (float)(nowMs() - app->startMs) * 0.001f : app->cfg.dumpAt;
    app->scene->update(month, day, hour, app->year, t);

    reloadConfigIfChanged(app);
    const Layout L = computeLayout(geometries(app), app->layoutCfg);
    for (Output *o : live)
    {
        size_t idx = 0;
        for (size_t i = 0; i < app->outputs.size(); ++i)
            if (app->outputs[i].get() == o)
                idx = i;
        eglMakeCurrent(app->eglDisplay, o->eglSurf, o->eglSurf, app->eglContext);
        if (!o->swapIntervalSet)
        {
            eglSwapInterval(app->eglDisplay, 0); // we pace with frame callbacks, never block in swap
            o->swapIntervalSet = true;
        }
        RenderView view;
        makeView(L, idx, o, view);
        app->scene->render(view, o->targets);

        if (!app->cfg.dumpDir.empty())
        {
            std::string path = app->cfg.dumpDir + "/" + (o->connector.empty() ? "output" : o->connector) + ".ppm";
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            std::cout << (writePPM(path, o->pixW, o->pixH) ? "wrote " : "failed to write ") << path << " (" << o->pixW
                      << "x" << o->pixH << ")" << std::endl;
        }
        requestFrame(o);
        eglSwapBuffers(app->eglDisplay, o->eglSurf);
    }
    // Frame rate, printed every 10 s: shows what a given msaa/ssaa setting costs.
    {
        static int64_t since  = nowMs();
        static int     frames = 0;
        ++frames;
        int64_t t1 = nowMs();
        if (t1 - since >= 10000 && app->cfg.dumpDir.empty())
        {
            std::printf("%.1f fps (%zu outputs, msaa %d, ssaa %d)\n", frames * 1000.0 / (double)(t1 - since),
                        live.size(), app->scene->tune.msaa, app->scene->tune.ssaa);
            std::fflush(stdout);
            since = t1, frames = 0;
        }
    }
    if (!app->cfg.dumpDir.empty())
    {
        app->dumpDone = true;
        g_stop        = 1;
    }
}

// ---- layer surface configure/closed ----
void layerConfigure(void *data, zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t w, uint32_t h)
{
    Output *o = static_cast<Output *>(data);
    zwlr_layer_surface_v1_ack_configure(layer, serial);

    int nw = (int)w * o->scale, nh = (int)h * o->scale;
    if (nw <= 0 || nh <= 0)
        return;
    o->pixW = nw;
    o->pixH = nh;
    if (!o->eglWin)
    {
        o->eglWin = wl_egl_window_create(o->surface, nw, nh);
        o->eglSurf =
            eglCreateWindowSurface(o->app->eglDisplay, o->app->eglConfig, (EGLNativeWindowType)o->eglWin, nullptr);
        if (o->eglSurf == EGL_NO_SURFACE)
            std::cerr << "eglCreateWindowSurface failed for " << o->connector << std::endl;
    }
    else
        wl_egl_window_resize(o->eglWin, nw, nh, 0, 0);

    o->configured = true;
    // Give the surface its first buffer right away (the main loop paces everything after that).
    // In --dump mode the main loop renders all outputs together once every one is configured.
    if (o->app->cfg.dumpDir.empty())
        renderOutputs(o->app, {o});
}

void layerClosed(void *data, zwlr_layer_surface_v1 *)
{
    static_cast<Output *>(data)->configured = false;
    g_stop                                  = 1; // hot-plug handling comes in step 4
}

const zwlr_layer_surface_v1_listener kLayerListener = {layerConfigure, layerClosed};

// Create the background layer surface for an output: BACKGROUND layer, anchored to all four edges,
// exclusive zone -1 (ignore other panels' exclusive zones), no keyboard, empty input region.
void createLayerSurface(App *app, Output *o)
{
    o->surface = wl_compositor_create_surface(app->compositor);

    // Empty input region: clicks pass through to whatever is above.
    wl_region *empty = wl_compositor_create_region(app->compositor);
    wl_surface_set_input_region(o->surface, empty);
    wl_region_destroy(empty);

    o->layer = zwlr_layer_shell_v1_get_layer_surface(app->layerShell, o->surface, o->wl,
                                                     ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "ps3waves");
    zwlr_layer_surface_v1_add_listener(o->layer, &kLayerListener, o);
    uint32_t allEdges = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                        ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    zwlr_layer_surface_v1_set_anchor(o->layer, allEdges);
    zwlr_layer_surface_v1_set_exclusive_zone(o->layer, -1);
    zwlr_layer_surface_v1_set_size(o->layer, 0, 0); // 0,0 = size to the whole output
    zwlr_layer_surface_v1_set_keyboard_interactivity(o->layer, 0);
    wl_surface_commit(o->surface);
}

// ---- registry ----
void registryGlobal(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t ver)
{
    App *app = static_cast<App *>(data);
    if (std::strcmp(iface, wl_compositor_interface.name) == 0)
        app->compositor = (wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0)
        app->layerShell =
            (zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    else if (std::strcmp(iface, zxdg_output_manager_v1_interface.name) == 0)
        app->xdgOutputMgr =
            (zxdg_output_manager_v1 *)wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, ver < 3 ? ver : 3);
    else if (std::strcmp(iface, wl_output_interface.name) == 0)
    {
        auto o  = std::make_unique<Output>();
        o->app  = app;
        o->name = name;
        o->wl   = (wl_output *)wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
        wl_output_add_listener(o->wl, &kOutputListener, o.get());
        app->outputs.push_back(std::move(o));
    }
}

void registryRemove(void *data, wl_registry *, uint32_t name)
{
    App *app = static_cast<App *>(data);
    for (auto &o : app->outputs)
        if (o->name == name)
        {
            g_stop = 1; // full hot-unplug teardown is step 4; end the session so nothing dangles
            break;
        }
}

const wl_registry_listener kRegistryListener = {registryGlobal, registryRemove};

bool initEgl(App *app)
{
    app->eglDisplay = eglGetDisplay((EGLNativeDisplayType)app->display);
    if (app->eglDisplay == EGL_NO_DISPLAY)
    {
        std::cerr << "eglGetDisplay failed" << std::endl;
        return false;
    }
    EGLint major, minor;
    if (!eglInitialize(app->eglDisplay, &major, &minor))
    {
        std::cerr << "eglInitialize failed" << std::endl;
        return false;
    }
    eglBindAPI(EGL_OPENGL_API);

    const EGLint cfgAttr[] = {EGL_SURFACE_TYPE,
                              EGL_WINDOW_BIT,
                              EGL_RENDERABLE_TYPE,
                              EGL_OPENGL_BIT,
                              EGL_RED_SIZE,
                              8,
                              EGL_GREEN_SIZE,
                              8,
                              EGL_BLUE_SIZE,
                              8,
                              EGL_ALPHA_SIZE,
                              8,
                              EGL_NONE};
    EGLint       n         = 0;
    if (!eglChooseConfig(app->eglDisplay, cfgAttr, &app->eglConfig, 1, &n) || n == 0)
    {
        std::cerr << "eglChooseConfig found no config" << std::endl;
        return false;
    }
    const EGLint ctxAttr[] = {
        EGL_CONTEXT_MAJOR_VERSION,           3,       EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
        EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    app->eglContext = eglCreateContext(app->eglDisplay, app->eglConfig, EGL_NO_CONTEXT, ctxAttr);
    if (app->eglContext == EGL_NO_CONTEXT)
    {
        std::cerr << "eglCreateContext failed (no OpenGL 3.3 core?)" << std::endl;
        return false;
    }
    return true;
}

// One iteration of the pacing rule. All outputs that are still getting frame callbacks must be
// ready before anything is drawn, so the 60 Hz and 144 Hz displays advance in lock step and a ribbon
// crossing the seam is the same instant on both sides. An output that stops getting callbacks (hidden
// by a fullscreen window, or off) is skipped after STALL_MS and rejoins when its callbacks resume.
// Returns the poll timeout in ms (-1 = wait for events).
int pace(App *app)
{
    std::vector<Output *> ready;
    int                   waiting = 0;
    int64_t               now = nowMs(), nextStall = -1;
    for (auto &o : app->outputs)
    {
        if (!o->configured)
            continue;
        if (!o->framePending)
            ready.push_back(o.get());
        else if (now - o->pendingSince <= STALL_MS)
        {
            ++waiting;
            int64_t at = o->pendingSince + STALL_MS + 1;
            nextStall  = nextStall < 0 ? at : std::min(nextStall, at);
        }
    }
    if (!app->cfg.dumpDir.empty())
    {
        // --dump: wait for every output to be configured, then render them all once.
        size_t configured = 0;
        for (auto &o : app->outputs)
            configured += o->configured;
        if (configured == app->outputs.size() && !app->dumpDone)
            renderOutputs(app, ready);
        return -1;
    }
    if (!ready.empty() && (waiting == 0 || !app->cfg.lockStep) && app->cfg.maxFps > 0.0f)
    {
        // frame cap: hold the next frame until its slot (the monitors keep showing the last one)
        int64_t slot = (int64_t)(1000.0f / app->cfg.maxFps);
        if (now - app->lastFrameMs < slot)
            return (int)(slot - (now - app->lastFrameMs));
        app->lastFrameMs = now;
    }
    if (!ready.empty() && (waiting == 0 || !app->cfg.lockStep))
    {
        renderOutputs(app, ready);
        return 0;
    }
    return nextStall < 0 ? -1 : (int)std::max<int64_t>(1, nextStall - now);
}
} // namespace

int runWallpaper(Scene &scene, const WallpaperConfig &cfg)
{
    App app;
    app.scene       = &scene;
    app.cfg         = cfg;
    app.cliCfg      = cfg;        // keep the command-line values for reload precedence
    app.baseTune    = scene.tune; // defaults + config file + command-line flags, as main.cpp settled them
    std::time_t now = std::time(nullptr);
    app.year        = std::localtime(&now)->tm_year + 1900;
    app.startMs     = nowMs();

    app.cfgPath = cfg.configPath;
    if (app.cfgPath.empty() && std::getenv("HOME"))
        app.cfgPath = std::string(std::getenv("HOME")) + "/.config/ps3waves/config";
    {
        struct stat st;
        app.cfgMtime = stat(app.cfgPath.c_str(), &st) == 0 ? st.st_mtime : 0;
    }
    loadConfig(&app, true);

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    app.display = wl_display_connect(nullptr);
    if (!app.display)
    {
        std::cerr << "could not connect to a Wayland display (is WAYLAND_DISPLAY set?)" << std::endl;
        return 1;
    }
    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &kRegistryListener, &app);
    wl_display_roundtrip(app.display); // bind globals + discover outputs
    wl_display_roundtrip(app.display); // let output listeners deliver geometry

    if (!app.compositor || !app.layerShell)
    {
        std::cerr << "compositor lacks wl_compositor or zwlr_layer_shell_v1 (need a wlroots-like "
                     "compositor such as Hyprland)"
                  << std::endl;
        return 1;
    }
    if (app.outputs.empty())
    {
        std::cerr << "no outputs found" << std::endl;
        return 1;
    }

    // xdg_output gives logical positions/sizes (what Hyprland reports).
    if (app.xdgOutputMgr)
    {
        for (auto &o : app.outputs)
        {
            o->xdgOutput = zxdg_output_manager_v1_get_xdg_output(app.xdgOutputMgr, o->wl);
            zxdg_output_v1_add_listener(o->xdgOutput, &kXdgOutputListener, o.get());
        }
        wl_display_roundtrip(app.display);
    }

    if (!initEgl(&app))
        return 1;

    for (auto &o : app.outputs)
        createLayerSurface(&app, o.get());

    // Print the resulting layout so it can be checked against the real desk.
    {
        auto   geo = geometries(&app);
        Layout L   = computeLayout(geo, app.layoutCfg);
        for (size_t i = 0; i < geo.size(); ++i)
            std::printf("%-9s %dx%d px at (%d,%d), reported %.0fx%.0f mm -> %.1fx%.1f mm at (%.1f,%.1f)\n",
                        geo[i].name.c_str(), geo[i].pixW, geo[i].pixH, geo[i].lx, geo[i].ly, geo[i].mmW, geo[i].mmH,
                        L.rect[i].w(), L.rect[i].h(), L.rect[i].x0 - L.uni.x0, L.rect[i].y0 - L.uni.y0);
        std::printf("desktop %.1fx%.1f mm, camera spans %.1f mm of height, aa: msaa %d ssaa %d\n", L.uni.w(), L.uni.h(),
                    L.refH, scene.tune.msaa, scene.tune.ssaa);
        std::fflush(stdout);
    }

    // Event loop: dispatch Wayland events, then apply the pacing rule.
    while (!g_stop)
    {
        // Draw first, with no read intent held. eglSwapBuffers may wait for a buffer release by
        // reading the display itself; doing that between prepare_read and read_events would wait
        // on our own pending read forever (the wallpaper froze after about a second).
        int timeout = pace(&app);
        if (g_stop)
            break;
        // Then wait for events. Nothing but the poll happens inside the read window.
        while (wl_display_prepare_read(app.display) != 0)
            wl_display_dispatch_pending(app.display);
        if (wl_display_flush(app.display) < 0 && errno != EAGAIN)
        {
            wl_display_cancel_read(app.display);
            break;
        }
        pollfd pfd = {wl_display_get_fd(app.display), POLLIN, 0};
        int    r   = poll(&pfd, 1, timeout);
        if (r > 0 && (pfd.revents & POLLIN))
        {
            if (wl_display_read_events(app.display) < 0)
                break;
        }
        else
            wl_display_cancel_read(app.display);
        if (wl_display_dispatch_pending(app.display) < 0)
            break;
    }

    // Teardown.
    for (auto &o : app.outputs)
    {
        if (o->eglSurf != EGL_NO_SURFACE)
            eglDestroySurface(app.eglDisplay, o->eglSurf);
        if (o->eglWin)
            wl_egl_window_destroy(o->eglWin);
        if (o->layer)
            zwlr_layer_surface_v1_destroy(o->layer);
        if (o->surface)
            wl_surface_destroy(o->surface);
    }
    if (app.eglContext != EGL_NO_CONTEXT)
        eglDestroyContext(app.eglDisplay, app.eglContext);
    if (app.eglDisplay != EGL_NO_DISPLAY)
        eglTerminate(app.eglDisplay);
    wl_display_disconnect(app.display);
    return 0;
}
