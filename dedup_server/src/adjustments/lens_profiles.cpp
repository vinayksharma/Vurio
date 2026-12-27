#include "adjustments/lens_profiles.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace MediaDedup::Adjustments
{
    namespace
    {
        const char *kEmbedded =
#include "lens_profiles.inc"
            ;

        std::string lower(std::string s)
        {
            for (char &c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        // "Canon EOS 20D" and "EOS 20D" are one camera: the maker's name at
        // the front of a model does not count.
        std::string modelKey(const std::string &maker, const std::string &model)
        {
            std::string m = LensProfiles::compact(model);
            const std::string k = LensProfiles::compact(maker.substr(0, maker.find(' ')));
            if (!k.empty() && m.size() > k.size() && m.rfind(k, 0) == 0)
                m.erase(0, k.size());
            return m;
        }

        std::string makerKey(const std::string &maker) { return LensProfiles::compact(maker.substr(0, maker.find(' '))); }

        // A fixed-lens camera's mount is its own, written in lower case.
        bool fixedMount(const std::string &mount)
        {
            return !mount.empty() && std::islower(static_cast<unsigned char>(mount[0]));
        }

        double r6(double v) { return std::round(v * 1e6) / 1e6; }
    }

    std::string LensProfiles::compact(const std::string &name)
    {
        std::string out;
        for (char c : name)
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '.')
                out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }

    double LensProfiles::Lens::minFocal() const
    {
        double f = 1e9;
        for (const auto *rows : {&d, &t, &v})
            for (const auto &row : *rows)
                f = std::min(f, row[0]);
        return f;
    }

    double LensProfiles::Lens::maxFocal() const
    {
        double f = 0;
        for (const auto *rows : {&d, &t, &v})
            for (const auto &row : *rows)
                f = std::max(f, row[0]);
        return f;
    }

    const LensProfiles &LensProfiles::instance()
    {
        static const LensProfiles profiles{std::string(kEmbedded)};
        return profiles;
    }

    LensProfiles::LensProfiles(const std::string &json_text)
    {
        const nlohmann::json doc = nlohmann::json::parse(json_text, nullptr, false);
        if (!doc.is_object())
            return;
        source_ = doc.value("source", std::string());
        if (doc.contains("mounts"))
            for (const auto &[mount, others] : doc["mounts"].items())
                compat_[mount] = others.get<std::vector<std::string>>();
        for (const auto &c : doc.value("cameras", nlohmann::json::array()))
        {
            if (!c.is_array() || c.size() < 4)
                continue;
            Camera cam;
            cam.maker = c[0].get<std::string>();
            cam.mount = c[2].get<std::string>();
            cam.crop = c[3].get<double>();
            cam.models.push_back(c[1].get<std::string>());
            for (size_t i = 4; i < c.size(); ++i)
                cam.models.push_back(c[i].get<std::string>());
            cameras_.push_back(std::move(cam));
        }
        for (const auto &l : doc.value("lenses", nlohmann::json::array()))
        {
            Lens lens;
            lens.maker = l.value("maker", std::string());
            lens.model = l.value("model", std::string());
            lens.names = l.value("names", std::vector<std::string>());
            lens.mounts = l.value("mounts", std::vector<std::string>());
            lens.crop = l.value("crop", 1.0);
            lens.aspect = l.value("aspect", 1.5);
            lens.d = l.value("d", std::vector<std::vector<double>>());
            lens.t = l.value("t", std::vector<std::vector<double>>());
            lens.v = l.value("v", std::vector<std::vector<double>>());
            if (!lens.model.empty())
                lenses_.push_back(std::move(lens));
        }
    }

    const LensProfiles::Camera *LensProfiles::findCamera(const LensQuery &q) const
    {
        const std::string maker = makerKey(q.make), model = modelKey(q.make, q.model);
        if (model.empty())
            return nullptr;
        for (const Camera &c : cameras_)
        {
            if (!maker.empty() && makerKey(c.maker) != maker)
                continue;
            for (const std::string &m : c.models)
                if (modelKey(c.maker, m) == model)
                    return &c;
        }
        return nullptr;
    }

    bool LensProfiles::fits(const Lens &lens, const Camera &camera) const
    {
        // Calibrated on a sensor at least as large (a smaller one never
        // saw the edge of this camera's picture).
        if (lens.crop > camera.crop * 1.02)
            return false;
        auto it = compat_.find(camera.mount);
        for (const std::string &m : lens.mounts)
        {
            if (m == camera.mount)
                return true;
            if (!fixedMount(camera.mount) && it != compat_.end() && m != "Generic" &&
                std::find(it->second.begin(), it->second.end(), m) != it->second.end())
                return true;
        }
        return false;
    }

    LensMatch LensProfiles::match(const LensQuery &q, const std::string &chosen) const
    {
        LensMatch out;
        const Camera *camera = findCamera(q);
        if (!camera)
        {
            out.message = q.model.empty() ? "The photograph does not say which camera took it."
                                          : "No profile for the camera \"" + q.model + "\".";
            return out;
        }
        out.camera = camera->maker + " " + camera->models.front();
        if (lower(camera->models.front()).rfind(lower(camera->maker), 0) == 0)
            out.camera = camera->models.front();

        std::vector<const Lens *> fitting;
        for (const Lens &l : lenses_)
            if (fits(l, *camera))
                fitting.push_back(&l);

        // A lens can be in the data more than once, calibrated on sensors
        // of different sizes: the one nearest this camera's is used.
        auto nearer = [&](const Lens *l, const Lens *than) {
            return !than || std::fabs(l->crop - camera->crop) < std::fabs(than->crop - camera->crop);
        };
        const Lens *lens = nullptr;
        if (!chosen.empty())
        {
            for (const Lens *l : fitting)
                if (l->model == chosen && nearer(l, lens))
                    lens = l;
            if (!lens)
            {
                out.message = "No lens \"" + chosen + "\" for this camera.";
                return out;
            }
        }
        else if (fixedMount(camera->mount))
        {
            // A camera with its lens built in. Several entries: the one
            // whose calibrated range holds the focal length.
            for (const Lens *l : fitting)
                if (!lens || (q.focal > 0 && l->minFocal() <= q.focal * 1.02 && l->maxFocal() >= q.focal * 0.98))
                    lens = l;
        }
        else
        {
            const std::string want = compact(q.lens);
            size_t best = 0;
            for (const Lens *l : fitting)
            {
                std::vector<std::string> names = l->names;
                names.push_back(l->model);
                for (const std::string &n : names)
                {
                    // With and without the maker's name in front.
                    for (const std::string &key : {compact(n), modelKey(l->maker, n)})
                    {
                        if (key.size() < 6 || want.size() < 6)
                            continue;
                        const bool same = key == want;
                        const bool part = want.find(key) != std::string::npos || key.find(want) != std::string::npos;
                        const size_t score = same ? 1000000 : (part ? std::min(key.size(), want.size()) : 0);
                        if (score > best || (score > 0 && score == best && nearer(l, lens)))
                        {
                            best = score;
                            lens = l;
                        }
                    }
                }
            }
        }
        if (!lens)
        {
            // What could have been on the camera: lenses for its mount
            // whose calibrations cover the focal length.
            for (const Lens *l : fitting)
                if (q.focal <= 0 || (l->minFocal() <= q.focal * 1.02 && l->maxFocal() >= q.focal * 0.98))
                    out.candidates.push_back(l->model);
            std::sort(out.candidates.begin(), out.candidates.end());
            out.candidates.erase(std::unique(out.candidates.begin(), out.candidates.end()), out.candidates.end());
            out.message = q.lens.empty() ? "The photograph does not say which lens was used."
                                         : "No profile for the lens \"" + q.lens + "\".";
            return out;
        }
        out.lens = lens->model;
        // The lens as calibrated on other sensors supplies what the
        // nearest calibration lacks, nearest first.
        std::vector<const Lens *> same;
        for (const Lens *l : fitting)
            if (l->model == lens->model)
                same.push_back(l);
        std::stable_sort(same.begin(), same.end(), [&](const Lens *a, const Lens *b) {
            return std::fabs(a->crop - camera->crop) < std::fabs(b->crop - camera->crop);
        });
        for (const Lens *l : same)
            fill(*l, *camera, q, out);
        out.found = out.distortion || out.colour || out.vignetting;
        if (!out.found)
            out.message = "The profile for \"" + lens->model + "\" has nothing for this photograph.";
        else
        {
            std::string missing;
            for (const auto &[have, what] : {std::pair<bool, const char *>{out.distortion, "distortion"},
                                             {out.colour, "colour fringes"},
                                             {out.vignetting, "vignetting"}})
                if (!have)
                    missing += std::string(missing.empty() ? "" : " or ") + what;
            if (!missing.empty())
                out.message = "The profile has no " + missing + ".";
        }
        return out;
    }

    void LensProfiles::fill(const Lens &lens, const Camera &camera, const LensQuery &q, LensMatch &out) const
    {
        const double f = q.focal > 0 ? q.focal : lens.minFocal();
        const double longer = std::max(q.width, q.height), shorter = std::max(1.0, std::min(q.width, q.height));
        const double a_img = longer / shorter;
        const double q_crop = lens.crop / camera.crop;
        const double s = q_crop * std::sqrt(1 + lens.aspect * lens.aspect) / std::sqrt(1 + a_img * a_img);

        // Linear between the calibrations on either side of f.
        auto at = [f](const std::vector<std::vector<double>> &rows) {
            std::vector<double> v = rows.front();
            if (f <= rows.front()[0])
                return v;
            if (f >= rows.back()[0])
                return rows.back();
            for (size_t i = 1; i < rows.size(); ++i)
                if (f <= rows[i][0])
                {
                    const double span = rows[i][0] - rows[i - 1][0];
                    const double w = span > 0 ? (f - rows[i - 1][0]) / span : 0;
                    for (size_t k = 0; k < v.size(); ++k)
                        v[k] = rows[i - 1][k] + w * (rows[i][k] - rows[i - 1][k]);
                    return v;
                }
            return v;
        };

        nlohmann::json &p = out.params;
        if (!lens.d.empty() && !out.distortion)
        {
            const auto row = at(lens.d);
            const double d = 1 - row[1] - row[2] - row[3];
            if (std::fabs(d) > 1e-6)
            {
                p["distortion_r3"] = r6(row[1] * s * s * s / d);
                p["distortion"] = r6(row[2] * s * s / d);
                p["distortion_r1"] = r6(row[3] * s / d);
                out.distortion = true;
            }
        }
        if (!lens.t.empty() && !out.colour)
        {
            const auto row = at(lens.t);
            p["ca_red"] = r6(row[1] - 1);
            p["ca_blue"] = r6(row[2] - 1);
            p["ca_red_edge"] = r6(row[3] * s * s);
            p["ca_blue_edge"] = r6(row[4] * s * s);
            out.colour = true;
        }
        if (!lens.v.empty() && q.aperture > 0 && !out.vignetting)
        {
            const double lo = lens.minFocal(), span = lens.maxFocal() - lo;
            const double distance = q.distance > 0 ? q.distance : 1000.0;
            auto pos = [&](double focal, double aperture, double dist, double out3[3]) {
                out3[0] = span > 0 ? (focal - lo) / span : 0;
                out3[1] = 4.0 / aperture;
                out3[2] = 0.1 / dist;
            };
            double here[3];
            pos(f, q.aperture, distance, here);
            double k[3] = {0, 0, 0}, total = 0, nearest = 1e9;
            bool exact = false;
            for (const auto &row : lens.v)
            {
                double there[3];
                pos(row[0], row[1], row[2], there);
                const double dist = std::sqrt((here[0] - there[0]) * (here[0] - there[0]) + (here[1] - there[1]) * (here[1] - there[1]) +
                                              (here[2] - there[2]) * (here[2] - there[2]));
                nearest = std::min(nearest, dist);
                if (dist < 1e-4)
                {
                    k[0] = row[3], k[1] = row[4], k[2] = row[5];
                    exact = true;
                    break;
                }
                const double w = 1.0 / std::pow(dist, 3.5);
                for (int i = 0; i < 3; ++i)
                    k[i] += w * row[3 + i];
                total += w;
            }
            if (!exact && total > 0)
                for (double &x : k)
                    x /= total;
            if (exact || (nearest <= 1 && total > 0))
            {
                const double q2 = q_crop * q_crop;
                p["vignetting"] = r6(-k[0] * q2);
                p["vignetting_r4"] = r6(-k[1] * q2 * q2);
                p["vignetting_r6"] = r6(-k[2] * q2 * q2 * q2);
                out.vignetting = true;
            }
        }
    }
}
