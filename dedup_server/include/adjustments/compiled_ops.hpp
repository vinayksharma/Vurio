#pragma once

#include "adjustments/frame.hpp"
#include <functional>
#include <memory>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

// PIPE-COMPILE-1 §3 and §5: what a row of colour steps is compiled to.
//
// A tool that changes a pixel from that pixel alone does not touch the
// picture itself: it *lowers* to primitive operations (`Op`). The engine
// gathers the ops of neighbouring nodes into a run, removes what changes
// nothing, merges what can be merged (two matrices are one matrix, two
// curves one curve) and executes what is left strip by strip on every
// core. Preview and export run the same ops: there is no approximation.
namespace MediaDedup::Adjustments
{
    class AdjustmentTool;
    class ToolState;

    struct Op
    {
        enum class Kind
        {
            Matrix,    // out = M·in + o, on linear values
            EncAffine, // per channel E(out) = a·E(in) + b
            EncCurve,  // per channel E(out) = f(clip01(E(in))), f a table read with linear interpolation
            Kernel     // a named per-pixel function that is not separable; never merged
        };
        using Table = std::shared_ptr<const std::vector<float>>;

        Kind kind = Kind::Matrix;
        // Matrix: rows and columns in the frame's B, G, R order.
        double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        double o[3] = {0, 0, 0};
        // EncAffine: per channel, B, G, R.
        double a[3] = {1, 1, 1};
        double b[3] = {0, 0, 0};
        // EncCurve: kCurveSize samples over 0..1 per channel (B, G, R); the
        // three may be one table.
        Table curve[3];
        // Kernel: works in place on a strip of CV_32FC3 pixels that the
        // executor has brought to `kernel_domain`. `kernel_key` names the
        // function and every parameter it closes over.
        std::string kernel_key;
        Frame::Domain kernel_domain = Frame::Domain::Encoded;
        std::function<void(cv::Mat &)> kernel;

        // The domain the op's input must be in, and its output is in.
        Frame::Domain domain() const;

        // A 3×3 given the way tools write them: rows and columns R, G, B.
        static Op matrixRgb(const double rgb[3][3]);
        // A gain per channel.
        static Op gains(double r, double g, double b);
        static Op affine(double a, double b);
        // One function of the encoded value for every channel, or one each.
        static Op curveOf(const std::function<double(double)> &f);
        static Op curvesOf(const std::function<double(double)> &blue, const std::function<double(double)> &green,
                           const std::function<double(double)> &red);
    };

    namespace Compiled
    {
        constexpr int kCurveSize = 4097;

        // A node's ops: the tool's own, with the node's strength and blend
        // folded in. False when the tool does not lower (a spatial or
        // geometry tool); `out` is then untouched. True with nothing
        // appended when the node changes no pixel.
        bool lowerNode(const AdjustmentTool &tool, const ToolState &state, const std::string &blend, double strength,
                       std::vector<Op> &out);

        // §5, passes 1 and 2: drop what changes nothing within 1e-9, merge
        // neighbours until nothing merges.
        void optimise(std::vector<Op> &ops);

        // Run the ops over `pixels` in place, on the calling thread.
        // `domain` is what the pixels are on entry and is updated to what
        // they are on return: a conversion happens only when the next op
        // needs the other domain (§5, pass 3), and the result is left in
        // the last op's domain.
        void execute(const std::vector<Op> &ops, cv::Mat &pixels, Frame::Domain &domain);

        // The same over a frame, strip by strip on every core.
        void run(const std::vector<Op> &ops, Frame &frame);

        // §5, pass 3 carried to its end: what `execute` does with a list
        // of ops, worked out once. Between two matrices, "to encoded,
        // the affines and curves, back to linear" is one function of one
        // channel's value, so it is tabulated once and read once a value
        // (over the root of a linear value, as E itself is) where it was
        // two transfer functions and the ops between them. Outside the
        // tables' range the exact functions are used.
        struct Program;
        std::shared_ptr<const Program> program(const std::vector<Op> &ops, Frame::Domain entering);
        // The same, ending in the domain asked for (a lane is merged on
        // linear values: its closing "back to linear" is folded in too).
        std::shared_ptr<const Program> program(const std::vector<Op> &ops, Frame::Domain entering, Frame::Domain leaving);
        // In place on a strip that is in the program's entering domain;
        // what comes out is in `leaving(program)`.
        void execute(const Program &program, cv::Mat &pixels);
        Frame::Domain leaving(const Program &program);

        // §6: what the ops do, as text to hash. Doubles are rounded to 12
        // significant digits, so "0.0" and "0" and a default left out are
        // one key. Empty for no ops.
        std::string key(const std::vector<Op> &ops);

        // `AdjustmentTool::apply` of a tool that lowers.
        void apply(const AdjustmentTool &tool, const ToolState &state, Frame &io);

        // Tests only: each pass can be turned off to hold "same picture
        // with the pass on and off".
        struct Passes
        {
            bool identity = true;
            bool merge = true;
            bool group = true;
            bool fuse = true; // the per-channel tables of `Program`
        };
        Passes &passesForTests();
    }
}
