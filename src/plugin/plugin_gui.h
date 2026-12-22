#pragma once

// The plugin's own window (CLAP clap.gui; the VST3 gets the same one through clap-wrapper).
// Main thread only. It knows the plugin through GuiLink, so it never touches the engine directly.

#include "core/guitar_types.h"
#include "core/string_vis.h"

#include <cstdint>
#include <memory>
#include <string>

namespace pg::plugin {

// Written by the audio thread ~60 times a second while the window is open
struct GuiVis {
    StringVisSnapshot strings;
    double energy[kMaxStrings]{}; // per course
};

class GuiLink {
public:
    virtual ~GuiLink() = default;
    // Parameters. A change is begin, any number of set, end (one undo step / automation touch).
    virtual double param(int id) const = 0;
    virtual void beginEdit(int id) = 0;
    virtual void setParam(int id, double v) = 0;
    virtual void endEdit(int id) = 0;
    virtual std::string paramText(int id, double v) const = 0;
    // Strings clicked in the window
    virtual void pluck(int course, int fret, double velocity) = 0;
    virtual void releaseString(int course) = 0;
    virtual int openNote(int course) const = 0; // MIDI note of the open string, with the loaded setup's tuning
    // Setup files (the app's presets) and the acoustic body IR. UTF-8 paths; an error text on failure.
    virtual bool loadSetup(const std::string& path, std::string& err) = 0;
    virtual bool saveSetup(const std::string& path, std::string& err) = 0;
    virtual std::string setupName() const = 0; // empty = the instrument's own strings and tuning
    virtual bool loadIr(const std::string& path, std::string& err) = 0;
    virtual void clearIr() = 0;
    virtual std::string irName() const = 0;    // empty = none
    // Live data
    virtual const GuiVis& vis(bool& fresh) = 0;
    virtual void takePeaks(double& left, double& right, double& di) = 0; // since the last call, 1 = full scale
};

class PluginGui {
public:
    explicit PluginGui(GuiLink& link);
    ~PluginGui();
    PluginGui(const PluginGui&) = delete;
    PluginGui& operator=(const PluginGui&) = delete;

    void setScale(double scale);
    void size(uint32_t& w, uint32_t& h) const;
    static void adjustSize(uint32_t& w, uint32_t& h); // nearest size with the window's proportions
    void setSize(uint32_t w, uint32_t h);
    bool setParent(void* hwnd);
    void show(bool on);
    static constexpr uint32_t kBaseW = 1120, kBaseH = 540;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

} // namespace pg::plugin
