#include "adjustments/compiled_ops.hpp"
#include "adjustments/adjustment_tool.hpp"
#include "adjustments/blend.hpp"
#include "adjustments/chain_engine.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace MediaDedup::Adjustments
{
    namespace
    {
        constexpr double kNothing = 1e-9;
        const float kLast = static_cast<float>(Compiled::kCurveSize - 1);

        Op::Table tableOf(const std::function<double(double)> &f)
        {
            auto t = std::make_shared<std::vector<float>>(Compiled::kCurveSize);
            for (int i = 0; i < Compiled::kCurveSize; ++i)
                (*t)[static_cast<size_t>(i)] = static_cast<float>(f(static_cast<double>(i) / (Compiled::kCurveSize - 1)));
            return t;
        }

        // The table at an encoded value: the input is clipped to 0..1 (a
        // value that is not a number reads as 0).
        inline float read(const float *t, float v)
        {
            if (!(v > 0.0f))
                return t[0];
            if (v >= 1.0f)
                return t[Compiled::kCurveSize - 1];
            const float x = v * kLast;
            const int i = static_cast<int>(x);
            const float f = x - static_cast<float>(i);
            return t[i] + (t[i + 1] - t[i]) * f;
        }
        inline double read(const Op::Table &t, double v) { return read(t->data(), static_cast<float>(v)); }

        bool isNothing(const Op &op)
        {
            if (op.kind == Op::Kind::Matrix)
            {
                for (int i = 0; i < 3; ++i)
                {
                    if (std::fabs(op.o[i]) > kNothing)
                        return false;
                    for (int j = 0; j < 3; ++j)
                        if (std::fabs(op.m[i][j] - (i == j ? 1.0 : 0.0)) > kNothing)
                            return false;
                }
                return true;
            }
            if (op.kind == Op::Kind::EncAffine)
            {
                for (int c = 0; c < 3; ++c)
                    if (std::fabs(op.a[c] - 1.0) > kNothing || std::fabs(op.b[c]) > kNothing)
                        return false;
                return true;
            }
            // A curve clips its input even when it is the straight line, and
            // a kernel is not looked into.
            return false;
        }

        // `first` then `second`, as one op in `first`. False when the pair
        // does not merge.
        bool merge(Op &first, const Op &second)
        {
            using K = Op::Kind;
            if (first.kind == K::Matrix && second.kind == K::Matrix)
            {
                Op r;
                for (int i = 0; i < 3; ++i)
                {
                    r.o[i] = second.o[i];
                    for (int k = 0; k < 3; ++k)
                        r.o[i] += second.m[i][k] * first.o[k];
                    for (int j = 0; j < 3; ++j)
                    {
                        r.m[i][j] = 0;
                        for (int k = 0; k < 3; ++k)
                            r.m[i][j] += second.m[i][k] * first.m[k][j];
                    }
                }
                first = r;
                return true;
            }
            if (first.kind == K::EncAffine && second.kind == K::EncAffine)
            {
                for (int c = 0; c < 3; ++c)
                {
                    first.b[c] = second.a[c] * first.b[c] + second.b[c];
                    first.a[c] = second.a[c] * first.a[c];
                }
                return true;
            }
            const bool curve_like_first = first.kind == K::EncCurve || first.kind == K::EncAffine;
            const bool curve_like_second = second.kind == K::EncCurve || second.kind == K::EncAffine;
            if (!curve_like_first || !curve_like_second)
                return false;
            // At least one is a curve: the pair is a curve, resampled. An
            // affine in front of a curve takes the curve's input clip.
            Op r;
            r.kind = K::EncCurve;
            for (int c = 0; c < 3; ++c)
            {
                // The same pair of tables as the channel before: share the result.
                if (c > 0 && first.curve[c] == first.curve[c - 1] && second.curve[c] == second.curve[c - 1] &&
                    first.a[c] == first.a[c - 1] && first.b[c] == first.b[c - 1] && second.a[c] == second.a[c - 1] &&
                    second.b[c] == second.b[c - 1])
                {
                    r.curve[c] = r.curve[c - 1];
                    continue;
                }
                auto t = std::make_shared<std::vector<float>>(Compiled::kCurveSize);
                for (int i = 0; i < Compiled::kCurveSize; ++i)
                {
                    const double x = static_cast<double>(i) / (Compiled::kCurveSize - 1);
                    const double mid = first.kind == K::EncCurve ? static_cast<double>((*first.curve[c])[static_cast<size_t>(i)])
                                                                 : first.a[c] * x + first.b[c];
                    const double out = second.kind == K::EncCurve ? read(second.curve[c], mid) : second.a[c] * mid + second.b[c];
                    (*t)[static_cast<size_t>(i)] = static_cast<float>(out);
                }
                r.curve[c] = t;
            }
            first = r;
            return true;
        }

        // in + s·(f(in) − in), folded into the op. False for a kernel.
        bool fold(Op &op, double s)
        {
            if (op.kind == Op::Kind::Matrix)
            {
                for (int i = 0; i < 3; ++i)
                {
                    op.o[i] *= s;
                    for (int j = 0; j < 3; ++j)
                        op.m[i][j] = (i == j ? 1.0 - s : 0.0) + s * op.m[i][j];
                }
                return true;
            }
            if (op.kind == Op::Kind::EncAffine)
            {
                for (int c = 0; c < 3; ++c)
                {
                    op.a[c] = 1.0 - s + s * op.a[c];
                    op.b[c] *= s;
                }
                return true;
            }
            if (op.kind == Op::Kind::EncCurve)
            {
                Op::Table before[3] = {op.curve[0], op.curve[1], op.curve[2]};
                for (int c = 0; c < 3; ++c)
                {
                    if (c > 0 && before[c] == before[c - 1])
                    {
                        op.curve[c] = op.curve[c - 1];
                        continue;
                    }
                    auto t = std::make_shared<std::vector<float>>(Compiled::kCurveSize);
                    for (int i = 0; i < Compiled::kCurveSize; ++i)
                    {
                        const double x = static_cast<double>(i) / (Compiled::kCurveSize - 1);
                        (*t)[static_cast<size_t>(i)] = static_cast<float>(x + s * ((*before[c])[static_cast<size_t>(i)] - x));
                    }
                    op.curve[c] = t;
                }
                return true;
            }
            return false;
        }

        void number(std::string &out, double v)
        {
            char buf[40];
            // 12 significant digits; a negative zero is a zero.
            std::snprintf(buf, sizeof(buf), "%.12g,", v == 0 ? 0.0 : v);
            out += buf;
        }

        uint32_t fnv(const void *data, size_t n)
        {
            uint32_t h = 2166136261u;
            const unsigned char *p = static_cast<const unsigned char *>(data);
            for (size_t i = 0; i < n; ++i)
            {
                h ^= p[i];
                h *= 16777619u;
            }
            return h;
        }

        void runMatrix(const Op &op, cv::Mat &px)
        {
            float m[3][3], o[3];
            bool diagonal = true;
            for (int i = 0; i < 3; ++i)
            {
                o[i] = static_cast<float>(op.o[i]);
                diagonal = diagonal && op.o[i] == 0;
                for (int j = 0; j < 3; ++j)
                {
                    m[i][j] = static_cast<float>(op.m[i][j]);
                    diagonal = diagonal && (i == j || op.m[i][j] == 0);
                }
            }
            for (int y = 0; y < px.rows; ++y)
            {
                float *p = px.ptr<float>(y);
                const float *end = p + px.cols * 3;
                if (diagonal)
                {
                    for (; p < end; p += 3)
                    {
                        p[0] *= m[0][0];
                        p[1] *= m[1][1];
                        p[2] *= m[2][2];
                    }
                    continue;
                }
                for (; p < end; p += 3)
                {
                    const float b = p[0], g = p[1], r = p[2];
                    p[0] = m[0][0] * b + m[0][1] * g + m[0][2] * r + o[0];
                    p[1] = m[1][0] * b + m[1][1] * g + m[1][2] * r + o[1];
                    p[2] = m[2][0] * b + m[2][1] * g + m[2][2] * r + o[2];
                }
            }
        }

        void runAffine(const Op &op, cv::Mat &px)
        {
            const float a[3] = {static_cast<float>(op.a[0]), static_cast<float>(op.a[1]), static_cast<float>(op.a[2])};
            const float b[3] = {static_cast<float>(op.b[0]), static_cast<float>(op.b[1]), static_cast<float>(op.b[2])};
            for (int y = 0; y < px.rows; ++y)
            {
                float *p = px.ptr<float>(y);
                const float *end = p + px.cols * 3;
                for (; p < end; p += 3)
                {
                    p[0] = a[0] * p[0] + b[0];
                    p[1] = a[1] * p[1] + b[1];
                    p[2] = a[2] * p[2] + b[2];
                }
            }
        }

        void runCurve(const Op &op, cv::Mat &px)
        {
            const float *t[3] = {op.curve[0]->data(), op.curve[1]->data(), op.curve[2]->data()};
            for (int y = 0; y < px.rows; ++y)
            {
                float *p = px.ptr<float>(y);
                const float *end = p + px.cols * 3;
                for (; p < end; p += 3)
                {
                    p[0] = read(t[0], p[0]);
                    p[1] = read(t[1], p[1]);
                    p[2] = read(t[2], p[2]);
                }
            }
        }

        void to(cv::Mat &px, Frame::Domain &domain, Frame::Domain want)
        {
            if (domain == want)
                return;
            if (want == Frame::Domain::Encoded)
                ChainEngine::toEncoded(px);
            else
                ChainEngine::toLinear(px);
            domain = want;
        }

        Compiled::Passes g_passes;
    }

    Frame::Domain Op::domain() const
    {
        if (kind == Kind::Matrix)
            return Frame::Domain::Linear;
        if (kind == Kind::Kernel)
            return kernel_domain;
        return Frame::Domain::Encoded;
    }

    Op Op::matrixRgb(const double rgb[3][3])
    {
        Op op;
        const int map[3] = {2, 1, 0};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                op.m[i][j] = rgb[map[i]][map[j]];
        return op;
    }

    Op Op::gains(double r, double g, double b)
    {
        Op op;
        op.m[0][0] = b;
        op.m[1][1] = g;
        op.m[2][2] = r;
        return op;
    }

    Op Op::affine(double a, double b)
    {
        Op op;
        op.kind = Kind::EncAffine;
        for (int c = 0; c < 3; ++c)
        {
            op.a[c] = a;
            op.b[c] = b;
        }
        return op;
    }

    Op Op::curveOf(const std::function<double(double)> &f)
    {
        Op op;
        op.kind = Kind::EncCurve;
        op.curve[0] = op.curve[1] = op.curve[2] = tableOf(f);
        return op;
    }

    Op Op::curvesOf(const std::function<double(double)> &blue, const std::function<double(double)> &green,
                    const std::function<double(double)> &red)
    {
        Op op;
        op.kind = Kind::EncCurve;
        op.curve[0] = tableOf(blue);
        op.curve[1] = tableOf(green);
        op.curve[2] = tableOf(red);
        return op;
    }

    namespace Compiled
    {
        Passes &passesForTests() { return g_passes; }

        void optimise(std::vector<Op> &ops)
        {
            auto dropNothing = [&ops]()
            {
                if (g_passes.identity)
                    ops.erase(std::remove_if(ops.begin(), ops.end(), isNothing), ops.end());
            };
            dropNothing();
            if (!g_passes.merge)
                return;
            // A sweep merges every pair that can be (a merged op is tried
            // against its new neighbour at once). Merging can leave
            // nothing (a matrix and its inverse), which brings new
            // neighbours together: then sweep again.
            for (;;)
            {
                for (size_t i = 0; i + 1 < ops.size();)
                {
                    if (merge(ops[i], ops[i + 1]))
                        ops.erase(ops.begin() + static_cast<std::ptrdiff_t>(i) + 1);
                    else
                        ++i;
                }
                const size_t before = ops.size();
                dropNothing();
                if (ops.size() == before)
                    break;
            }
        }

        bool lowerNode(const AdjustmentTool &tool, const ToolState &state, const std::string &blend, double strength,
                       std::vector<Op> &out)
        {
            std::vector<Op> own;
            if (!tool.lower(state, own))
                return false;
            const bool normal = blend == "normal";
            if (strength <= 0.0)
                return true; // in + 0·(…): the input
            if (g_passes.identity)
                own.erase(std::remove_if(own.begin(), own.end(), isNothing), own.end());
            // Blending a picture with itself is not nothing in every mode
            // (a self-multiply darkens), so only the normal blend may stop here.
            if (own.empty() && normal)
                return true;
            const bool full = strength >= 1.0 - 1e-9;
            if (normal && full)
            {
                out.insert(out.end(), own.begin(), own.end());
                return true;
            }
            if (normal && own.size() == 1 && fold(own[0], strength))
            {
                out.push_back(own[0]);
                return true;
            }
            // Any other blend (or a mix of something that does not fold):
            // one kernel around the node's ops. Blend modes are defined on
            // encoded values in 0..1 (§4); Blend clips its inputs.
            Op op;
            op.kind = Op::Kind::Kernel;
            op.kernel_domain = Frame::Domain::Encoded;
            op.kernel_key = "blend:" + blend + ":";
            number(op.kernel_key, strength);
            op.kernel_key += "(" + key(own) + ")";
            if (blend == "linear_add")
            {
                // Light added to light: in + s·((in + f(in)) − in), on
                // linear values, nothing clipped.
                op.kernel_domain = Frame::Domain::Linear;
                op.kernel = [own, strength](cv::Mat &px)
                {
                    cv::Mat derived = px.clone();
                    Frame::Domain domain = Frame::Domain::Linear;
                    execute(own, derived, domain);
                    to(derived, domain, Frame::Domain::Linear);
                    cv::scaleAdd(derived, strength, px, px);
                };
                out.push_back(std::move(op));
                return true;
            }
            op.kernel = [own, blend, normal, full, strength](cv::Mat &px)
            {
                cv::Mat derived = px.clone();
                Frame::Domain domain = Frame::Domain::Encoded;
                execute(own, derived, domain);
                to(derived, domain, Frame::Domain::Encoded);
                cv::Mat blended;
                if (normal)
                    blended = derived;
                else
                    Blend::apply(blend, px, derived, blended);
                if (full)
                    blended.copyTo(px);
                else
                    cv::addWeighted(px, 1.0 - strength, blended, strength, 0.0, px);
            };
            out.push_back(std::move(op));
            return true;
        }

        void execute(const std::vector<Op> &ops, cv::Mat &pixels, Frame::Domain &domain)
        {
            CV_Assert(pixels.empty() || pixels.type() == CV_32FC3);
            for (const Op &op : ops)
            {
                to(pixels, domain, op.domain());
                switch (op.kind)
                {
                case Op::Kind::Matrix:
                    runMatrix(op, pixels);
                    break;
                case Op::Kind::EncAffine:
                    runAffine(op, pixels);
                    break;
                case Op::Kind::EncCurve:
                    runCurve(op, pixels);
                    break;
                case Op::Kind::Kernel:
                {
                    // A kernel works in place; one that answers with a
                    // picture of its own is put back where it belongs.
                    const uchar *home = pixels.data;
                    cv::Mat part = pixels;
                    op.kernel(part);
                    if (part.data != home)
                        part.copyTo(pixels);
                    break;
                }
                }
                // Pass 3 off (tests): every op hands linear values on.
                if (!g_passes.group)
                    to(pixels, domain, Frame::Domain::Linear);
            }
        }

        void run(const std::vector<Op> &ops, Frame &frame)
        {
            if (ops.empty() || frame.empty())
                return;
            CV_Assert(frame.pixels.type() == CV_32FC3);
            // A strip is about half a megabyte of pixels: small enough to
            // stay in a core's cache through every op of the run, large
            // enough that the per-strip overhead does not show.
            const int rows = frame.pixels.rows;
            const size_t row_bytes = static_cast<size_t>(frame.pixels.cols) * frame.pixels.elemSize();
            const int strip = std::max(4, static_cast<int>((512 * 1024) / std::max<size_t>(1, row_bytes)));
            const int strips = (rows + strip - 1) / strip;
            const Frame::Domain entering = frame.domain;
            cv::Mat &pixels = frame.pixels;
            cv::parallel_for_(cv::Range(0, strips), [&](const cv::Range &range)
            {
                for (int s = range.start; s < range.end; ++s)
                {
                    const int y0 = s * strip, y1 = std::min(rows, y0 + strip);
                    cv::Mat part = pixels.rowRange(y0, y1);
                    Frame::Domain domain = entering;
                    execute(ops, part, domain);
                }
            });
            // Every strip went through the same ops, so one answer.
            frame.domain = g_passes.group ? ops.back().domain() : Frame::Domain::Linear;
        }

        std::string key(const std::vector<Op> &ops)
        {
            std::string out;
            for (const Op &op : ops)
            {
                switch (op.kind)
                {
                case Op::Kind::Matrix:
                    out += "M";
                    for (int i = 0; i < 3; ++i)
                    {
                        for (int j = 0; j < 3; ++j)
                            number(out, op.m[i][j]);
                        number(out, op.o[i]);
                    }
                    break;
                case Op::Kind::EncAffine:
                    out += "A";
                    for (int c = 0; c < 3; ++c)
                    {
                        number(out, op.a[c]);
                        number(out, op.b[c]);
                    }
                    break;
                case Op::Kind::EncCurve:
                    out += "C";
                    for (int c = 0; c < 3; ++c)
                        out += std::to_string(fnv(op.curve[c]->data(), op.curve[c]->size() * sizeof(float))) + ",";
                    break;
                case Op::Kind::Kernel:
                    out += "K" + op.kernel_key;
                    break;
                }
                out += ";";
            }
            return out;
        }

        void apply(const AdjustmentTool &tool, const ToolState &state, Frame &io)
        {
            std::vector<Op> ops;
            if (!tool.lower(state, ops))
                return;
            optimise(ops);
            run(ops, io);
        }
    }
}
