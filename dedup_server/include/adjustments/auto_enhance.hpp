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
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <utility>
#include <vector>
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

        // ---- AUTO-2: an Auto that looks at the photograph ----------------
        //
        // `planFor` diagnoses the picture, region by region, and answers
        // each thing it finds with the tool that corrects it: AUTO-1's six
        // whole-picture steps, and Dehaze, Shadows & Highlights and masked
        // lanes for the sky, the skin and the subject. Each step is applied
        // to the working copy and what it was meant to move is measured
        // again; a step that did not help, or that made something else
        // worse, is halved once and then dropped. Every node carries a
        // "note" with the reading that called for it.

        // Coverages (CV_32FC1, 0..1) of the picture's regions, at any size
        // with the picture's shape; empty = not known (no detector).
        struct Regions
        {
            cv::Mat sky, people, subject;
        };
        // What Auto measured, for "What Auto saw", and the straighten it
        // proposes (degrees clockwise; 0 = none).
        struct Insight
        {
            std::vector<std::pair<std::string, double>> readings;
            std::vector<std::string> saw; // the readings as lines of text
            double straighten = 0;
            std::string straighten_note;
            double tilt = 0, tilt_confidence = 0; // as tiltOf gives them
        };
        // The scene kinds that hold for the photograph: any of "sunset",
        // "fog", "night", "snow", "indoor" (SceneKinds::catalogue). They
        // switch steps off or move targets; they never solve a value.
        using Kinds = std::set<std::string>;
        static nlohmann::json planFor(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds,
                                      Insight *insight = nullptr);

        // The readings alone, with no plan made: `insight` as planFor
        // fills it.
        static void diagnose(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds, Insight &insight);
        // The readings of a file as condition values, by path
        // (PictureFacts::readingPaths; a reading the photograph does not
        // have is left out). nullopt when the photograph cannot be read.
        static std::optional<std::map<std::string, double>> readingsFor(const std::string &file_path);

        // The one "Auto" parameter (CAP-1b): every value of `nodes` that
        // is not its tool's default follows it, from the default at 0
        // through the solved value at 1 to half as far again at 1.5,
        // within the tool's limits.
        static constexpr const char *kParameter = "auto";
        static void addParameter(nlohmann::json &nodes);

        // The horizon's tilt: the angle (degrees clockwise) that levels
        // it and how sure that is (0..1). Only a long straight edge with
        // sky above it and none below counts. 0 when there is none.
        static double tiltOf(const cv::Mat &picture_bgr8, const cv::Mat &sky, double *confidence = nullptr);

        // The scene kinds of a file (from its CLIP embedding); unset or
        // failing = none.
        using KindsFor = std::function<Kinds(const std::string &file_path)>;
        static void configureKinds(KindsFor kinds);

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
        // A lens or straighten step Auto put in front of the chain carries
        // this key with the params as Auto wrote them. True while the step
        // still has those values: the next Auto then replaces it.
        static constexpr const char *kGeometryMark = "auto";
        static bool isAutoGeometry(const nlohmann::json &node);

    private:
        static nlohmann::json planned(const cv::Mat &picture_bgr8, double noise, const Regions &regions, const Kinds &kinds,
                                      Insight *insight, bool plan);
    };
}
