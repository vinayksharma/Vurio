#pragma once

// CHAIN-1 (docs/todo_tool_chain.md §5): the one place pixels are produced
// for an edited image. Decoding stays in the existing paths (OpenCV for
// JPEG/PNG, the magick subprocess and LibRaw for everything else); the
// engine takes decoded pixels, brings them to the working size, runs the
// plan and encodes. Thumbnails, the viewer's full-size render, every live
// preview frame and (CHAIN-6) exports go through here.

#include "adjustments/engine_epoch.hpp"
#include "adjustments/frame.hpp"
#include "adjustments/render_plan.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments
{
    namespace ChainEngine
    {
        // 8-bit BGR (as cv::imread/imdecode produce) → float frame.
        // PIPE-COMPILE-1 §2: the frame is in linear light (`Linear`) unless
        // the caller asks for the encoded values as they are.
        Frame fromBgr8(const cv::Mat &bgr8, Frame::Domain domain = Frame::Domain::Linear);


        // The sRGB transfer function E (linear to encoded) and its inverse
        // L, extended to all reals as odd functions: E(-x) = -E(x). In
        // place on a CV_32F picture of any channel count, on all cores.
        // Within 1e-5 (encoded units) of the exact functions over
        // -0.5..4 linear.
        void toEncoded(cv::Mat &pixels);
        void toLinear(cv::Mat &pixels);
        // The exact functions, one value (tests, tables, small jobs).
        double encodeValue(double linear);
        double linearValue(double encoded);
        // The same functions as toEncoded and toLinear apply them (read
        // from their tables), one value: for whoever builds a table of
        // its own from them.
        float encodeFast(float linear);
        float linearFast(float encoded);
        // The grid E's table is read on: sample i of kTransferSamples + 1
        // is E((i·kTransferMaxRoot/kTransferSamples)²), so a table over
        // the root of a linear value has no steep start.
        constexpr int kTransferSamples = 8192;
        constexpr float kTransferMaxRoot = 2.0f; // linear values up to 4
        constexpr float kTransferMaxEncoded = 2.5f;
        // PIPE-COMPILE-1 §2, the finite guard: a value that is not finite
        // becomes 0 and values are held to -16..+64 linear (the same
        // bounds through E for an encoded frame). Against runaway numbers,
        // not part of any look. Returns how many values it changed when
        // `count` is set (tests); the render path does not count.
        size_t guard(Frame &frame, bool count = false);
        // How many values the guard has changed since the process
        // started, in every render (tests: it should not move on a
        // photograph).
        size_t guardHits();
        constexpr float kGuardLow = -16.0f, kGuardHigh = 64.0f;
        // Tests only: with `false`, fromBgr8 hands over encoded values
        // whatever it is asked for, which is the engine as it was before
        // PIPE-COMPILE-1 (the reference the first steps are held to).
        void setLinearInputForTests(bool linear);
        // Converts the frame's pixels when it is in the other domain.
        void ensure(Frame &frame, Frame::Domain domain);
        // Float frame → 8-bit BGR (rounded, clamped).
        cv::Mat toBgr8(const Frame &frame);
        // The same as four bytes a pixel (B, G, R, 255), which is what a
        // screen takes: one pass from the float frame, on all cores.
        cv::Mat toBgrx8(const Frame &frame);

        // Decode a file the way the viewer sees it: EXIF orientation applied,
        // colour, optional reduced decode when the base is far larger than
        // `max_side` (libjpeg scaled decode). Empty on failure. Only for
        // formats OpenCV reads reliably (JPEG, PNG; TIFF without EXIF
        // orientation); the callers route other formats through magick.
        cv::Mat decodeBgr8(const std::string &path, int max_side = 0);
        cv::Mat decodeBgr8(const std::vector<uint8_t> &encoded);

        // Working size (§5.3): the scale that brings `base` to the smallest
        // size whose rendered output still reaches `target` on its longest
        // side. 1.0 when target <= 0 (native) or the base is small already.
        double workingScale(const RenderPlan &plan, Size base, int target);

        // Resize a frame by `scale` (INTER_AREA down, INTER_LINEAR up); a
        // scale of 1 returns the frame untouched.
        void scaleFrame(Frame &frame, double scale);

        // Fit a frame so its longest side is <= max_side (never enlarges).
        void fitFrame(Frame &frame, int max_side);

        // Gaussian blur of a float frame. Wide radii run on a downsampled
        // pyramid level and are upsampled back (docs §5.4: the one outlier
        // in the per-node budget), which is visually identical for soft
        // radii and bounds the cost.
        cv::Mat gaussianBlur(const cv::Mat &pixels, double sigma_px);

        // JPEG-encode a frame. Empty vector on failure.
        std::vector<uint8_t> encodeJpeg(const Frame &frame, int quality);

        // One-shot: decoded base → plan at the working size for `target` →
        // JPEG. `target` <= 0 renders at the base's own resolution. Returns
        // false (and logs) when the base is empty or encoding fails.
        bool renderToJpeg(const cv::Mat &base_bgr8, const RenderPlan &plan, int target, int quality,
                          std::vector<uint8_t> &jpeg_out, int *out_width = nullptr, int *out_height = nullptr,
                          const RenderPlan::RenderOptions &options = RenderPlan::RenderOptions());
    }
}
