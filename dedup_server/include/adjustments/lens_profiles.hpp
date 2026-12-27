#pragma once

// CATCHUP-3: lens profiles. The calibrations are Lensfun's
// (https://lensfun.github.io, CC BY-SA 3.0; assets/lens_profiles), turned
// into one JSON file by scripts/lensfun_to_json.py and embedded in the
// binary. Nothing of the Lensfun library is linked: this file reads the
// data, finds the lens a photograph was taken with, and turns its
// calibration into the numbers of the `lens` tool (tools/lens_tool.hpp),
// which is the only thing that touches pixels. So a chain holds numbers,
// never a lens name to be looked up at render time, and renders the same
// on a server that has no profiles at all.
//
// From Lensfun's models to the tool's (spec/pipeline/v1/rendering.md §6):
// with s = crop_cal/crop_cam · sqrt(1 + A_cal²)/sqrt(1 + A_img²), where A
// is long side over short side of the calibration sensor and of the
// photograph, a Lensfun radius is s times the tool's (1 at the middle of
// the long edge).
//
//   distortion  ptlens a, b, c, with d = 1 − a − b − c:
//               distortion_r3 = a·s³/d, distortion = b·s²/d,
//               distortion_r1 = c·s/d   (poly3 k1 is b; the uniform scale
//               d is dropped, the tool's fill finds its own)
//   colour      poly3 vr, vb, br, bb:  ca_red = vr − 1, ca_blue = vb − 1,
//               ca_red_edge = br·s², ca_blue_edge = bb·s²  (linear kr, kb
//               is vr, vb; the c terms are not carried)
//   vignetting  pa k1..k3, with q = crop_cal/crop_cam:
//               vignetting = −k1·q², vignetting_r4 = −k2·q⁴,
//               vignetting_r6 = −k3·q⁶
//
// Between calibrated focal lengths, distortion and colour are
// interpolated linearly and held at the ends. Vignetting is Lensfun's
// inverse-distance weighting over focal length, aperture and distance
// (power 3.5), and is left out when no calibration is within distance 1.
//
// A lens can be in the data more than once, calibrated on sensors of
// different sizes. Each of the three corrections is taken from the
// calibration nearest the camera's sensor size that has it.

#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace MediaDedup::Adjustments
{
    struct LensQuery
    {
        std::string make, model, lens; // as EXIF has them; lens may be empty
        double focal = 0;              // mm; 0 unknown
        double aperture = 0;           // f-number; 0 unknown
        double distance = 0;           // metres; 0 unknown (taken as far)
        double width = 3, height = 2;  // the photograph's shape
    };

    struct LensMatch
    {
        bool found = false;
        std::string message;                 // why not, or what is missing
        std::string camera, lens;            // the database's names
        std::vector<std::string> candidates; // lenses that fit the camera, when the lens is not known
        nlohmann::json params = nlohmann::json::object(); // for the `lens` tool
        bool distortion = false, colour = false, vignetting = false;
    };

    class LensProfiles
    {
    public:
        static const LensProfiles &instance();
        // For tests: profiles from JSON text in the embedded file's shape.
        explicit LensProfiles(const std::string &json_text);

        // `chosen`: a lens by the database's name, when the user picked one
        // from `candidates`; empty to find it from the query.
        LensMatch match(const LensQuery &query, const std::string &chosen = std::string()) const;

        size_t cameraCount() const { return cameras_.size(); }
        size_t lensCount() const { return lenses_.size(); }
        const std::string &source() const { return source_; }

        // Letters and digits and '.', lower case: what names are compared by.
        static std::string compact(const std::string &name);

    private:
        struct Camera
        {
            std::string maker, mount;
            std::vector<std::string> models;
            double crop = 1;
        };
        struct Lens
        {
            std::string maker, model;
            std::vector<std::string> names, mounts;
            double crop = 1, aspect = 1.5;
            std::vector<std::vector<double>> d, t, v;
            double minFocal() const;
            double maxFocal() const;
        };
        const Camera *findCamera(const LensQuery &q) const;
        bool fits(const Lens &lens, const Camera &camera) const;
        // Adds to `out` what this calibration has and `out` still lacks.
        void fill(const Lens &lens, const Camera &camera, const LensQuery &q, LensMatch &out) const;

        std::string source_;
        std::vector<Camera> cameras_;
        std::vector<Lens> lenses_;
        std::map<std::string, std::vector<std::string>> compat_;
    };
}
