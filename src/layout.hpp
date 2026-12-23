/**
 * Multi-monitor layout for the spanning wallpaper: "window into a world".
 *
 * All outputs are placed on one flat plane measured in millimetres (physical panel sizes from
 * wl_output, or corrected in the config). One virtual wave camera looks at that plane; each output
 * is a window onto its own rectangle of the camera's image plane. So the wave is the same physical
 * size on every monitor, a bigger monitor shows more of the world, and a ribbon leaving one panel
 * continues on the next.
 *
 * No GL or Wayland in here (wallpaper.cpp turns a Layout into per-output frusta), so the layout can
 * be tested on its own.
 *
 * Coordinates: millimetres, x to the right, y DOWN like the desktop.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// What the compositor tells us about one output.
struct OutputGeom
{
    std::string name;               // connector, e.g. "DP-1"
    int         lx = 0, ly = 0;     // logical position (px), as Hyprland lays the desktop out
    int         lw = 0, lh = 0;     // logical size (px)
    int         pixW = 0, pixH = 0; // buffer size (px)
    float       mmW = 0, mmH = 0;   // physical size from wl_output (mm); 0 if unknown
};

struct MmRect
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;

    float w() const
    {
        return x1 - x0;
    }

    float h() const
    {
        return y1 - y0;
    }
};

struct OutputOverride
{
    bool  hasSize = false, hasPos = false;
    float w = 0, h = 0;       // corrected physical size (mm)
    float x = 0, y = 0;       // top-left in layout mm, relative to the leftmost output's top-left
    float offX = 0, offY = 0; // extra shift on top of the derived position (bezel gaps), mm
};

// Settings from ~/.config/ps3waves/config (or --config FILE). The file is re-read while the
// wallpaper runs, so edits show up within half a second.
//
//   fit_ribbon = 1               # 1 (default): the ribbon's faded start is off screen left of the first panel,
//                                #    it runs across every panel at full strength and off the right edge, as in
//                                #    the one-monitor build. 0: the largest panel shows exactly the PS3 picture
//   zoom = 1.0                   # wave size; >1 is bigger (the left end stays put, the right shows less)
//   frame_height_mm = 0          # >0: set the wave's design-frame height in mm directly
//   shift_mm = 0 0               # slide the wave over the monitors (+x right, +y down)
//   msaa = 4                     # anti-aliasing samples for the wave layer (0 = off)
//   ssaa = 1                     # supersampling factor on top (2 = 4x the pixels)
//   output DP-1 size_mm = 600 340   # fix a wrong reported size
//   output DP-1 pos_mm = 530 0      # place an output exactly
//   output DP-1 offset_mm = 12 0    # push it by a bezel gap
// Single keys owned by AppConfig (src/config.hpp), not by the layout. LayoutConfig skips them so
// the one config file can hold both without either parser warning about the other's keys. msaa and
// ssaa are deliberately absent: both parsers read them.
inline bool isAppKey(const std::string &k)
{
    static const char *keys[] = {
        "qrc",           "colour",   "color",      "colour_skip",    "color_skip", "colour_blend", "color_blend",
        "fps",           "own_rate", "extend",     "early_sparkles", "boot",       "boot_vel",     "boot_hold",
        "boot_handover", "sparkles", "spark_emit", "loop_snap",      "lat_shift",  "add_off",      "bend_x",
        "shape",         "shading",  "tone",       "spark_hold_x",   "month",      "day",          "hour"};
    for (const char *s : keys)
        if (k == s)
            return true;
    return false;
}

struct LayoutConfig
{
    bool  fitRibbon     = true; // true: the ribbon spans all panels; false: PS3 picture on the largest panel
    float zoom          = 1.0f;
    float frameHeightMm = 0.0f;
    float shiftX = 0.0f, shiftY = 0.0f;
    int   msaa = -1, ssaa = -1; // -1 = not set in the file
    std::map<std::string, OutputOverride> outputs;

    bool load(const std::string &path)
    {
        std::ifstream f(path);
        if (!f)
            return false;
        std::string line;
        int         no   = 0;
        auto        warn = [&](const std::string &m)
        { std::fprintf(stderr, "config %s:%d: %s\n", path.c_str(), no, m.c_str()); };
        while (std::getline(f, line))
        {
            ++no;
            if (size_t hash = line.find('#'); hash != std::string::npos)
                line.resize(hash);
            if (line.find_first_not_of(" \t\r") == std::string::npos)
                continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos)
            {
                warn("expected 'key = value'");
                continue;
            }
            std::istringstream       lhs(line.substr(0, eq)), rhs(line.substr(eq + 1));
            std::vector<std::string> key;
            for (std::string w; lhs >> w;)
                key.push_back(w);
            // Appearance / start-up / pacing keys belong to AppConfig (src/config.hpp); skip them
            // here, including their non-numeric values (e.g. colour = daily), without warning.
            if (key.size() == 1 && isAppKey(key[0]))
                continue;
            std::vector<float> v;
            for (float x; rhs >> x;)
                v.push_back(x);
            if (key.empty() || v.empty())
            {
                warn("missing key or number");
                continue;
            }
            if (key.size() == 1)
            {
                const std::string &k = key[0];
                if (k == "fit_ribbon")
                    fitRibbon = v[0] != 0;
                else if (k == "zoom" && v[0] > 0)
                    zoom = v[0];
                else if (k == "frame_height_mm")
                    frameHeightMm = v[0];
                else if (k == "shift_mm" && v.size() >= 2)
                    shiftX = v[0], shiftY = v[1];
                else if (k == "msaa")
                    msaa = (int)v[0];
                else if (k == "ssaa")
                    ssaa = std::max(1, (int)v[0]);
                else
                    warn("unknown key or bad value '" + k + "'");
            }
            else if (key.size() == 3 && key[0] == "output")
            {
                OutputOverride &o = outputs[key[1]];
                if (key[2] == "size_mm" && v.size() >= 2)
                    o.hasSize = true, o.w = v[0], o.h = v[1];
                else if (key[2] == "pos_mm" && v.size() >= 2)
                    o.hasPos = true, o.x = v[0], o.y = v[1];
                else if (key[2] == "offset_mm" && v.size() >= 2)
                    o.offX = v[0], o.offY = v[1];
                else
                    warn("unknown output key or bad value '" + key[2] + "'");
            }
            else
                warn("cannot parse the key");
        }
        return true;
    }
};

struct Layout
{
    std::vector<MmRect>      rect;           // parallel to the OutputGeom list, desktop-union origin at (0,0)
    MmRect                   uni;            // bounding box of all outputs
    float                    refH = 240.0f;  // height in mm of the wave camera's 53 degree frame
    float                    cx = 0, cy = 0; // centre of that frame in layout mm
    std::vector<std::string> notes;          // guessed sizes and placements worth telling the user
    size_t                   refOutput = 0;  // the panel that shows the PS3 picture 1:1

    // Measured on the real wave in the design camera (53 degree vertical FOV), in frame heights from
    // the frame centre (tools/ribbonprofile.sh): the ribbon's anchored end is at about -1.5 and it
    // fades in until -0.9; it stays at full strength to about +2.2 and fades out by +3.3. A 16:9
    // panel shows -0.89 to +0.89, so on a PS3 the fade-in is just off the left edge and the tail is
    // far off the right edge.
    static constexpr float RIBBON_LEFT = -1.5f, RIBBON_RIGHT = 3.2f;
    // The part of the ribbon that fills the desk in fit_ribbon mode: from where the fade-in ends to
    // where full strength ends. The fade-in lies off screen left, the tail off screen right.
    static constexpr float VIEW_LEFT = -0.9f, VIEW_RIGHT = 2.2f;
};

// wl_output sizes are whole centimetres from EDID, and some monitors report 0 or nonsense. If the
// size is missing or its aspect disagrees with the pixels by more than 15%, assume 96 dpi.
inline void plausibleSize(const OutputGeom &o, float &w, float &h, std::vector<std::string> &notes)
{
    w = o.mmW, h = o.mmH;
    bool ok = w >= 60 && h >= 40 && w <= 3000 && h <= 2000 && o.lw > 0 && o.lh > 0;
    if (ok)
        ok = std::fabs((w / h) / ((float)o.lw / o.lh) - 1.0f) < 0.15f;
    if (!ok)
    {
        w = std::max(1, o.lw) * 25.4f / 96.0f, h = std::max(1, o.lh) * 25.4f / 96.0f;
        char b[240];
        std::snprintf(b, sizeof b,
                      "%s reports %.0fx%.0f mm for %dx%d px; assuming 96 dpi (%.0fx%.0f mm). "
                      "Set 'output %s size_mm = W H' in the config.",
                      o.name.c_str(), o.mmW, o.mmH, o.lw, o.lh, w, h, o.name.c_str());
        notes.push_back(b);
    }
}

inline Layout computeLayout(const std::vector<OutputGeom> &outs, const LayoutConfig &cfg)
{
    Layout       L;
    const size_t n = outs.size();
    L.rect.assign(n, MmRect{});
    if (n == 0)
        return L;

    std::vector<float> w(n), h(n), mmx(n), mmy(n); // size, and mm per logical pixel
    for (size_t i = 0; i < n; ++i)
    {
        plausibleSize(outs[i], w[i], h[i], L.notes);
        if (auto it = cfg.outputs.find(outs[i].name); it != cfg.outputs.end() && it->second.hasSize)
            w[i] = it->second.w, h[i] = it->second.h;
        mmx[i] = w[i] / std::max(1, outs[i].lw), mmy[i] = h[i] / std::max(1, outs[i].lh);
    }

    // Place left to right. An output that touches an already placed one on the logical desktop sits
    // flush against it in millimetres (the pixel offset along the shared edge is converted with the
    // neighbour's mm per pixel). Otherwise it goes by pixel offset from the first output.
    std::vector<size_t> order(n), placed;
    for (size_t i = 0; i < n; ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b)
              { return outs[a].lx != outs[b].lx ? outs[a].lx < outs[b].lx : outs[a].ly < outs[b].ly; });
    auto overlap = [](int a0, int a1, int b0, int b1) { return a0 < b1 && b0 < a1; };
    for (size_t i : order)
    {
        const OutputGeom &o = outs[i];
        float             x = 0, y = 0;
        auto              ov = cfg.outputs.find(o.name);
        if (ov != cfg.outputs.end() && ov->second.hasPos)
            x = ov->second.x, y = ov->second.y;
        else if (!placed.empty())
        {
            bool done = false;
            for (size_t j : placed)
            {
                const OutputGeom &p          = outs[j];
                const MmRect     &q          = L.rect[j];
                bool              sideBySide = overlap(p.ly, p.ly + p.lh, o.ly, o.ly + o.lh);
                bool              stacked    = overlap(p.lx, p.lx + p.lw, o.lx, o.lx + o.lw);
                if (sideBySide && std::abs(p.lx + p.lw - o.lx) <= 1)
                    x = q.x1, y = q.y0 + (o.ly - p.ly) * mmy[j], done = true;
                else if (sideBySide && std::abs(o.lx + o.lw - p.lx) <= 1)
                    x = q.x0 - w[i], y = q.y0 + (o.ly - p.ly) * mmy[j], done = true;
                else if (stacked && std::abs(p.ly + p.lh - o.ly) <= 1)
                    y = q.y1, x = q.x0 + (o.lx - p.lx) * mmx[j], done = true;
                else if (stacked && std::abs(o.ly + o.lh - p.ly) <= 1)
                    y = q.y0 - h[i], x = q.x0 + (o.lx - p.lx) * mmx[j], done = true;
                if (done)
                    break;
            }
            if (!done)
            {
                size_t j = placed[0];
                x        = L.rect[j].x0 + (o.lx - outs[j].lx) * mmx[j];
                y        = L.rect[j].y0 + (o.ly - outs[j].ly) * mmy[j];
                L.notes.push_back(o.name + " does not touch another output; placed by pixel offset from " +
                                  outs[j].name + ". Set 'output " + o.name + " pos_mm = X Y' to place it.");
            }
        }
        if (ov != cfg.outputs.end())
            x += ov->second.offX, y += ov->second.offY;
        L.rect[i] = MmRect{x, y, x + w[i], y + h[i]};
        placed.push_back(i);
    }

    // Move everything so the union's top-left is (0,0).
    L.uni = MmRect{1e9f, 1e9f, -1e9f, -1e9f};
    for (const MmRect &r : L.rect)
        L.uni.x0 = std::min(L.uni.x0, r.x0), L.uni.y0 = std::min(L.uni.y0, r.y0), L.uni.x1 = std::max(L.uni.x1, r.x1),
        L.uni.y1 = std::max(L.uni.y1, r.y1);
    for (MmRect &r : L.rect)
        r.x0 -= L.uni.x0, r.x1 -= L.uni.x0, r.y0 -= L.uni.y0, r.y1 -= L.uni.y0;
    L.uni = MmRect{0, 0, L.uni.w(), L.uni.h()};

    size_t ref = 0; // the largest panel by area
    for (size_t i = 1; i < n; ++i)
        if (L.rect[i].w() * L.rect[i].h() > L.rect[ref].w() * L.rect[ref].h())
            ref = i;
    const MmRect &rr = L.rect[ref];
    if (cfg.fitRibbon)
    {
        // Span the ribbon across the whole desk: its faded start sits off screen left of the first
        // panel and it runs off the right edge of the last at full strength, as on a single screen.
        // The wave's vertical scale comes from the desk HEIGHT (so a 53 degree FOV fills the desk top
        // to bottom with the wave's own aspect), NOT the desk width -- driving it from the width
        // flattened the wave on desks much wider than one 16:9 panel. The desk left edge still sits at
        // VIEW_LEFT, so the wave flows left to right across every panel; a desk wider than the ribbon's
        // design span shows more of the wave past VIEW_RIGHT, which `extend` continues (see Tuning).
        L.refH = cfg.frameHeightMm > 0 ? cfg.frameHeightMm : L.uni.h();
        L.refH *= cfg.zoom;
        L.cx = -Layout::VIEW_LEFT * L.refH + cfg.shiftX; // the desk's left edge sits at VIEW_LEFT
        L.cy = L.uni.h() * 0.5f + cfg.shiftY;            // vertically centred
    }
    else
    {
        // The largest panel shows what a PS3 shows (on a 16:9 panel this equals dev mode full
        // screen); the others are windows onto the world around it. Only the middle of the ribbon is
        // in that picture, so the ribbon begins part-way across the panel to its left.
        L.refH = cfg.frameHeightMm > 0 ? cfg.frameHeightMm : rr.h();
        L.refH *= cfg.zoom;
        // cx, cy is where the design frame's centre sits on the panels, so +x slides the wave right.
        L.cx = (rr.x0 + rr.x1) * 0.5f + cfg.shiftX;
        L.cy = (rr.y0 + rr.y1) * 0.5f + cfg.shiftY;
    }
    L.refOutput = ref;
    return L;
}
