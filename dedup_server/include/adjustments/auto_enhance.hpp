#pragma once

// AUTO-1: one-click enhance. The server looks at the photo as it is now —
// its chain rendered, minus whatever Auto added before — and writes the
// chain of ordinary tools that corrects what it measures: noise, a colour
// cast, black and white points and midtones, flat contrast, weak or heavy
// colour, softness. Noise is judged as it will look after the tone steps
// (brightening a dark picture brings its grain up) and removed before them.
// Each step is applied to the working copy before the next one is measured,
// so a later step corrects what is left, not what was there at the start.
// A step the photo does not need is left out.
//
// The result is plain nodes carrying one group named "Auto" (the client
// shows it as a single row, like an applied recipe). Running Auto again
// replaces that group in place. Geometry is never touched.
//
// On a chain that already has edits (tried on the packaged recipes over
// real photographs, 2026-12-27, where Auto took the warmth out of "Warm
// vignette" and lifted the night out of "Cine Tungsten 800"):
//  - Auto corrects the picture that reaches its place in the chain. A new
//    Auto row goes at the end, so that is the photo as it looks now; one
//    that is replaced stays where it is and is measured there, and what
//    the user put after it stays on top of it, unmeasured.
//  - What the chain sets on purpose before that place is not a fault to
//    correct. A step is left out when a step of its kind is already there:
//    no white balance after a colour step, no levels or contrast after a
//    tone step, no saturation after a colour-strength step, no denoise
//    after denoise or grain, no sharpen after sharpen, blur or grain. Steps
//    inside a split's lanes do not count: they are local.
//
// The thresholds were tuned on the owner's exported photographs and RAW
// files; scripts/trial_tools/auto_report.py and the AutoEnhanceCorpus
// report in tests/unit/test_auto_enhance.cpp show what they do to a set.

#include "adjustments/adjustment_store.hpp"
#include "adjustments/frame.hpp"
#include <functional>
#include <nlohmann/json.hpp>
#include <string>

namespace MediaDedup::Adjustments
{
    class AutoEnhance
    {
    public:
        static constexpr const char *kGroupName = "Auto";
        // The group's id starts with this: how a later run finds its own nodes.
        static constexpr const char *kGroupIdPrefix = "auto-";
        static constexpr int kMeasureSide = 512;

        // The nodes for `picture` (8-bit BGR, the photo as it looks now).
        // `noise` is the scene's noise signal in [0,1], negative when
        // unknown. Nodes have a tool and params only; empty when nothing
        // needs correcting.
        // `already`: the kinds of step the chain has set before Auto's
        // place, which Auto then leaves alone.
        struct Already
        {
            bool colour = false;     // white balance, filters, mixers, grading, monochrome
            bool tone = false;       // exposure, levels, curves, contrast, gamma, dehaze
            bool saturation = false; // saturation, the colour mixer, monochrome
            bool noise = false;      // denoise, grain
            bool sharpness = false;  // sharpen, clarity, blur, grain
        };
        static nlohmann::json plan(const cv::Mat &picture_bgr8, double noise, const Already &already);
        static nlohmann::json plan(const cv::Mat &picture_bgr8, double noise) { return plan(picture_bgr8, noise, Already()); }

        // What the top-level, switched-on steps of `chain` set.
        static Already alreadySetBy(const nlohmann::json &chain);

        // Decoded base of a file no larger than `max_side`.
        using BaseLoader = std::function<cv::Mat(const std::string &file_path, int max_side, Size &base_full)>;
        // Called with the file before its base is loaded: makes the base
        // the loader returns the picture the chain will be applied to (a
        // RAW developed from its sensor data, not its stand-in preview).
        using Prepare = std::function<void(const std::string &file_path)>;
        static void configure(BaseLoader loader, Prepare prepare = nullptr);

        // Plan for the file and commit: the Auto group replaces the one
        // already in the chain (same position), or goes at the end.
        static AdjustmentStore::CommitResult apply(const std::string &file_path);

        static bool isAutoNode(const nlohmann::json &node);
    };
}
