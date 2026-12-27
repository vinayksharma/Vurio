#pragma once

// CAP-1a (docs/todo_pipeline_spec.md §4.1): the values a condition can read
// that cost more than the scene signals do: a sharpness estimate (a decode
// of about 2000 px) and what is in the picture (a detector run each). They
// are measured for a photograph only when a condition reads them, once, and
// remembered while the server runs.

#include "adjustments/frame.hpp"
#include <functional>
#include <map>
#include <mutex>
#include <opencv2/core.hpp>
#include <optional>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments
{
    struct PictureFacts
    {
        // The condition paths served here.
        static constexpr const char *kSharpness = "scene.sharpness";
        static constexpr const char *kSky = "content.sky";
        static constexpr const char *kPeople = "content.people";
        static constexpr const char *kSubject = "content.subject";
        static const std::vector<std::string> &paths();
        static bool isCostly(const std::string &path);

        // ----- sharpness -----
        // Measured on the picture's luma with its long side at most
        // kSharpnessSide (reduced by area averaging when larger).
        static constexpr int kSharpnessSide = 2048;
        static constexpr double kFineSigma = 0.8;   // pixels
        static constexpr double kCoarseSigma = 3.0; // pixels
        static constexpr int kTilesAcross = 8;      // along the long side
        static constexpr double kMinEdge = 1.0;     // 8-bit levels per pixel, at the coarse scale
        static constexpr double kEdgeShare = 0.01;  // of a tile's pixels: its strongest edges
        static constexpr double kSharpestShare = 0.10; // of the tiles: the sharpest part of the picture

        // How wide the picture's sharpest edges are: the standard deviation,
        // in pixels at kSharpnessSide, of the blur that would turn an ideal
        // step into them. nullopt when the picture has no edges to measure
        // (a black frame, an even sky).
        //
        //   G_f, G_c: the gradient magnitude (Sobel 3×3 over 8) of the 8-bit
        //     luma (Rec. 601) smoothed by a Gaussian of sigma 0.8 and of 3.
        //   The picture is cut into square tiles of side max(32, long/8). In
        //     a tile, E is the pixels whose G_c is at or above the tile's
        //     99th percentile (its strongest edges; a wider share takes in
        //     pixels beside an edge and reads a lone sharp edge as soft); a
        //     tile where that percentile is under 1 level per pixel has no
        //     edges and is left out.
        //   R = mean of G_f over E / mean of G_c over E. For a step blurred
        //     by sigma w both gradients peak at the edge, at heights in the
        //     ratio sqrt((w² + 3²)/(w² + 0.8²)), so
        //     w = sqrt((3² − R²·0.8²)/(R² − 1)), 0 when that is negative.
        //   The picture's width is the 10th percentile of its tiles' w (the
        //     sharpest tenth: what is in focus), times 2048/long for a
        //     picture smaller than 2048.
        //   The measuring adds about a pixel of its own: an ideal step reads
        //     as 0.9 to 1.0, a step blurred by sigma s as sqrt(s² + 1).
        //
        // Reading the edges where the coarse gradient is strong keeps noise
        // out: noise has no coarse edges.
        static std::optional<double> edgeWidth(const cv::Mat &bgr8);
        // 0..1: (4 − width)/3, clamped. 1 at one pixel or less, 0 at four
        // or more. Above about 0.7 is a sharp picture; under 0.5 a soft one.
        static std::optional<double> sharpness(const cv::Mat &bgr8);
        static double sharpnessOf(double edge_width);

        // ----- content -----
        // The detectors answer on a copy with its long side at most
        // kContentSide.
        static constexpr int kContentSide = 512;
        // Sky and people are the prompt model's answer (CLIPSeg) to these
        // words; a pixel counts when the answer there is at or above the
        // coverage. The subject is the platform's subject detector's (its
        // answer is all or nothing per pixel). Tried on 120 photographs,
        // 2026-12-27 (docs/todo_pipeline_spec.md §4.1).
        static constexpr const char *kSkyPrompt = "the sky"; // MaskService::kSkyPrompt
        static constexpr const char *kPeoplePrompt = "a person";
        static constexpr double kSkyCoverage = 0.5;
        static constexpr double kPeopleCoverage = 0.3;
        static constexpr double kSubjectCoverage = 0.5;
        // The share of a coverage (CV_32FC1, 0..1) at or above `threshold`.
        static double share(const cv::Mat &coverage, double threshold);
    };

    // The costly values per file. Each is measured the first time it is
    // asked for and remembered, also when the answer is "none" (a black
    // frame has no sharpness). As with the signals, nothing measured on a
    // stand-in base is kept.
    class FactService
    {
    public:
        using BaseLoader = std::function<cv::Mat(const std::string &file_path, int max_side, Size &base_full)>;
        using Provisional = std::function<bool(const std::string &file_path)>;
        // One value of one photograph from its base (BGR8). nullopt: no
        // answer for this picture.
        using Measure = std::function<std::optional<double>(const cv::Mat &base_bgr8)>;
        struct Source
        {
            int max_side = 0; // the base the measure wants
            Measure measure;
        };

        static FactService &instance();

        // `sources`: by condition path. A path with no source is never
        // answered (the build or the machine cannot measure it).
        void configure(BaseLoader loader, std::map<std::string, Source> sources, Provisional provisional = nullptr);
        void reset();

        // The values among `wanted` that this photograph has.
        std::map<std::string, double> forFile(const std::string &file_path, const std::vector<std::string> &wanted);
        void forget(const std::string &file_path);
        // How many measurements have been made (not served from memory).
        int measured() const;

    private:
        static constexpr size_t kCacheEntries = 2048;
        mutable std::mutex mutex_;
        BaseLoader loader_;
        Provisional provisional_;
        std::map<std::string, Source> sources_;
        std::map<std::string, std::map<std::string, std::optional<double>>> cache_;
        int measured_ = 0;
    };
}
