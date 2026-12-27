#include "adjustments/tools/lens_tool.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace MediaDedup::Adjustments
{
    namespace
    {
        const char *const kNumbers[] = {"distortion",  "distortion_r3", "distortion_r1", "ca_red",        "ca_blue",
                                        "ca_red_edge", "ca_blue_edge",  "vignetting",    "vignetting_r4", "vignetting_r6"};
    }

    LensTool::LensTool()
    {
        descriptor_.id = kId;
        descriptor_.domain = ToolDomain::Linear;
        descriptor_.label = "Lens";
        descriptor_.category = ToolCategory::Geometry;
        descriptor_.icon = "camera.aperture";
        descriptor_.lane_allowed = false;
        descriptor_.summary = "d {distortion:+.3f} · v {vignetting:+.2f}";
        text("profile", "Profile", "");
        flag("fill", "Fill the frame", true);
        group("Distortion");
        number("distortion", "Distortion", -1, 1, 0, 0.001);
        number("distortion_r3", "Edge term", -1, 1, 0, 0.001);
        number("distortion_r1", "Linear term", -1, 1, 0, 0.001);
        group("Colour fringes");
        number("ca_red", "Red", -0.02, 0.02, 0, 0.0001);
        number("ca_blue", "Blue", -0.02, 0.02, 0, 0.0001);
        number("ca_red_edge", "Red, edge", -0.02, 0.02, 0, 0.0001);
        number("ca_blue_edge", "Blue, edge", -0.02, 0.02, 0, 0.0001);
        group("Vignetting");
        number("vignetting", "Vignetting", -4, 4, 0, 0.01);
        number("vignetting_r4", "Mid term", -8, 8, 0, 0.01);
        number("vignetting_r6", "Corner term", -8, 8, 0, 0.01);
        group(nullptr);
    }

    bool LensTool::isIdentity(const ToolState &state) const
    {
        const ParamState &s = as(state);
        for (const char *id : kNumbers)
            if (std::fabs(s.number(id)) > 1e-12)
                return false;
        return true;
    }

    nlohmann::json LensTool::withinLimits(const nlohmann::json &params) const
    {
        nlohmann::json out = params;
        for (const ParamSpec &p : descriptor_.params)
            if (out.contains(p.id) && out[p.id].is_number())
                out[p.id] = std::clamp(out[p.id].get<double>(), p.min, p.max);
        return out;
    }

    cv::Point2d LensTool::distort(cv::Point2d x, double a, double b, double c)
    {
        const double r2 = x.x * x.x + x.y * x.y, r = std::sqrt(r2);
        const double f = 1 + c * r + b * r2 + a * r2 * r;
        return {x.x * f, x.y * f};
    }

    double LensTool::fillScale(double hx, double hy, double a, double b, double c)
    {
        if (a == 0 && b == 0 && c == 0)
            return 1.0;
        constexpr int kPerHalfSide = 16;
        const double tx = hx * (1 + 1e-9), ty = hy * (1 + 1e-9);
        const double corner = std::hypot(hx, hy);
        // Every border point reads inside the base, and the radial map
        // still grows at the corner (past that the picture folds over).
        auto ok = [&](double k) {
            const double r = k * corner;
            if (1 + 2 * c * r + 3 * b * r * r + 4 * a * r * r * r <= 0)
                return false;
            for (int i = -kPerHalfSide; i <= kPerHalfSide; ++i)
            {
                const double t = static_cast<double>(i) / kPerHalfSide;
                for (const cv::Point2d &u :
                     {cv::Point2d(t * hx, -hy), cv::Point2d(t * hx, hy), cv::Point2d(-hx, t * hy), cv::Point2d(hx, t * hy)})
                {
                    const cv::Point2d p = distort({u.x * k, u.y * k}, a, b, c);
                    if (std::fabs(p.x) > tx || std::fabs(p.y) > ty)
                        return false;
                }
            }
            return true;
        };
        // The first k, going up from 0.5 in steps of 1/64, that fails; then
        // the edge between it and the step before, by bisection.
        constexpr double kLow = 0.5, kHigh = 2.0, kStep = 1.0 / 64;
        if (!ok(kLow))
            return kLow;
        double lo = kLow, hi = kHigh;
        bool failed = false;
        for (double k = kLow + kStep; k <= kHigh + 1e-12; k += kStep)
        {
            if (!ok(k))
            {
                hi = k;
                failed = true;
                break;
            }
            lo = k;
        }
        if (!failed)
            return kHigh;
        for (int it = 0; it < 48; ++it)
        {
            const double mid = 0.5 * (lo + hi);
            (ok(mid) ? lo : hi) = mid;
        }
        return lo;
    }

    void LensTool::apply(const ToolState &state, Frame &io, const RenderContext &) const
    {
        const ParamState &s = as(state);
        if (io.empty() || isIdentity(state))
            return;
        const double b = s.number("distortion"), a = s.number("distortion_r3"), c = s.number("distortion_r1");
        const double cr = s.number("ca_red"), cb = s.number("ca_blue"), er = s.number("ca_red_edge"), eb = s.number("ca_blue_edge");
        const double v1 = s.number("vignetting"), v2 = s.number("vignetting_r4"), v3 = s.number("vignetting_r6");
        const bool vignette = v1 != 0 || v2 != 0 || v3 != 0;
        const bool bend = a != 0 || b != 0 || c != 0;
        const bool fringes = cr != 0 || cb != 0 || er != 0 || eb != 0;

        // The base as this frame holds it.
        const cv::Matx33d m = io.base_to_canvas, inv = m.inv();
        const cv::Matx22d j = io.jacobian(0.5, 0.5);
        const double bw = std::hypot(j(0, 0), j(1, 0)), bh = std::hypot(j(0, 1), j(1, 1));
        const double shorter = std::max(1e-9, std::min(bw, bh));
        const double hx = bw / shorter, hy = bh / shorter;
        const double corner2 = hx * hx + hy * hy;
        const int w = io.width(), h = io.height();

        // Canvas pixel centre → u.
        auto toU = [&](double px, double py) {
            double d = inv(2, 0) * px + inv(2, 1) * py + inv(2, 2);
            if (std::fabs(d) < 1e-12)
                d = 1e-12;
            const double nx = (inv(0, 0) * px + inv(0, 1) * py + inv(0, 2)) / d;
            const double ny = (inv(1, 0) * px + inv(1, 1) * py + inv(1, 2)) / d;
            return cv::Point2d(2 * hx * (nx - 0.5), 2 * hy * (ny - 0.5));
        };
        auto toCanvas = [&](cv::Point2d u) {
            const double nx = u.x / (2 * hx) + 0.5, ny = u.y / (2 * hy) + 0.5;
            double d = m(2, 0) * nx + m(2, 1) * ny + m(2, 2);
            if (std::fabs(d) < 1e-12)
                d = 1e-12;
            return cv::Point2d((m(0, 0) * nx + m(0, 1) * ny + m(0, 2)) / d, (m(1, 0) * nx + m(1, 1) * ny + m(1, 2)) / d);
        };

        if (vignette)
        {
            cv::parallel_for_(cv::Range(0, h), [&](const cv::Range &range) {
                for (int y = range.start; y < range.end; ++y)
                {
                    cv::Vec3f *row = io.pixels.ptr<cv::Vec3f>(y);
                    for (int x = 0; x < w; ++x)
                    {
                        const cv::Point2d u = toU(x + 0.5, y + 0.5);
                        const double p2 = (u.x * u.x + u.y * u.y) / corner2;
                        const float g = static_cast<float>(1.0 / std::max(0.1, 1 - v1 * p2 - v2 * p2 * p2 - v3 * p2 * p2 * p2));
                        row[x] *= g;
                    }
                }
            });
        }
        if (!bend && !fringes)
            return;

        const double k = s.number("fill", 1) != 0 ? fillScale(hx, hy, a, b, c) : 1.0;
        // Blue, green, red: OpenCV's order.
        const double shift[3] = {cb, 0, cr}, edge[3] = {eb, 0, er};
        const int planes = fringes ? 3 : 1;
        cv::Mat mx[3], my[3];
        for (int p = 0; p < planes; ++p)
        {
            mx[p].create(h, w, CV_32FC1);
            my[p].create(h, w, CV_32FC1);
        }
        cv::parallel_for_(cv::Range(0, h), [&](const cv::Range &range) {
            for (int y = range.start; y < range.end; ++y)
                for (int x = 0; x < w; ++x)
                {
                    const cv::Point2d u = toU(x + 0.5, y + 0.5);
                    const cv::Point2d g = distort({u.x * k, u.y * k}, a, b, c);
                    if (!fringes)
                    {
                        const cv::Point2d q = toCanvas(g);
                        mx[0].at<float>(y, x) = static_cast<float>(q.x - 0.5);
                        my[0].at<float>(y, x) = static_cast<float>(q.y - 0.5);
                        continue;
                    }
                    const double r2 = g.x * g.x + g.y * g.y;
                    for (int p = 0; p < 3; ++p)
                    {
                        const double f = 1 + shift[p] + edge[p] * r2;
                        const cv::Point2d q = toCanvas({g.x * f, g.y * f});
                        mx[p].at<float>(y, x) = static_cast<float>(q.x - 0.5);
                        my[p].at<float>(y, x) = static_cast<float>(q.y - 0.5);
                    }
                }
        });
        // The edge is repeated for the filter's reach (black there would
        // ring into the last rows); a place outside the picture is black.
        auto blackOutside = [&](cv::Mat &plane, const cv::Mat &sx, const cv::Mat &sy) {
            cv::Mat outside = (sx < -0.5f) | (sx > w - 0.5f) | (sy < -0.5f) | (sy > h - 0.5f);
            plane.setTo(cv::Scalar::all(0), outside);
        };
        cv::Mat out;
        if (!fringes)
        {
            cv::remap(io.pixels, out, mx[0], my[0], cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);
            blackOutside(out, mx[0], my[0]);
        }
        else
        {
            cv::Mat in[3], moved[3];
            cv::split(io.pixels, in);
            for (int p = 0; p < 3; ++p)
            {
                cv::remap(in[p], moved[p], mx[p], my[p], cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);
                blackOutside(moved[p], mx[p], my[p]);
            }
            cv::merge(moved, 3, out);
        }
        io.pixels = out;
    }
}
