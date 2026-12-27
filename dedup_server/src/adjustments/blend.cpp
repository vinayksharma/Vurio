#include "adjustments/blend.hpp"
#include <algorithm>
#include <cmath>

namespace MediaDedup::Adjustments::Blend
{
    namespace
    {
        enum class Mode
        {
            Normal, Multiply, Screen, Overlay, SoftLight, HardLight, Darken, Lighten, Difference, Exclusion,
            ColorBurn, ColorDodge, Hue, Saturation, Color, Luminosity, Add, LinearAdd, Unknown
        };

        const std::vector<std::pair<std::string, Mode>> &table()
        {
            static const std::vector<std::pair<std::string, Mode>> t = {
                {"normal", Mode::Normal},         {"multiply", Mode::Multiply},   {"screen", Mode::Screen},
                {"overlay", Mode::Overlay},       {"soft_light", Mode::SoftLight}, {"hard_light", Mode::HardLight},
                {"darken", Mode::Darken},         {"lighten", Mode::Lighten},     {"difference", Mode::Difference},
                {"exclusion", Mode::Exclusion},   {"color_burn", Mode::ColorBurn}, {"color_dodge", Mode::ColorDodge},
                {"hue", Mode::Hue},               {"saturation", Mode::Saturation}, {"color", Mode::Color},
                {"luminosity", Mode::Luminosity}, {"add", Mode::Add},             {"linear_add", Mode::LinearAdd}};
            return t;
        }

        Mode modeOf(const std::string &name)
        {
            for (const auto &p : table())
                if (p.first == name)
                    return p.second;
            return Mode::Unknown;
        }

        inline float clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

        // sRGB transfer tables, read with linear interpolation.
        constexpr int kLightSize = 4096;
        struct LightTables
        {
            std::vector<float> decode, encode;
            LightTables() : decode(kLightSize + 1), encode(kLightSize + 1)
            {
                for (int i = 0; i <= kLightSize; ++i)
                {
                    double x = static_cast<double>(i) / kLightSize;
                    decode[static_cast<size_t>(i)] =
                        static_cast<float>(x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4));
                    encode[static_cast<size_t>(i)] =
                        static_cast<float>(x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055);
                }
            }
        };
        const LightTables &light()
        {
            static const LightTables t;
            return t;
        }
        inline float through(const std::vector<float> &table, float v)
        {
            float x = clamp01(v) * kLightSize;
            int i = std::min(kLightSize - 1, static_cast<int>(x));
            float f = x - static_cast<float>(i);
            return table[static_cast<size_t>(i)] * (1.f - f) + table[static_cast<size_t>(i) + 1] * f;
        }
        void throughMat(const std::vector<float> &table, cv::Mat &m)
        {
            CV_Assert(m.depth() == CV_32F);
            const int n = m.cols * m.channels();
            for (int y = 0; y < m.rows; ++y)
            {
                float *row = m.ptr<float>(y);
                for (int i = 0; i < n; ++i)
                    row[i] = through(table, row[i]);
            }
        }

        inline float hardLight(float b, float t)
        {
            return t <= 0.5f ? 2.f * t * b : 1.f - 2.f * (1.f - t) * (1.f - b);
        }

        inline float softLight(float b, float t)
        {
            if (t <= 0.5f)
                return b - (1.f - 2.f * t) * b * (1.f - b);
            float d = b <= 0.25f ? ((16.f * b - 12.f) * b + 4.f) * b : std::sqrt(b);
            return b + (2.f * t - 1.f) * (d - b);
        }

        inline float separable(Mode m, float b, float t)
        {
            switch (m)
            {
            case Mode::Normal: return t;
            case Mode::Multiply: return b * t;
            case Mode::Screen: return b + t - b * t;
            case Mode::Overlay: return hardLight(t, b);
            case Mode::SoftLight: return softLight(b, t);
            case Mode::HardLight: return hardLight(b, t);
            case Mode::Darken: return std::min(b, t);
            case Mode::Lighten: return std::max(b, t);
            case Mode::Difference: return std::fabs(b - t);
            case Mode::Exclusion: return b + t - 2.f * b * t;
            case Mode::ColorBurn:
                if (b >= 1.f) return 1.f;
                if (t <= 0.f) return 0.f;
                return 1.f - std::min(1.f, (1.f - b) / t);
            case Mode::ColorDodge:
                if (b <= 0.f) return 0.f;
                if (t >= 1.f) return 1.f;
                return std::min(1.f, b / (1.f - t));
            case Mode::Add: return b + t;
            case Mode::LinearAdd:
                return through(light().encode, through(light().decode, b) + through(light().decode, t));
            default: return t;
            }
        }

        // W3C non-separable helpers on RGB (the frame is BGR; callers swap).
        inline float lum(const cv::Vec3f &c) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

        inline cv::Vec3f clipColor(cv::Vec3f c)
        {
            float l = lum(c);
            float n = std::min({c[0], c[1], c[2]});
            float x = std::max({c[0], c[1], c[2]});
            if (n < 0.f)
                for (int i = 0; i < 3; ++i)
                    c[i] = l + (c[i] - l) * l / (l - n + 1e-12f);
            if (x > 1.f)
                for (int i = 0; i < 3; ++i)
                    c[i] = l + (c[i] - l) * (1.f - l) / (x - l + 1e-12f);
            return c;
        }

        inline cv::Vec3f setLum(cv::Vec3f c, float l)
        {
            float d = l - lum(c);
            return clipColor(cv::Vec3f(c[0] + d, c[1] + d, c[2] + d));
        }

        inline float sat(const cv::Vec3f &c) { return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}); }

        inline cv::Vec3f setSat(cv::Vec3f c, float s)
        {
            int imax = 0, imin = 0;
            for (int i = 1; i < 3; ++i)
            {
                if (c[i] > c[imax]) imax = i;
                if (c[i] < c[imin]) imin = i;
            }
            if (imax == imin)
                return cv::Vec3f(0, 0, 0);
            int imid = 3 - imax - imin;
            cv::Vec3f out(0, 0, 0);
            float range = c[imax] - c[imin];
            out[imid] = (c[imid] - c[imin]) * s / range;
            out[imax] = s;
            out[imin] = 0.f;
            return out;
        }

        inline cv::Vec3f rgb(const cv::Vec3f &bgr) { return cv::Vec3f(bgr[2], bgr[1], bgr[0]); }

        cv::Vec3f nonSeparable(Mode m, const cv::Vec3f &b_bgr, const cv::Vec3f &t_bgr)
        {
            cv::Vec3f b = rgb(b_bgr), t = rgb(t_bgr), r;
            switch (m)
            {
            case Mode::Hue: r = setLum(setSat(t, sat(b)), lum(b)); break;
            case Mode::Saturation: r = setLum(setSat(b, sat(t)), lum(b)); break;
            case Mode::Color: r = setLum(t, lum(b)); break;
            case Mode::Luminosity: r = setLum(b, lum(t)); break;
            default: r = t; break;
            }
            return rgb(r);
        }

        bool isSeparable(Mode m)
        {
            return m != Mode::Hue && m != Mode::Saturation && m != Mode::Color && m != Mode::Luminosity;
        }
    }

    float toLinear(float gamma) { return through(light().decode, gamma); }
    float toGamma(float linear) { return through(light().encode, linear); }
    void toLinear(cv::Mat &pixels) { throughMat(light().decode, pixels); }
    void toGamma(cv::Mat &pixels) { throughMat(light().encode, pixels); }

    const std::vector<std::string> &modes()
    {
        static const std::vector<std::string> names = []
        {
            std::vector<std::string> v;
            for (const auto &p : table())
                v.push_back(p.first);
            return v;
        }();
        return names;
    }

    bool isMode(const std::string &name) { return modeOf(name) != Mode::Unknown; }

    cv::Vec3f blendPixel(const std::string &mode, const cv::Vec3f &b, const cv::Vec3f &t)
    {
        Mode m = modeOf(mode);
        // PIPE-COMPILE-1 §4: a blend mode is defined on encoded values in
        // 0..1, so its *inputs* are clipped; its result is not.
        const cv::Vec3f cb(clamp01(b[0]), clamp01(b[1]), clamp01(b[2])), ct(clamp01(t[0]), clamp01(t[1]), clamp01(t[2]));
        if (isSeparable(m))
            return cv::Vec3f(separable(m, cb[0], ct[0]), separable(m, cb[1], ct[1]), separable(m, cb[2], ct[2]));
        return nonSeparable(m, cb, ct);
    }

    void apply(const std::string &mode, const cv::Mat &base, const cv::Mat &top, cv::Mat &out)
    {
        Mode m = modeOf(mode);
        CV_Assert(base.type() == CV_32FC3 && top.type() == CV_32FC3 && base.size() == top.size());
        if (m == Mode::Normal || m == Mode::Unknown)
        {
            top.copyTo(out);
            return;
        }
        cv::Mat result(base.size(), CV_32FC3);
        const int rows = base.rows, cols = base.cols;
        if (isSeparable(m))
        {
            for (int y = 0; y < rows; ++y)
            {
                const float *pb = base.ptr<float>(y);
                const float *pt = top.ptr<float>(y);
                float *po = result.ptr<float>(y);
                for (int i = 0; i < cols * 3; ++i)
                    po[i] = separable(m, clamp01(pb[i]), clamp01(pt[i]));
            }
        }
        else
        {
            for (int y = 0; y < rows; ++y)
            {
                const cv::Vec3f *pb = base.ptr<cv::Vec3f>(y);
                const cv::Vec3f *pt = top.ptr<cv::Vec3f>(y);
                cv::Vec3f *po = result.ptr<cv::Vec3f>(y);
                for (int x = 0; x < cols; ++x)
                {
                    const cv::Vec3f cb(clamp01(pb[x][0]), clamp01(pb[x][1]), clamp01(pb[x][2]));
                    const cv::Vec3f ct(clamp01(pt[x][0]), clamp01(pt[x][1]), clamp01(pt[x][2]));
                    po[x] = nonSeparable(m, cb, ct);
                }
            }
        }
        out = result;
    }
}
