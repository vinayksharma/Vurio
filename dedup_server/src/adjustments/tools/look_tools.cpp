#include "adjustments/tools/look_tools.hpp"
#include "adjustments/lut3d.hpp"
#include "adjustments/blend.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/masks.hpp"
#include "adjustments/tools/layer_tools.hpp"
#include "adjustments/tools/tone_tools.hpp"
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments
{
    namespace
    {
        constexpr float kLumB = 0.0722f, kLumG = 0.7152f, kLumR = 0.2126f;

        // PIPE-COMPILE-1 §4: values are clipped once, at the end of the
        // chain. A tool that needs 0..1 clips its own *input* with this
        // and says so in its description; no tool clips its output.
        [[maybe_unused]] void clipInput(Frame &io)
        {
            cv::min(io.pixels, 1.0f, io.pixels);
            cv::max(io.pixels, 0.0f, io.pixels);
        }
    }

    // ----------------------------------------------------------------- blur

    BlurTool::BlurTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Blur";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "drop";
        descriptor_.summary = "{radius:.3f}";
        descriptor_.resolution_dependent = true;
        descriptor_.domain = ToolDomain::Linear; // §4: light is what spreads
        number("radius", "Radius (of short side)", 0, 0.1, 0, 0.0005);
        flag("linear", "Blur as light (linear)", true);
    }

    void BlurTool::apply(const ToolState &state, Frame &io, const RenderContext &ctx) const
    {
        const ParamState &s = as(state);
        const double sigma = s.number("radius") * ctx.pixel_scale;
        if (io.empty() || sigma < 0.05)
            return;
        // The frame arrives linear. With the flag off the encoded values
        // are blurred instead (the softer, darker-edged look of a blur
        // done on a JPEG's numbers).
        const bool as_light = s.number("linear", 1) != 0;
        const bool linear_in = io.domain == Frame::Domain::Linear;
        if (as_light != linear_in)
            as_light ? ChainEngine::toLinear(io.pixels) : ChainEngine::toEncoded(io.pixels);
        io.pixels = ChainEngine::gaussianBlur(io.pixels, sigma);
        if (as_light != linear_in)
            as_light ? ChainEngine::toEncoded(io.pixels) : ChainEngine::toLinear(io.pixels);
    }

    // ------------------------------------------------------------- luma key

    LumaKeyTool::LumaKeyTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Luma Key";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.lefthalf.filled";
        descriptor_.summary = "{threshold:.2f}";
        descriptor_.active_at_defaults = true;
        choice("keep", "Keep", {"highlights", "shadows"}, "highlights");
        choice("key", "Measured by", {"brightest_channel", "luminance", "red", "green", "blue"}, "brightest_channel");
        number("threshold", "Threshold", 0, 1, 0.8, 0.01);
        number("softness", "Softness", 0, 0.5, 0.1, 0.01);
        number("size_limit", "Favour areas smaller than (of short side)", 0, 0.2, 0, 0.005);
        descriptor_.resolution_dependent = true;
    }

    void LumaKeyTool::apply(const ToolState &state, Frame &io, const RenderContext &ctx) const
    {
        const ParamState &s = as(state);
        const bool shadows = s.string("keep") == "shadows";
        const std::string &key = s.string("key");
        const bool luma = key == "luminance";
        // One channel alone (frame order B, G, R), or -1.
        const int channel = key == "red" ? 2 : key == "green" ? 1 : key == "blue" ? 0 : -1;
        const double th = s.number("threshold", 0.8), soft = s.number("softness", 0.1);
        cv::Mat weight(io.height(), io.width(), CV_32FC1);
        for (int y = 0; y < io.height(); ++y)
        {
            const cv::Vec3f *row = io.pixels.ptr<cv::Vec3f>(y);
            float *wr = weight.ptr<float>(y);
            for (int x = 0; x < io.width(); ++x)
            {
                const cv::Vec3f &p = row[x];
                float k = channel >= 0 ? p[channel]
                                       : luma ? kLumB * p[0] + kLumG * p[1] + kLumR * p[2] : std::max({p[0], p[1], p[2]});
                float w = static_cast<float>(MaskMath::smoothstep(th - soft, th + soft, k));
                wr[x] = shadows ? 1.0f - w : w;
            }
        }
        // How much of a pixel's neighbourhood is kept too: next to nothing
        // around a point of light, half at the edge of a large area, all of
        // it inside one. (1 − that)² keeps the points and lets go of the areas.
        const double limit = s.number("size_limit") * ctx.pixel_scale;
        if (limit >= 0.5)
        {
            cv::Mat around = ChainEngine::gaussianBlur(weight, limit);
            cv::Mat keep = 1.0f - around;
            cv::max(keep, 0.0f, keep);
            weight = weight.mul(keep.mul(keep));
        }
        cv::Mat weight3;
        cv::merge(std::vector<cv::Mat>{weight, weight, weight}, weight3);
        cv::multiply(io.pixels, weight3, io.pixels);
    }

    // -------------------------------------------------------- channel mixer

    ChannelMixerTool::ChannelMixerTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Channel Mixer";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "square.stack.3d.up";
        descriptor_.summary = "3 × 3";
        const char *outs[3] = {"red", "green", "blue"};
        const char *groups[3] = {"Red out", "Green out", "Blue out"};
        const char *labels[3] = {"From red", "From green", "From blue"};
        const char *ends[3] = {"#E63A2E", "#3FBF4A", "#3A6FE6"};
        for (int o = 0; o < 3; ++o)
        {
            group(groups[o]);
            for (int i = 0; i < 3; ++i)
            {
                std::string id = std::string(outs[o]) + "_" + "rgb"[i];
                number(id.c_str(), labels[i], -2, 2, o == i ? 1 : 0, 0.01);
                descriptor_.params.back().track_colors = {"#101010", ends[i]};
            }
        }
        group(nullptr);
    }

    void ChannelMixerTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool ChannelMixerTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        const ParamState &s = as(state);
        // Rows and columns in the frame's B, G, R order.
        const char *names[3] = {"blue", "green", "red"};
        const char from[3] = {'b', 'g', 'r'};
        Op op;
        for (int o = 0; o < 3; ++o)
            for (int i = 0; i < 3; ++i)
                op.m[o][i] = s.number(std::string(names[o]) + "_" + from[i], o == i ? 1 : 0);
        out.push_back(op); // the 3×3 as entered, on linear light
        return true;
    }

    // --------------------------------------------------------- colour grade

    ColorGradeTool::ColorGradeTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Colour Grade";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.lefthalf.filled.inverse";
        descriptor_.summary = "shadows · mids · highlights";
        const char *ids[3] = {"shadows", "midtones", "highlights"};
        const char *groups[3] = {"Shadows", "Midtones", "Highlights"};
        const double hues[3] = {210, 40, 45};
        std::vector<std::string> rainbow;
        for (int h = 0; h <= 360; h += 60)
            rainbow.push_back(HslTool::hexOfHsv(h, 0.85, 0.9));
        for (int r = 0; r < 3; ++r)
        {
            group(groups[r]);
            std::string base = ids[r];
            number((base + "_hue").c_str(), "Hue", 0, 360, hues[r], 1);
            descriptor_.params.back().track_colors = rainbow;
            number((base + "_amount").c_str(), "Amount", 0, 1, 0, 0.01);
            number((base + "_lum").c_str(), "Luminance", -1, 1, 0, 0.01);
        }
        group(nullptr);
        number("balance", "Balance", -1, 1, 0, 0.01);
    }

    void ColorGradeTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool ColorGradeTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        const ParamState &s = as(state);
        const char *ids[3] = {"shadows", "midtones", "highlights"};
        // What the kernel closes over, and so what its key is made of.
        struct Grade
        {
            float tint[3][3];
            float lift[3];
            float power;
        } g;
        Op op;
        op.kind = Op::Kind::Kernel;
        op.kernel_domain = Frame::Domain::Encoded;
        op.kernel_key = "grade:";
        char buf[40];
        auto note = [&op, &buf](double v) {
            std::snprintf(buf, sizeof(buf), "%.12g,", v == 0 ? 0.0 : v);
            op.kernel_key += buf;
        };
        for (int r = 0; r < 3; ++r)
        {
            std::string base = ids[r];
            cv::Vec3f c = hsvToBgr(s.number(base + "_hue"), 1.0, 1.0);
            float lc = kLumB * c[0] + kLumG * c[1] + kLumR * c[2];
            float a = static_cast<float>(s.number(base + "_amount")) * 0.5f;
            for (int ch = 0; ch < 3; ++ch)
            {
                g.tint[r][ch] = (c[ch] - lc) * a;
                note(g.tint[r][ch]);
            }
            g.lift[r] = static_cast<float>(s.number(base + "_lum")) * 0.25f;
            note(g.lift[r]);
        }
        g.power = static_cast<float>(std::pow(2.0, -s.number("balance")));
        note(g.power);
        // Three overlapping tone ranges weighted by encoded luma (clipped
        // to 0..1): not separable per channel, so a kernel.
        op.kernel = [g](cv::Mat &px)
        {
            for (int y = 0; y < px.rows; ++y)
            {
                cv::Vec3f *row = px.ptr<cv::Vec3f>(y);
                for (int x = 0; x < px.cols; ++x)
                {
                    cv::Vec3f &p = row[x];
                    float L = std::min(1.0f, std::max(0.0f, kLumB * p[0] + kLumG * p[1] + kLumR * p[2]));
                    if (g.power != 1.0f)
                        L = std::pow(L, g.power);
                    const float w[3] = {(1 - L) * (1 - L), 2 * L * (1 - L), L * L};
                    for (int r = 0; r < 3; ++r)
                        for (int c = 0; c < 3; ++c)
                            p[c] += w[r] * (g.tint[r][c] + g.lift[r]);
                }
            }
        };
        out.push_back(std::move(op));
        return true;
    }

    // ------------------------------------------------------------- 3D LUT

    LutTool::LutTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.clips_input = true;
        descriptor_.label = "3D LUT";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "cube";
        descriptor_.summary = "a look from a .cube file";
        text("lut", "Table", "");
    }

    bool LutTool::isIdentity(const ToolState &state) const { return as(state).string("lut").empty(); }

    void LutTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool LutTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        const std::string &id = as(state).string("lut");
        if (id.empty())
            return true;
        const std::shared_ptr<const Lut3D> table = LutLibrary::instance().find(id);
        if (!table)
            return true; // not in the library: the step changes nothing
        Op op;
        op.kind = Op::Kind::Kernel;
        op.kernel_domain = Frame::Domain::Encoded;
        op.kernel_key = "lut:" + id;
        op.kernel = [table](cv::Mat &px) { table->apply(px); };
        out.push_back(std::move(op));
        return true;
    }
}
