#include "adjustments/tools/layer_tools.hpp"
#include "adjustments/chain_engine.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <opencv2/photo.hpp>

namespace MediaDedup::Adjustments
{
    namespace
    {
        constexpr double kLumB = 0.0722, kLumG = 0.7152, kLumR = 0.2126;

        // A 3x3 colour matrix on BGR rows/cols from an RGB-ordered matrix.
        // PIPE-COMPILE-1 §4: values are clipped once, at the end of the
        // chain. A tool that needs 0..1 clips its own *input* with this
        // and says so in its description; no tool clips its output.
        [[maybe_unused]] void clipInput(Frame &io)
        {
            cv::min(io.pixels, 1.0f, io.pixels);
            cv::max(io.pixels, 0.0f, io.pixels);
        }
    }

    cv::Vec3f hsvToBgr(double h, double s, double v)
    {
        h = std::fmod(std::fmod(h, 360.0) + 360.0, 360.0) / 60.0;
        int i = static_cast<int>(std::floor(h));
        double f = h - i;
        double p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
        double r, g, b;
        switch (i % 6)
        {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
        }
        return cv::Vec3f(static_cast<float>(b), static_cast<float>(g), static_cast<float>(r));
    }

    // ------------------------------------------------------------ exposure

    ExposureTool::ExposureTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Exposure";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "sun.max";
        descriptor_.summary = "{ev:+.2f} EV";
        // True stops of light (PIPE-COMPILE-1 §8): five either way, as a
        // camera's own compensation and more (three before, on encoded
        // values, where a stop did about what 2.2 do now).
        number("ev", "Exposure (EV)", -5, 5, 0, 0.05);
    }

    void ExposureTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool ExposureTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double k = std::pow(2.0, as(state).number("ev"));
        // True photographic stops: a gain on linear light.
        out.push_back(Op::gains(k, k, k));
        return true;
    }

    // ------------------------------------------------- brightness / contrast

    BrightContrastTool::BrightContrastTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Brightness / Contrast";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.lefthalf.filled";
        descriptor_.summary = "{brightness:+.2f} · {contrast:+.2f}";
        number("brightness", "Brightness", -0.5, 0.5, 0, 0.01);
        number("contrast", "Contrast", -1, 1, 0, 0.01);
    }

    void BrightContrastTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool BrightContrastTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double b = as(state).number("brightness");
        double c = 1.0 + as(state).number("contrast");
        // On encoded values: the pivot is encoded mid-grey.
        out.push_back(Op::affine(c, 0.5 - 0.5 * c + b));
        return true;
    }

    // -------------------------------------------------------- white balance

    WhiteBalanceTool::WhiteBalanceTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "White Balance";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "thermometer.medium";
        descriptor_.version = 2;
        descriptor_.summary = "temp {temperature:+.2f} · tint {tint:+.2f}";
        number("temperature", "Temperature", -1, 1, 0, 0.01);
        number("tint", "Tint", -1, 1, 0, 0.01);
        descriptor_.pick_hint = "Click something that should be neutral grey or white";
    }

    bool WhiteBalanceTool::upgradeParams(nlohmann::json &params) const
    {
        if (!params.is_object() || params.value("version", 1) >= 2)
            return false;
        auto value = [&params](const char *id)
        {
            return params.contains(id) && params[id].is_number() ? std::clamp(params[id].get<double>(), -1.0, 1.0) : 0.0;
        };
        // Version 1 gains, up to the common luma scale both versions apply.
        const double t1 = value("temperature"), tint1 = value("tint");
        const double r = 1.0 + 0.3 * t1, g = 1.0 - 0.2 * tint1, b = 1.0 - 0.3 * t1;
        // Version 2 has R/B = 2^(2k·t) and G/√(R·B) = 2^(−m·tint).
        params["temperature"] = std::log2(r / b) / (2.0 * kTemperatureStops);
        params["tint"] = -std::log2(g / std::sqrt(r * b)) / kTintStops;
        params["version"] = 2;
        return true;
    }

    bool WhiteBalanceTool::pick(const PickedColour &input, std::vector<std::pair<std::string, double>> &values,
                                std::string &note, std::string &error) const
    {
        // The checks are on the colour as picked (encoded); the gains act on
        // linear light (PIPE-COMPILE-1 §4), so the ratios are solved there.
        const double picked_r = input.r, picked_g = input.g, picked_b = input.b;
        const double r = ChainEngine::linearValue(picked_r), g = ChainEngine::linearValue(picked_g),
                     b = ChainEngine::linearValue(picked_b);
        // A patch near black carries no ratio worth trusting, and a clipped
        // channel has lost it. ONE dark channel is not black, though: under
        // a deep cast (tungsten: plenty of red, almost no blue) that is the
        // cast itself, and it is corrected as far as the sliders reach.
        if (std::max({picked_r, picked_g, picked_b}) < 0.04)
        {
            error = "That spot is too dark to read a colour from";
            return false;
        }
        if (std::max({picked_r, picked_g, picked_b}) > 0.98)
        {
            error = "That spot is clipped; pick one that is not blown out";
            return false;
        }
        auto snap = [](double v) { return std::round(v * 100.0) / 100.0; };
        // An empty channel still has a (large) ratio to the others.
        const double lowest = 1e-4; // linear: encoded 0.0013
        double t_exact = std::log2(std::max(b, lowest) / std::max(r, lowest)) / (2.0 * kTemperatureStops);
        double t = snap(std::clamp(t_exact, -1.0, 1.0));
        double red = std::pow(2.0, kTemperatureStops * t) * r, blue = std::pow(2.0, -kTemperatureStops * t) * b;
        double tint_exact = std::log2(std::max(g, lowest) / std::max((red + blue) / 2.0, lowest)) / kTintStops;
        double tint = snap(std::clamp(tint_exact, -1.0, 1.0));
        if (std::fabs(t_exact) > 1.0 || std::fabs(tint_exact) > 1.0)
            note = "The cast there is stronger than White Balance can remove; corrected as far as it goes";
        values = {{"temperature", t}, {"tint", tint}};
        return true;
    }

    void WhiteBalanceTool::gains(double temperature, double tint, double &gr, double &gg, double &gb)
    {
        gr = std::pow(2.0, kTemperatureStops * temperature);
        gb = std::pow(2.0, -kTemperatureStops * temperature);
        gg = std::pow(2.0, -kTintStops * tint);
        double k = 1.0 / (kLumR * gr + kLumG * gg + kLumB * gb);
        gr *= k;
        gg *= k;
        gb *= k;
    }

    void WhiteBalanceTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool WhiteBalanceTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double gr, gg, gb;
        gains(as(state).number("temperature"), as(state).number("tint"), gr, gg, gb);
        // Gains on linear light, scaled so the luminance of a neutral is kept.
        out.push_back(Op::gains(gr, gg, gb));
        return true;
    }

    // ----------------------------------------------------------- saturation

    SaturationTool::SaturationTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Saturation";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "paintpalette";
        descriptor_.summary = "{amount:+.2f}";
        number("amount", "Saturation", -1, 1, 0, 0.01);
    }

    void SaturationTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool SaturationTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double s = 1.0 + as(state).number("amount");
        double m[3][3];
        const double lum[3] = {kLumR, kLumG, kLumB};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                m[i][j] = (1 - s) * lum[j] + (i == j ? s : 0.0);
        out.push_back(Op::matrixRgb(m)); // Y + s·(in − Y), Y linear luminance
        return true;
    }

    // ------------------------------------------------------------------ hue

    HueTool::HueTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Hue";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.hexagongrid";
        descriptor_.summary = "{degrees:+.0f}°";
        number("degrees", "Hue shift", -180, 180, 0, 1);
    }

    void HueTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool HueTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double a = as(state).number("degrees") * kPi / 180.0;
        double c = std::cos(a), s = std::sin(a);
        // RGB → YIQ, rotate I/Q, YIQ → RGB.
        const double toYIQ[3][3] = {{0.299, 0.587, 0.114}, {0.596, -0.274, -0.322}, {0.211, -0.523, 0.312}};
        const double toRGB[3][3] = {{1.0, 0.956, 0.621}, {1.0, -0.272, -0.647}, {1.0, -1.106, 1.703}};
        const double rot[3][3] = {{1, 0, 0}, {0, c, -s}, {0, s, c}};
        double tmp[3][3], m[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                tmp[i][j] = 0;
                for (int k = 0; k < 3; ++k)
                    tmp[i][j] += rot[i][k] * toYIQ[k][j];
            }
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                m[i][j] = 0;
                for (int k = 0; k < 3; ++k)
                    m[i][j] += toRGB[i][k] * tmp[k][j];
            }
        out.push_back(Op::matrixRgb(m));
        return true;
    }

    // ----------------------------------------------------------- monochrome

    MonochromeTool::MonochromeTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Monochrome";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.lefthalf.striped.horizontal";
        descriptor_.summary = "{preset}";
        choice("preset", "Filter", {"neutral", "red_filter", "orange_filter", "yellow_filter", "green_filter", "blue_filter", "custom"}, "neutral");
        number("red", "Red weight", 0, 1, 0.2126, 0.01);
        number("green", "Green weight", 0, 1, 0.7152, 0.01);
        number("blue", "Blue weight", 0, 1, 0.0722, 0.01);
        number("tint_hue", "Tint hue", 0, 360, 40, 1);
        number("tint_amount", "Tint amount", 0, 1, 0, 0.01);
        flag("enabled_mono", "Convert to monochrome", true);
        descriptor_.active_at_defaults = true;
        // The filters are shortcuts for the weights: the client loads a
        // filter's weights into the sliders and selects "custom" as soon as
        // a weight is edited, so the sliders always act on the picture.
        for (auto &p : descriptor_.params)
        {
            if (p.id != "preset")
                continue;
            for (const auto &option : p.options)
            {
                if (option == "custom")
                    continue;
                double wr, wg, wb;
                presetWeights(option, wr, wg, wb);
                p.presets.push_back({option, {{"red", wr}, {"green", wg}, {"blue", wb}}});
            }
            p.custom_option = "custom";
        }
    }

    // A named filter's weights, as shown on the sliders (not normalised).
    void MonochromeTool::presetWeights(const std::string &preset, double &wr, double &wg, double &wb)
    {
        if (preset == "red_filter") { wr = 0.7; wg = 0.2; wb = 0.1; }
        else if (preset == "orange_filter") { wr = 0.6; wg = 0.3; wb = 0.1; }
        else if (preset == "yellow_filter") { wr = 0.4; wg = 0.5; wb = 0.1; }
        else if (preset == "green_filter") { wr = 0.2; wg = 0.7; wb = 0.1; }
        else if (preset == "blue_filter") { wr = 0.1; wg = 0.2; wb = 0.7; }
        else { wr = kLumR; wg = kLumG; wb = kLumB; }
    }

    bool MonochromeTool::isIdentity(const ToolState &state) const
    {
        return as(state).number("enabled_mono", 1) == 0;
    }

    void MonochromeTool::weights(const std::string &preset, double r, double g, double b, double &wr, double &wg, double &wb)
    {
        if (preset == "custom") { wr = r; wg = g; wb = b; }
        else presetWeights(preset, wr, wg, wb);
        double sum = wr + wg + wb;
        if (sum <= 1e-9) { wr = kLumR; wg = kLumG; wb = kLumB; sum = 1; }
        wr /= sum; wg /= sum; wb /= sum;
    }

    void MonochromeTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool MonochromeTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        const ParamState &s = as(state);
        if (s.number("enabled_mono", 1) == 0)
            return true;
        double wr, wg, wb;
        weights(s.string("preset"), s.number("red"), s.number("green"), s.number("blue"), wr, wg, wb);
        double a = s.number("tint_amount");
        cv::Vec3f tint = hsvToBgr(s.number("tint_hue"), 0.35, 1.0);
        // Rows: each output channel = grey × (1 − a + a·C_channel).
        double m[3][3];
        const double tintRgb[3] = {tint[2], tint[1], tint[0]};
        const double w[3] = {wr, wg, wb};
        for (int i = 0; i < 3; ++i)
        {
            double scale = 1.0 - a + a * tintRgb[i];
            for (int j = 0; j < 3; ++j)
                m[i][j] = scale * w[j];
        }
        out.push_back(Op::matrixRgb(m));
        return true;
    }

    // -------------------------------------------------------- colour filter

    ColorFilterTool::ColorFilterTool()
    {
        descriptor_.id = kId;
        descriptor_.pointwise = true;
        descriptor_.label = "Colour Filter";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "camera.filters";
        descriptor_.summary = "{hue:.0f}° · {density:.0%}";
        number("hue", "Hue", 0, 360, 40, 1);
        number("saturation", "Saturation", 0, 1, 0.5, 0.01);
        number("density", "Density", 0, 1, 0, 0.01);
    }

    void ColorFilterTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool ColorFilterTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        const ParamState &s = as(state);
        double d = s.number("density");
        cv::Vec3f c = hsvToBgr(s.number("hue"), s.number("saturation"), 1.0);
        double lumC = kLumB * c[0] + kLumG * c[1] + kLumR * c[2];
        double k = lumC > 1e-6 ? 1.0 / lumC : 1.0;
        // Per-channel gain: (1 − d) + d·C·k, on the diagonal.
        out.push_back(Op::gains((1 - d) + d * c[2] * k, (1 - d) + d * c[1] * k, (1 - d) + d * c[0] * k));
        return true;
    }

    // ---------------------------------------------------------------- gamma

    GammaTool::GammaTool()
    {
        descriptor_.id = kId;
        descriptor_.clips_input = true;
        descriptor_.pointwise = true;
        descriptor_.label = "Gamma";
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "waveform.path";
        descriptor_.summary = "γ {gamma:.2f}";
        number("gamma", "Gamma", 0.3, 3, 1, 0.01);
    }

    void GammaTool::apply(const ToolState &state, Frame &io, const RenderContext &) const { Compiled::apply(*this, state, io); }

    bool GammaTool::lower(const ToolState &state, std::vector<Op> &out) const
    {
        double g = as(state).number("gamma", 1);
        // A curve reads 0..1: its input is clipped.
        out.push_back(Op::curveOf([g](double v) { return std::pow(v, 1.0 / g); }));
        return true;
    }

    // ------------------------------------------------------------- vignette

    VignetteTool::VignetteTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Vignette";
        descriptor_.domain = ToolDomain::Linear; // §4: a falloff of light
        descriptor_.category = ToolCategory::Layer;
        descriptor_.icon = "circle.dashed";
        descriptor_.summary = "{amount:+.2f}";
        descriptor_.resolution_dependent = true;
        number("amount", "Amount", -1, 1, 0, 0.01);
        number("midpoint", "Midpoint", 0, 1, 0.5, 0.01);
        number("roundness", "Roundness", 0, 1, 0, 0.01);
        number("feather", "Feather", 0, 1, 0.5, 0.01);
    }

    float VignetteTool::falloff(double nx, double ny, double w, double h, double midpoint, double roundness, double feather)
    {
        // nx, ny in [-1, 1] across the frame.
        double rEll = std::sqrt(nx * nx + ny * ny);
        double shorter = std::min(w, h);
        double rCirc = std::sqrt((nx * w / 2) * (nx * w / 2) + (ny * h / 2) * (ny * h / 2)) / (shorter / 2);
        double r = rEll + (rCirc - rEll) * roundness;
        double lo = midpoint * 1.4142;
        double hi = lo + std::max(feather, 0.01) * 1.4142;
        double t = (r - lo) / (hi - lo);
        t = std::clamp(t, 0.0, 1.0);
        return static_cast<float>(t * t * (3 - 2 * t));
    }

    void VignetteTool::apply(const ToolState &state, Frame &io, const RenderContext &) const
    {
        const ParamState &s = as(state);
        double amount = s.number("amount");
        if (std::fabs(amount) < 1e-9 || io.empty())
            return;
        double midpoint = s.number("midpoint", 0.5), roundness = s.number("roundness"), feather = s.number("feather", 0.5);
        const int w = io.width(), h = io.height();
        for (int y = 0; y < h; ++y)
        {
            double ny = (2.0 * (y + 0.5) / h) - 1.0;
            cv::Vec3f *row = io.pixels.ptr<cv::Vec3f>(y);
            for (int x = 0; x < w; ++x)
            {
                double nx = (2.0 * (x + 0.5) / w) - 1.0;
                float g = 1.0f - static_cast<float>(amount) * falloff(nx, ny, w, h, midpoint, roundness, feather);
                row[x] *= g;
            }
        }
    }

    // -------------------------------------------------------------- sharpen

    SharpenTool::SharpenTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Sharpen";
        descriptor_.category = ToolCategory::Raster;
        descriptor_.icon = "triangle";
        descriptor_.summary = "{amount:.2f} · r {radius:.4f}";
        descriptor_.resolution_dependent = true;
        number("amount", "Amount", 0, 2, 0, 0.05);
        number("radius", "Radius (of short side)", 0.0005, 0.01, 0.002, 0.0005);
        number("threshold", "Threshold", 0, 0.2, 0, 0.005);
    }

    void SharpenTool::apply(const ToolState &state, Frame &io, const RenderContext &ctx) const
    {
        const ParamState &s = as(state);
        double amount = s.number("amount");
        if (amount <= 0 || io.empty())
            return;
        double sigma = std::max(0.3, s.number("radius", 0.002) * ctx.pixel_scale);
        cv::Mat blurred = ChainEngine::gaussianBlur(io.pixels, sigma);
        cv::Mat diff = io.pixels - blurred;
        double threshold = s.number("threshold");
        if (threshold > 0)
        {
            cv::Mat mask = cv::abs(diff) > static_cast<float>(threshold); // per channel, 0/255
            cv::Mat maskf;
            mask.convertTo(maskf, CV_32FC3, 1.0 / 255.0);
            cv::multiply(diff, maskf, diff);
        }
        io.pixels += diff * amount;
    }

    // -------------------------------------------------------------- denoise

    DenoiseTool::DenoiseTool()
    {
        descriptor_.id = kId;
        descriptor_.label = "Denoise";
        descriptor_.category = ToolCategory::Raster;
        descriptor_.icon = "sparkles";
        descriptor_.summary = "lum {luminance:.2f} · col {color:.2f}";
        number("luminance", "Luminance", 0, 1, 0, 0.05);
        number("color", "Colour", 0, 1, 0, 0.05);
        number("detail", "Keep detail", 0, 1, 0, 0.05);
    }

    namespace
    {
        // Where the picture has texture, 0..1: the spread of brightness
        // around each pixel, measured on a slightly blurred copy (texture
        // is wider than a pixel and survives that; noise mostly does not),
        // against the spread the smoothest parts of the picture have, which
        // is the noise itself. Under one and a half times that floor a
        // place is flat (0), from three and a half times it is texture (1).
        cv::Mat textureOf(const cv::Mat &luma)
        {
            cv::Mat soft, mean, mean_sq;
            cv::GaussianBlur(luma, soft, cv::Size(0, 0), 1.0);
            cv::boxFilter(soft, mean, CV_32F, cv::Size(7, 7));
            cv::boxFilter(soft.mul(soft), mean_sq, CV_32F, cv::Size(7, 7));
            cv::Mat spread;
            cv::sqrt(cv::max(mean_sq - mean.mul(mean), 0.0f), spread);
            // The floor: the 10th percentile of the spread, from one pixel
            // in sixteen.
            std::vector<float> sample;
            sample.reserve(static_cast<size_t>(spread.total() / 16 + 1));
            for (int y = 0; y < spread.rows; y += 4)
            {
                const float *row = spread.ptr<float>(y);
                for (int x = 0; x < spread.cols; x += 4)
                    sample.push_back(row[x]);
            }
            float floor = 0.5f / 255.0f;
            if (!sample.empty())
            {
                const size_t at = sample.size() / 10;
                std::nth_element(sample.begin(), sample.begin() + static_cast<long>(at), sample.end());
                floor = std::max(floor, sample[at]);
            }
            const float lo = 1.5f * floor, hi = 3.5f * floor;
            cv::Mat t = cv::min(cv::max((spread - lo) / (hi - lo), 0.0f), 1.0f);
            cv::Mat weight = t.mul(t).mul(3.0f - 2.0f * t); // smoothstep
            cv::GaussianBlur(weight, weight, cv::Size(0, 0), 1.5);
            return weight;
        }
    }

    void DenoiseTool::apply(const ToolState &state, Frame &io, const RenderContext &) const
    {
        const ParamState &s = as(state);
        double lum = s.number("luminance"), col = s.number("color");
        if ((lum <= 0 && col <= 0) || io.empty())
            return;
        cv::Mat bgr8 = ChainEngine::toBgr8(io);
        cv::Mat out8;
        cv::fastNlMeansDenoisingColored(bgr8, out8, static_cast<float>(3 + 12 * lum), static_cast<float>(3 + 12 * col), 7, 21);
        const double detail = s.number("detail");
        if (detail <= 0)
        {
            io.pixels = ChainEngine::fromBgr8(out8, Frame::Domain::Encoded).pixels;
            return;
        }
        // Keep detail: where the picture has texture (fur, grass, cloth)
        // the brightness the smoothing took away is put back, so texture
        // keeps its grain and only flat areas are smoothed. Colour stays
        // smoothed everywhere: colour noise is what shows, and smoothing
        // it costs no texture.
        cv::Mat before, after;
        bgr8.convertTo(before, CV_32FC3, 1.0 / 255.0);
        out8.convertTo(after, CV_32FC3, 1.0 / 255.0);
        const cv::Matx13f luma(0.0722f, 0.7152f, 0.2126f);
        cv::Mat y_before, y_after;
        cv::transform(before, y_before, luma);
        cv::transform(after, y_after, luma);
        cv::Mat back = (y_before - y_after).mul(textureOf(y_before)) * detail;
        cv::Mat back3;
        cv::merge(std::vector<cv::Mat>{back, back, back}, back3);
        after += back3;
        io.pixels = cv::min(cv::max(after, 0.0f), 1.0f);
    }
}
