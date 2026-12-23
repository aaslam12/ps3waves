/**
 * User config file for ps3waves: ~/.config/ps3waves/config (or --config FILE).
 *
 * One place parses the file for both front-ends. The window (src/main.cpp) loads it once at start;
 * the wallpaper (src/wallpaper.cpp) also re-reads it while running (live edits show up within half
 * a second). Precedence is: built-in defaults < config file < command-line flags, so a flag always
 * wins over the file and the file always wins over the defaults.
 *
 * The file holds every user-facing option. Layout keys (fit_ribbon, zoom, output ...) live in
 * LayoutConfig (src/layout.hpp) and are parsed there; this header carries the appearance, start-up
 * and wallpaper-pacing options into a Tuning plus a few clock/path overrides. The same key names,
 * minus the leading dashes and with '-' written as '_', match the command-line flags:
 *
 *   qrc = /path/to/lines.qrc        firmware resource file (overrides the default lookup)
 *   colour = daily                  original | daily | daily-gradient | daily-flat | 1-12
 *   colour_skip = 10,11             month palettes left out of daily and original (or "none")
 *   colour_blend = 0.5              fixed blend 0..1, or HH:MM, toward the next palette
 *   fps = 60                        wallpaper frame cap (0 = the monitors' rate)
 *   own_rate = 0                    1: each monitor at its own refresh rate (default: lock step)
 *   extend = 0.6                    continue the wave past its ends, in sheet lengths
 *   early_sparkles = 0              1: show the start-up sparkles from the first frame
 *   boot = 1                        1: play the PS3 cold-boot intro
 *   boot_vel = 5.5                  start-up sparkle burst speed scale
 *   boot_hold = 1.6                 cold-boot: seconds of coldboot1 before coldboot2 blends in
 *   boot_handover = 6.0             cold-boot: seconds until the clock schedule takes over
 *   sparkles = 1                    1: firmware particle sim; 0: old point approximation
 *   msaa = 4                        anti-aliasing samples for the wave layer (0 = off)
 *   ssaa = 1                        supersampling factor on top (2 = 4x the pixels)
 *   month = 7                       override the clock (1-12); omit to follow real time
 *   day = 15                        override the clock (1-31)
 *   hour = 13.5                     override the clock (0-24, fractional)
 *   # accuracy toggles that restore older behaviour:
 *   lat_shift = 0.048               add_off = 1   spark_emit = 1   bend_x = 1
 *   shape = 1   shading = 1   tone = 1
 */
#pragma once

#include "scene.hpp"

#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

// Parsed appearance / start-up / pacing options, plus the clock and firmware-path overrides that
// are not part of Tuning. Fields flagged "set*" record whether the file actually gave a value, so
// the front-ends can tell "use the clock / default" apart from an explicit setting.
struct AppConfig
{
    bool loaded = false;

    std::string qrc;
    bool        setQrc = false;

    int   month    = -1;
    bool  setMonth = false;
    int   day      = -1;
    bool  setDay   = false;
    float hour     = -1.0f;
    bool  setHour  = false;

    bool  ownRate    = false;
    bool  setOwnRate = false;
    float fps        = 0.0f;
    bool  setFps     = false;

    bool setBoot = false; // whether `boot` was given (the front-ends default it by mode)

    // Keys given as command-line flags (flagKey names): load() leaves these alone, so the flag wins.
    std::set<std::string> flagKeys;

    // The config key of a command-line flag: no leading dashes, '-' as '_', British spelling.
    static std::string flagKey(const std::string &flag)
    {
        std::string k = flag.substr(flag.find_first_not_of('-'));
        for (char &c : k)
            if (c == '-')
                c = '_';
        return k.compare(0, 5, "color") == 0 ? "colour" + k.substr(5) : k;
    }

    bool setColour = false; // whether `colour` was given (wallpaper uses this to keep its daily default)

    // --colour semantics, matching main.cpp. Call to set the three Tuning colour fields.
    static void applyColour(const std::string &v, Tuning &t)
    {
        t.colour         = v == "daily" || v == "daily-gradient" || v == "daily-flat" ? -1
                           : v == "original"                                          ? 0
                                                                                      : std::atoi(v.c_str());
        t.colourFlat     = v == "daily-flat";
        t.colourGradient = v == "daily-gradient";
    }

    // --colour-blend semantics: a plain 0..1 number, or a time of day HH:MM.
    static float parseBlend(const std::string &v)
    {
        size_t c = v.find(':');
        if (c == std::string::npos)
            return (float)std::atof(v.c_str());
        return ((float)std::atof(v.substr(0, c).c_str()) + (float)std::atof(v.substr(c + 1).c_str()) / 60.0f) / 24.0f;
    }

    // --colour-skip semantics: comma-separated months, or "none".
    static unsigned parseSkip(const std::string &v)
    {
        unsigned mask = 0;
        for (size_t i = 0; i < v.size();)
        {
            size_t j = v.find(',', i);
            int    m = std::atoi(v.substr(i, j == std::string::npos ? std::string::npos : j - i).c_str());
            if (m >= 1 && m <= 12)
                mask |= 1u << m;
            if (j == std::string::npos)
                break;
            i = j + 1;
        }
        return mask;
    }

    // Read the file, filling this struct and the appearance/start-up fields of `t`. Unknown keys and
    // the layout keys (handled by LayoutConfig) are ignored here. Returns false if the file is absent.
    bool load(const std::string &path, Tuning &t)
    {
        std::ifstream f(path);
        if (!f)
            return false;
        loaded = true;
        std::string line;
        while (std::getline(f, line))
        {
            if (size_t hash = line.find('#'); hash != std::string::npos)
                line.resize(hash);
            size_t eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string key = trim(line.substr(0, eq));
            std::string val = trim(line.substr(eq + 1));
            if (key.empty() || val.empty() || flagKeys.count(flagKey(key)))
                continue;
            apply(key, val, t);
        }
        return true;
    }

  private:
    static std::string trim(std::string s)
    {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos)
            return "";
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    void apply(const std::string &k, const std::string &v, Tuning &t)
    {
        auto f = [&] { return (float)std::atof(v.c_str()); };
        auto i = [&] { return std::atoi(v.c_str()); };
        if (k == "qrc")
            qrc = v, setQrc = true;
        else if (k == "colour" || k == "color")
            applyColour(v, t), setColour = true;
        else if (k == "colour_skip" || k == "color_skip")
            t.colourSkip = parseSkip(v);
        else if (k == "colour_blend" || k == "color_blend")
            t.colourBlend = parseBlend(v);
        else if (k == "fps")
            fps = f(), setFps = true;
        else if (k == "own_rate")
            ownRate = i() != 0, setOwnRate = true;
        else if (k == "extend")
            t.extend = f();
        else if (k == "spark_hold_x")
            t.sparkHoldX = f();
        else if (k == "early_sparkles")
            t.earlySparkles = i();
        else if (k == "boot")
            t.boot = i(), setBoot = true;
        else if (k == "boot_vel")
            t.bootVelK = f();
        else if (k == "boot_hold")
            t.bootHold = f();
        else if (k == "boot_handover")
            t.bootHandover = f();
        else if (k == "sparkles")
            t.sparkles = i();
        else if (k == "spark_emit")
            t.sparkEmit = i();
        else if (k == "loop_snap")
            t.loopSnap = i();
        else if (k == "lat_shift")
            t.latShift = f();
        else if (k == "add_off")
            t.addOff = f();
        else if (k == "bend_x")
            t.bendX = i();
        else if (k == "shape")
            t.shape = i();
        else if (k == "shading")
            t.fwShade = i();
        else if (k == "tone")
            t.fwTone = i();
        else if (k == "month")
            month = i(), setMonth = true;
        else if (k == "day")
            day = i(), setDay = true;
        else if (k == "hour")
            hour = f(), setHour = true;
        else if (k == "msaa")
            t.msaa = i(); // window mode reads it here; the wallpaper re-reads it via LayoutConfig
        else if (k == "ssaa")
            t.ssaa = i() < 1 ? 1 : i();
        // Layout keys (fit_ribbon, zoom, frame_height_mm, shift_mm, output ...) are parsed by
        // LayoutConfig in the wallpaper backend and ignored here.
    }
};
