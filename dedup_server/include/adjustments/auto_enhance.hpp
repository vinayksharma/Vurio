#pragma once

// AUTO-1: one-click enhance. The server looks at the photo as it is now —
// its chain rendered, minus whatever Auto added before — and writes the
// chain of ordinary tools that corrects what it measures: noise, a colour
// cast, black and white points and midtones, flat contrast, weak or heavy
// colour, softness. Noise is judged as it will look after the tone steps
// (brightening a dark picture brings its grain up) and removed before them. Each step is applied to the working copy before the next
// one is measured, so a later step corrects what is left, not what was
// there at the start. A step the photo does not need is left out.
//
// The result is plain nodes carrying one group named "Auto" (the client
// shows it as a single row, like an applied recipe). Running Auto again
// replaces that group in place. Geometry is never touched.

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
        static nlohmann::json plan(const cv::Mat &picture_bgr8, double noise);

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
