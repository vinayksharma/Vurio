#include "adjustments/tools/local_tone_tools.hpp"
#include "adjustments/chain_engine.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments
{
    namespace
    {
        constexpr double kLumB = 0.0722, kLumG = 0.7152, kLumR = 0.2126;
        constexpr float kLb = static_cast<float>(kLumB), kLg = static_cast<float>(kLumG), kLr = static_cast<float>(kLumR);

        cv::Mat luma(const cv::Mat &bgr)
        {
            cv::Mat l;
            cv::transform(bgr, l, cv::Matx13f(kLb, kLg, kLr));
            return l;
        }

        inline float clip01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

        inline float smoothstep(float lo, float hi, float x)
        {
            const float t = clip01((x - lo) / (hi - lo));
            return t * t * (3.0f - 2.0f * t);
        }

        cv::Mat box(const cv::Mat &m, int r)
        {
            cv::Mat o;
            cv::boxFilter(m, o, CV_32F, cv::Size(2 * r + 1, 2 * r + 1), cv::Point(-1, -1), true, cv::BORDER_REFLECT);
            return o;
        }

        bool none(const ParamState &s, std::initializer_list<const char *> ids)
        {
            for (const char *id : ids)
                if (std::fabs(s.number(id)) > 1e-9)
                    return false;
            return true;
        }
    }

    // ----------------------------------------------------------- local tone

    LocalToneTool::LocalToneTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Shadows & Highlights";
        descriptor_.category = ToolCategory::Raster;
        descriptor_.icon = "circle.righthalf.filled";
        descriptor_.summary = "S {shadows:+.2f} · H {highlights:+.2f}";
        descriptor_.resolution_dependent = true;
        number("highlights", "Highlights", -1, 1, 0, 0.01);
        number("shadows", "Shadows", -1, 1, 0, 0.01);
        number("whites", "Whites", -1, 1, 0, 0.01);
        number("blacks", "Blacks", -1, 1, 0, 0.01);
        number("radius", "Radius (of short side)", 0.01, 0.2, 0.05, 0.005);
    }

    bool LocalToneTool::isIdentity(const ToolState &state) const
    {
        return none(as(state), {"shadows", "highlights", "whites", "blacks"});
    }

    cv::Mat LocalToneTool::base(const cv::Mat &L, int r)
    {
        // The guided filter with the picture as its own guide. Its two
        // coefficient planes are smooth, so beyond a few pixels of radius
        // they are found on a reduced copy and brought back up ("fast
        // guided filter"); the base itself is always a·L + b at full size,
        // which is what keeps its edges where the picture's are.
        constexpr double kEps = 0.01;
        r = std::max(1, r);
        const int f = std::min(8, std::max(1, r / 4));
        cv::Mat small = L;
        if (f > 1)
            cv::resize(L, small, cv::Size(std::max(1, L.cols / f), std::max(1, L.rows / f)), 0, 0, cv::INTER_AREA);
        const int rs = std::max(1, static_cast<int>(std::lround(static_cast<double>(r) / f)));
        cv::Mat mean = box(small, rs);
        cv::Mat var = box(small.mul(small), rs) - mean.mul(mean);
        cv::Mat a = var / (var + static_cast<float>(kEps));
        cv::Mat b = mean - a.mul(mean);
        a = box(a, rs);
        b = box(b, rs);
        if (f > 1)
        {
            cv::resize(a, a, L.size(), 0, 0, cv::INTER_LINEAR);
            cv::resize(b, b, L.size(), 0, 0, cv::INTER_LINEAR);
        }
        return a.mul(L) + b;
    }

    void LocalToneTool::apply(const ToolState &state, Frame &io, const RenderContext &ctx) const
    {
        const ParamState &s = as(state);
        if (io.empty() || none(s, {"shadows", "highlights", "whites", "blacks"}))
            return;
        const float shadows = static_cast<float>(1.25 * s.number("shadows"));
        const float highlights = static_cast<float>(0.75 * s.number("highlights"));
        const float whites = static_cast<float>(0.25 * s.number("whites"));
        const float blacks = static_cast<float>(0.12 * s.number("blacks"));
        const bool local = shadows != 0.0f || highlights != 0.0f;
        cv::Mat B;
        if (local)
            B = base(luma(io.pixels), static_cast<int>(std::lround(s.number("radius", 0.05) * ctx.pixel_scale)));
        const bool ends = whites != 0.0f || blacks != 0.0f;
        for (int y = 0; y < io.height(); ++y)
        {
            cv::Vec3f *row = io.pixels.ptr<cv::Vec3f>(y);
            const float *base_row = local ? B.ptr<float>(y) : nullptr;
            for (int x = 0; x < io.width(); ++x)
            {
                cv::Vec3f &v = row[x];
                if (local)
                {
                    const float b = clip01(base_row[x]);
                    const float stops = shadows * (1.0f - smoothstep(0.0f, 0.6f, b)) + highlights * smoothstep(0.4f, 1.0f, b);
                    v *= std::exp2(stops);
                }
                if (ends)
                {
                    const float l = clip01(kLb * v[0] + kLg * v[1] + kLr * v[2]);
                    const float gain = 1.0f + whites * l * l;
                    const float lift = blacks * (1.0f - l) * (1.0f - l) * (1.0f - l);
                    v[0] = v[0] * gain + lift;
                    v[1] = v[1] * gain + lift;
                    v[2] = v[2] * gain + lift;
                }
            }
        }
    }

    // -------------------------------------------------------------- texture

    TextureTool::TextureTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Texture";
        descriptor_.category = ToolCategory::Raster;
        descriptor_.icon = "square.grid.3x3.square";
        descriptor_.summary = "{amount:+.2f}";
        descriptor_.resolution_dependent = true;
        number("amount", "Amount", -1, 1, 0, 0.01);
        number("radius", "Radius (of short side)", 0.002, 0.03, 0.006, 0.001);
    }

    bool TextureTool::isIdentity(const ToolState &state) const { return none(as(state), {"amount"}); }

    void TextureTool::apply(const ToolState &state, Frame &io, const RenderContext &ctx) const
    {
        const ParamState &s = as(state);
        const double amount = s.number("amount");
        if (std::fabs(amount) < 1e-9 || io.empty())
            return;
        const double coarse = std::max(0.8, s.number("radius", 0.006) * ctx.pixel_scale);
        const double fine = coarse / 4.0;
        const cv::Mat L = luma(io.pixels);
        const cv::Mat wide = ChainEngine::gaussianBlur(L, coarse);
        const cv::Mat narrow = fine < 0.3 ? L : ChainEngine::gaussianBlur(L, fine);
        const float g = static_cast<float>(amount > 0 ? 1.5 * amount : amount);
        // How much of the band there is around a pixel. Beside a hard edge
        // it is large for a width of a few radii, and what would be added
        // there is the halo of an unsharp mask; a weave or fur has little.
        const cv::Mat band = narrow - wide;
        const cv::Mat around = ChainEngine::gaussianBlur(cv::abs(band), 2.0 * coarse);
        for (int y = 0; y < io.height(); ++y)
        {
            cv::Vec3f *row = io.pixels.ptr<cv::Vec3f>(y);
            const float *bd = band.ptr<float>(y);
            const float *m = around.ptr<float>(y);
            for (int x = 0; x < io.width(); ++x)
            {
                const float d = bd[x];
                const float q = m[x] / 0.03f;
                const float add = g * d / (1.0f + std::fabs(d) / 0.1f) / (1.0f + q * q);
                row[x][0] += add;
                row[x][1] += add;
                row[x][2] += add;
            }
        }
    }
}
