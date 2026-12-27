// CHAIN-6 (docs/todo_tool_chain.md §8, §12): export writes a NEW file and
// nothing else — never overwrites, names in sequence, EXIF carried over
// upright and without the thumbnail, no sidecar beside the export, and an
// export dropped into a registered location is just one more file for the
// scan to find.
#include <gtest/gtest.h>
#include <libexif/exif-data.h>
#include <tiffio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <map>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <unistd.h>
#include <sys/stat.h>
#include "adjustments/adjustment_document.hpp"
#include "adjustments/chain_engine.hpp"
#include "adjustments/export_models.hpp"
#include "adjustments/export_renderer.hpp"
#include "adjustments/preview_session.hpp"
#include "adjustments/tool_registry.hpp"
#include "filesmanager/file_scanner.hpp"

namespace fs = std::filesystem;
using namespace MediaDedup::Adjustments;

namespace
{
    std::vector<uint8_t> readAll(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    void writeAll(const std::string &path, const std::vector<uint8_t> &bytes)
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    // A camera-like EXIF block built with libexif itself: Make, Model,
    // Orientation 6 (rotate 90 CW), ExposureTime, a Software tag the
    // export must replace, and a thumbnail. Returned as the APP1 payload.
    std::vector<uint8_t> cameraExif(uint16_t orientation)
    {
        ExifData *ed = exif_data_new();
        exif_data_set_byte_order(ed, EXIF_BYTE_ORDER_INTEL);
        ExifMem *mem = exif_mem_new_default();
        auto add_ascii = [&](ExifIfd ifd, ExifTag tag, const char *text) {
            ExifEntry *e = exif_entry_new_mem(mem);
            e->tag = tag;
            e->format = EXIF_FORMAT_ASCII;
            e->components = std::strlen(text) + 1;
            e->size = static_cast<unsigned>(e->components);
            e->data = static_cast<unsigned char *>(exif_mem_alloc(mem, e->size));
            std::memcpy(e->data, text, e->size);
            exif_content_add_entry(ed->ifd[ifd], e);
            exif_entry_unref(e);
        };
        auto add_short = [&](ExifIfd ifd, ExifTag tag, uint16_t v) {
            ExifEntry *e = exif_entry_new_mem(mem);
            e->tag = tag;
            e->format = EXIF_FORMAT_SHORT;
            e->components = 1;
            e->size = 2;
            e->data = static_cast<unsigned char *>(exif_mem_alloc(mem, 2));
            exif_set_short(e->data, EXIF_BYTE_ORDER_INTEL, v);
            exif_content_add_entry(ed->ifd[ifd], e);
            exif_entry_unref(e);
        };
        auto add_rational = [&](ExifIfd ifd, ExifTag tag, uint32_t num, uint32_t den) {
            ExifEntry *e = exif_entry_new_mem(mem);
            e->tag = tag;
            e->format = EXIF_FORMAT_RATIONAL;
            e->components = 1;
            e->size = 8;
            e->data = static_cast<unsigned char *>(exif_mem_alloc(mem, 8));
            exif_set_rational(e->data, EXIF_BYTE_ORDER_INTEL, ExifRational{num, den});
            exif_content_add_entry(ed->ifd[ifd], e);
            exif_entry_unref(e);
        };
        add_ascii(EXIF_IFD_0, EXIF_TAG_MAKE, "Vurio Test Cameras");
        add_ascii(EXIF_IFD_0, EXIF_TAG_MODEL, "VT-1");
        add_ascii(EXIF_IFD_0, EXIF_TAG_SOFTWARE, "Camera Firmware 1.0");
        add_ascii(EXIF_IFD_0, EXIF_TAG_DATE_TIME, "2026:10:11 12:00:00");
        add_short(EXIF_IFD_0, EXIF_TAG_ORIENTATION, orientation);
        add_rational(EXIF_IFD_EXIF, EXIF_TAG_EXPOSURE_TIME, 1, 250);
        add_rational(EXIF_IFD_EXIF, EXIF_TAG_FNUMBER, 28, 10);
        add_short(EXIF_IFD_EXIF, EXIF_TAG_ISO_SPEED_RATINGS, 400);
        add_ascii(EXIF_IFD_EXIF, EXIF_TAG_DATE_TIME_ORIGINAL, "2026:10:11 12:00:00");
        add_rational(EXIF_IFD_GPS, static_cast<ExifTag>(EXIF_TAG_GPS_ALTITUDE), 1234, 10);
        // A tiny JPEG as the thumbnail.
        cv::Mat thumb(8, 8, CV_8UC3, cv::Scalar(10, 20, 30));
        std::vector<uchar> tjpg;
        cv::imencode(".jpg", thumb, tjpg);
        ed->data = static_cast<unsigned char *>(exif_mem_alloc(mem, static_cast<unsigned>(tjpg.size())));
        std::memcpy(ed->data, tjpg.data(), tjpg.size());
        ed->size = static_cast<unsigned>(tjpg.size());
        unsigned char *buf = nullptr;
        unsigned len = 0;
        exif_data_save_data(ed, &buf, &len);
        std::vector<uint8_t> out(buf, buf + len);
        free(buf);
        exif_mem_unref(mem);
        exif_data_unref(ed);
        return out;
    }

    // A 640x480 test picture (left half red, right half blue) with EXIF.
    std::vector<uint8_t> sourceJpeg(uint16_t orientation)
    {
        cv::Mat img(480, 640, CV_8UC3, cv::Scalar(0, 0, 200));
        img(cv::Rect(0, 0, 320, 480)) = cv::Scalar(200, 0, 0);
        std::vector<uchar> jpg;
        cv::imencode(".jpg", img, jpg, {cv::IMWRITE_JPEG_QUALITY, 95});
        return ExifTransplant::intoJpeg(std::vector<uint8_t>(jpg.begin(), jpg.end()), cameraExif(orientation));
    }

    struct Parsed
    {
        ExifData *ed = nullptr;
        explicit Parsed(const std::vector<uint8_t> &file)
        {
            ed = exif_data_new();
            exif_data_unset_option(ed, EXIF_DATA_OPTION_FOLLOW_SPECIFICATION);
            exif_data_load_data(ed, file.data(), static_cast<unsigned>(file.size()));
        }
        ~Parsed() { exif_data_unref(ed); }
        std::string text(ExifTag tag) const
        {
            ExifEntry *e = exif_data_get_entry(ed, tag);
            if (!e)
                return "";
            char buf[256] = {0};
            exif_entry_get_value(e, buf, sizeof buf);
            return buf;
        }
        bool has(ExifTag tag) const { return exif_data_get_entry(ed, tag) != nullptr; }
    };

    RenderPlan monochromePlan()
    {
        const char *json = R"({"format":"vurio-adjustments","version":2,"chain":[{"id":"n1","tool":"monochrome","version":1,"params":{}}]})";
        AdjustmentDocument doc;
        std::string error;
        if (!AdjustmentDocument::parse(json, doc, error))
            throw std::runtime_error("parse: " + error);
        RenderPlan plan;
        if (!doc.compile(ToolRegistry::instance(), plan, error))
            throw std::runtime_error("compile: " + error);
        return plan;
    }

    std::set<std::string> listing(const fs::path &folder)
    {
        std::set<std::string> names;
        for (const auto &entry : fs::directory_iterator(folder))
            names.insert(entry.path().filename().string());
        return names;
    }
}

class ExportTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        base_ = fs::temp_directory_path() / ("mds_export_" + std::to_string(::getpid()) + "_" + std::to_string(++counter_));
        fs::remove_all(base_);
        fs::create_directories(base_ / "lib");
        fs::create_directories(base_ / "out");
        source_ = (base_ / "lib" / "IMG_0001.JPG").string();
        writeAll(source_, sourceJpeg(6));
        events_.clear();
        Exporter::instance().configure(
            Exporter::Defaults{"jpeg", 92},
            [](const std::string &path) { return ChainEngine::decodeBgr8(path, 0); },
            [this](const std::string &path, bool ok, const std::string &error) {
                events_.push_back({path, ok, error});
            });
    }
    void TearDown() override
    {
        Exporter::instance().reset();
        fs::remove_all(base_);
    }

    ExportRequest request(const std::string &format = "jpeg")
    {
        ExportRequest r;
        r.file_path = source_;
        r.folder = (base_ / "out").string();
        r.format = format;
        return r;
    }

    struct Event
    {
        std::string path;
        bool ok;
        std::string error;
    };
    static int counter_;
    fs::path base_;
    std::string source_;
    std::vector<Event> events_;
};
int ExportTest::counter_ = 0;

TEST_F(ExportTest, HelpersNormaliseFormatsAndSuffixes)
{
    EXPECT_EQ(Exporter::normalizeFormat("JPG"), "jpeg");
    EXPECT_EQ(Exporter::normalizeFormat("tif"), "tiff");
    EXPECT_EQ(Exporter::normalizeFormat("WebP"), "webp");
    EXPECT_EQ(Exporter::normalizeFormat("heif"), "heic");
    EXPECT_EQ(Exporter::normalizeFormat("avif"), "avif");
    EXPECT_EQ(Exporter::normalizeFormat("bmp"), "");
    EXPECT_EQ(Exporter::extensionFor("heic"), "heic");
    EXPECT_TRUE(Exporter::takesQuality("webp"));
    EXPECT_FALSE(Exporter::takesQuality("png"));
    const auto formats = Exporter::formats();
    ASSERT_GE(formats.size(), 3u);
    EXPECT_EQ(formats[0], "jpeg");
    EXPECT_EQ(Exporter::extensionFor("jpeg"), "jpg");
    EXPECT_EQ(Exporter::extensionFor("tiff"), "tif");
    EXPECT_EQ(Exporter::sanitizeSuffix(""), "edit");
    EXPECT_EQ(Exporter::sanitizeSuffix("  Moody Film. "), "Moody Film");
    EXPECT_EQ(Exporter::sanitizeSuffix("a/b\\c:d"), "a-b-c-d");
}

TEST_F(ExportTest, WritesANewFileAndNeverOverwrites)
{
    const fs::path out = base_ / "out";
    // Something already sits at the third name: it must survive untouched.
    writeAll((out / "IMG_0001-edit (3).jpg").string(), {'k', 'e', 'e', 'p'});

    RenderPlan plan = monochromePlan();
    ExportResult a = Exporter::instance().run(request(), plan);
    ASSERT_EQ(a.outcome, ExportResult::Outcome::Ok) << a.error;
    EXPECT_EQ(fs::path(a.written_path).filename(), "IMG_0001-edit.jpg");
    ExportResult b = Exporter::instance().run(request(), plan);
    ASSERT_EQ(b.outcome, ExportResult::Outcome::Ok) << b.error;
    EXPECT_EQ(fs::path(b.written_path).filename(), "IMG_0001-edit (2).jpg");
    ExportResult c = Exporter::instance().run(request(), plan);
    ASSERT_EQ(c.outcome, ExportResult::Outcome::Ok) << c.error;
    EXPECT_EQ(fs::path(c.written_path).filename(), "IMG_0001-edit (4).jpg");

    EXPECT_EQ(readAll((out / "IMG_0001-edit (3).jpg").string()), std::vector<uint8_t>({'k', 'e', 'e', 'p'}));
    // Exactly the exports and the bystander: no sidecar, no temp file.
    EXPECT_EQ(listing(out), std::set<std::string>({"IMG_0001-edit.jpg", "IMG_0001-edit (2).jpg",
                                                   "IMG_0001-edit (3).jpg", "IMG_0001-edit (4).jpg"}));
    // The source and its folder are untouched.
    EXPECT_EQ(listing(base_ / "lib"), std::set<std::string>({"IMG_0001.JPG"}));
    EXPECT_EQ(readAll(source_), sourceJpeg(6));

    // The picture is the chain applied: monochrome, so the red and blue
    // halves come out as two greys, not two colours.
    cv::Mat exported = cv::imread(a.written_path, cv::IMREAD_COLOR);
    ASSERT_FALSE(exported.empty());
    cv::Vec3b px = exported.at<cv::Vec3b>(exported.rows / 2, exported.cols / 4);
    EXPECT_LE(std::abs(int(px[0]) - int(px[2])), 6);
    ASSERT_EQ(events_.size(), 3u);
    EXPECT_TRUE(events_[0].ok);
}

// EXPORT-1: HEIC, WebP and AVIF, where this build's ImageMagick writes them.
TEST_F(ExportTest, TheNewerFormatsAreWrittenWithTheirExif)
{
    RenderPlan plan = monochromePlan();
    int written = 0;
    for (const std::string format : {"heic", "webp", "avif"})
    {
        const auto formats = Exporter::formats();
        if (std::find(formats.begin(), formats.end(), format) == formats.end())
        {
            ExportResult refused = Exporter::instance().run(request(format), plan);
            EXPECT_EQ(refused.outcome, ExportResult::Outcome::Invalid) << format;
            continue;
        }
        SCOPED_TRACE(format);
        ExportRequest r = request(format);
        r.quality = 80;
        r.dpi = 240;
        ExportResult result = Exporter::instance().run(r, plan);
        ASSERT_EQ(result.outcome, ExportResult::Outcome::Ok) << result.error;
        EXPECT_EQ(fs::path(result.written_path).filename(), "IMG_0001-edit." + format);
        EXPECT_TRUE(result.exif_copied);
        const std::vector<uint8_t> bytes = readAll(result.written_path);
        ASSERT_GT(bytes.size(), 100u);
        // The container says what it is.
        const std::string head(bytes.begin(), bytes.begin() + 16);
        if (format == "webp")
            EXPECT_EQ(head.substr(0, 4) + head.substr(8, 4), "RIFFWEBP");
        else
            EXPECT_EQ(head.substr(4, 4), "ftyp");
        // The camera's EXIF is inside (the model is plain text in the block).
        const std::string all(bytes.begin(), bytes.end());
        EXPECT_NE(all.find("Vurio"), std::string::npos) << "Software tag";
        ++written;
    }
    if (written == 0)
        GTEST_SKIP() << "this ImageMagick build writes none of HEIC, WebP, AVIF";
}

// EXPORT-1: the resolution is a tag in the file; the pixels are the same.
TEST_F(ExportTest, DpiIsWrittenAsATagAndDoesNotResample)
{
    RenderPlan plan = monochromePlan();
    ExportResult plain = Exporter::instance().run(request(), plan);
    ASSERT_EQ(plain.outcome, ExportResult::Outcome::Ok) << plain.error;

    ExportRequest r = request();
    r.dpi = 300;
    ExportResult jpeg = Exporter::instance().run(r, plan);
    ASSERT_EQ(jpeg.outcome, ExportResult::Outcome::Ok) << jpeg.error;
    EXPECT_EQ(jpeg.width, plain.width);
    EXPECT_EQ(jpeg.height, plain.height);
    {
        ExifData *ed = exif_data_new_from_file(jpeg.written_path.c_str());
        ASSERT_NE(ed, nullptr);
        const ExifByteOrder order = exif_data_get_byte_order(ed);
        ExifEntry *x = exif_content_get_entry(ed->ifd[EXIF_IFD_0], EXIF_TAG_X_RESOLUTION);
        ExifEntry *y = exif_content_get_entry(ed->ifd[EXIF_IFD_0], EXIF_TAG_Y_RESOLUTION);
        ExifEntry *unit = exif_content_get_entry(ed->ifd[EXIF_IFD_0], EXIF_TAG_RESOLUTION_UNIT);
        ASSERT_NE(x, nullptr);
        ASSERT_NE(y, nullptr);
        ASSERT_NE(unit, nullptr);
        EXPECT_EQ(exif_get_rational(x->data, order).numerator, 300u);
        EXPECT_EQ(exif_get_rational(x->data, order).denominator, 1u);
        EXPECT_EQ(exif_get_rational(y->data, order).numerator, 300u);
        EXPECT_EQ(exif_get_short(unit->data, order), 2);
        // The rest of the camera's data is still there.
        EXPECT_NE(exif_content_get_entry(ed->ifd[EXIF_IFD_0], EXIF_TAG_MAKE), nullptr);
        exif_data_unref(ed);
    }
    // The JFIF header agrees, wherever the encoder put it.
    {
        const std::vector<uint8_t> bytes = readAll(jpeg.written_path);
        const std::string all(bytes.begin(), bytes.end());
        const size_t at = all.find(std::string("JFIF\0", 5));
        ASSERT_NE(at, std::string::npos);
        EXPECT_EQ(bytes[at + 7], 1) << "dots per inch";
        EXPECT_EQ((bytes[at + 8] << 8) | bytes[at + 9], 300);
        EXPECT_EQ((bytes[at + 10] << 8) | bytes[at + 11], 300);
    }

    ExportRequest p = request("png");
    p.dpi = 300;
    ExportResult png = Exporter::instance().run(p, plan);
    ASSERT_EQ(png.outcome, ExportResult::Outcome::Ok) << png.error;
    {
        const std::vector<uint8_t> bytes = readAll(png.written_path);
        const std::string all(bytes.begin(), bytes.end());
        const size_t at = all.find("pHYs");
        ASSERT_NE(at, std::string::npos);
        const uint32_t per_metre = (uint32_t(bytes[at + 4]) << 24) | (uint32_t(bytes[at + 5]) << 16) |
                                   (uint32_t(bytes[at + 6]) << 8) | uint32_t(bytes[at + 7]);
        EXPECT_EQ(per_metre, 11811u) << "300 dpi";
        EXPECT_EQ(bytes[at + 12], 1);
        EXPECT_FALSE(cv::imread(png.written_path, cv::IMREAD_COLOR).empty()) << "still a valid PNG";
    }

    ExportRequest t = request("tiff");
    t.dpi = 300;
    ExportResult tiff = Exporter::instance().run(t, plan);
    ASSERT_EQ(tiff.outcome, ExportResult::Outcome::Ok) << tiff.error;
    {
        TIFF *tif = TIFFOpen(tiff.written_path.c_str(), "r");
        ASSERT_NE(tif, nullptr);
        float xres = 0;
        uint16_t unit = 0;
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
        EXPECT_EQ(TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &unit), 1);
        EXPECT_FLOAT_EQ(xres, 300.0f);
        EXPECT_EQ(unit, RESUNIT_INCH);
        TIFFClose(tif);
    }

    ExportRequest bad = request();
    bad.dpi = -1;
    EXPECT_EQ(Exporter::instance().run(bad, plan).outcome, ExportResult::Outcome::Invalid);
    bad.dpi = 100000;
    EXPECT_EQ(Exporter::instance().run(bad, plan).outcome, ExportResult::Outcome::Invalid);
}

// EXPORT-1: the source file itself, copied; and a photograph with no edits
// exported under its own name.
TEST_F(ExportTest, TheSourceIsCopiedUntouchedAndAnUneditedPhotoKeepsItsName)
{
    const fs::path out = base_ / "out";
    ExportRequest r = request("png"); // format and the rest do not apply
    r.original = true;
    r.max_side = 100;
    RenderPlan plan = monochromePlan();
    ExportResult a = Exporter::instance().run(r, plan);
    ASSERT_EQ(a.outcome, ExportResult::Outcome::Ok) << a.error;
    EXPECT_EQ(fs::path(a.written_path).filename(), "IMG_0001.JPG");
    EXPECT_EQ(readAll(a.written_path), sourceJpeg(6)) << "byte for byte, edits not applied";
    EXPECT_EQ(fs::last_write_time(a.written_path), fs::last_write_time(source_));
    ExportResult b = Exporter::instance().run(r, plan);
    ASSERT_EQ(b.outcome, ExportResult::Outcome::Ok) << b.error;
    EXPECT_EQ(fs::path(b.written_path).filename(), "IMG_0001 (2).JPG");
    // The source is still where it was, unchanged: a copy, never a move.
    EXPECT_EQ(readAll(source_), sourceJpeg(6));
    EXPECT_EQ(listing(base_ / "lib"), std::set<std::string>({"IMG_0001.JPG"}));
    ASSERT_EQ(events_.size(), 2u);
    EXPECT_TRUE(events_[1].ok);

    // A source that is gone is NotFound, as for a render.
    ExportRequest gone = r;
    gone.file_path = (base_ / "lib" / "missing.JPG").string();
    EXPECT_EQ(Exporter::instance().run(gone, plan).outcome, ExportResult::Outcome::NotFound);

    // A folder of its own: on a file system that ignores case, the copies
    // above already hold this name.
    fs::create_directories(base_ / "plain");
    ExportRequest plain = request();
    plain.folder = (base_ / "plain").string();
    plain.plain_name = true;
    ExportResult c = Exporter::instance().run(plain, RenderPlan());
    ASSERT_EQ(c.outcome, ExportResult::Outcome::Ok) << c.error;
    EXPECT_EQ(fs::path(c.written_path).filename(), "IMG_0001.jpg");
    ExportResult d = Exporter::instance().run(plain, RenderPlan());
    ASSERT_EQ(d.outcome, ExportResult::Outcome::Ok) << d.error;
    EXPECT_EQ(fs::path(d.written_path).filename(), "IMG_0001 (2).jpg");
}

// EXPORT-1: overwrite replaces a file of the same name, and only a file
// that may be replaced.
TEST_F(ExportTest, OverwriteReplacesTheSameNameAndNeverTheSourceOrAKeptFile)
{
    const fs::path out = base_ / "over";
    fs::create_directories(out);
    ExportRequest r = request();
    r.folder = out.string();
    r.plain_name = true;

    // Off (the default): a second export gets " (2)".
    ASSERT_EQ(Exporter::instance().run(r, RenderPlan()).outcome, ExportResult::Outcome::Ok);
    ExportResult second = Exporter::instance().run(r, RenderPlan());
    EXPECT_EQ(fs::path(second.written_path).filename(), "IMG_0001 (2).jpg");
    EXPECT_FALSE(second.replaced);

    // On: the same name is replaced, nothing new appears and no
    // temporary is left behind.
    r.overwrite = true;
    const std::vector<uint8_t> colour = readAll(out / "IMG_0001.jpg");
    ExportResult over = Exporter::instance().run(r, monochromePlan());
    ASSERT_EQ(over.outcome, ExportResult::Outcome::Ok) << over.error;
    EXPECT_TRUE(over.replaced);
    EXPECT_EQ(fs::path(over.written_path).filename(), "IMG_0001.jpg");
    EXPECT_NE(readAll(out / "IMG_0001.jpg"), colour) << "the new render is in place";
    EXPECT_EQ(listing(out), std::set<std::string>({"IMG_0001.jpg", "IMG_0001 (2).jpg"}));

    // On, and no file of that name yet: an ordinary new file.
    fs::create_directories(base_ / "fresh");
    ExportRequest fresh = r;
    fresh.folder = (base_ / "fresh").string();
    ExportResult first = Exporter::instance().run(fresh, RenderPlan());
    ASSERT_EQ(first.outcome, ExportResult::Outcome::Ok) << first.error;
    EXPECT_FALSE(first.replaced);
    EXPECT_EQ(listing(base_ / "fresh"), std::set<std::string>({"IMG_0001.jpg"}));

    // A kept path (the service: a photograph of the catalogue) is not
    // replaced; the export takes a fresh name.
    ExportRequest kept = r;
    std::vector<std::string> asked;
    kept.keep = [&](const std::string &path) {
        asked.push_back(path);
        return true;
    };
    const std::vector<uint8_t> before = readAll(out / "IMG_0001.jpg");
    ExportResult k = Exporter::instance().run(kept, RenderPlan());
    ASSERT_EQ(k.outcome, ExportResult::Outcome::Ok) << k.error;
    EXPECT_FALSE(k.replaced);
    EXPECT_EQ(fs::path(k.written_path).filename(), "IMG_0001 (3).jpg");
    EXPECT_EQ(readAll(out / "IMG_0001.jpg"), before);
    ASSERT_FALSE(asked.empty());
    EXPECT_EQ(fs::path(asked.front()).filename(), "IMG_0001.jpg");

    // The source is never replaced by its own export: the source file,
    // exported into its own folder with overwrite on, is a second file.
    ExportRequest self = request();
    self.folder = (base_ / "lib").string();
    self.original = true;
    self.overwrite = true;
    ExportResult s = Exporter::instance().run(self, RenderPlan());
    ASSERT_EQ(s.outcome, ExportResult::Outcome::Ok) << s.error;
    EXPECT_FALSE(s.replaced);
    EXPECT_EQ(fs::path(s.written_path).filename(), "IMG_0001 (2).JPG");
    EXPECT_EQ(readAll(source_), sourceJpeg(6));
    // A rendered export of the same name in the source's folder: on a
    // volume that ignores case IMG_0001.jpg IS the source, and it stays.
    ExportRequest render = request();
    render.folder = (base_ / "lib").string();
    render.plain_name = true;
    render.overwrite = true;
    ExportResult v = Exporter::instance().run(render, monochromePlan());
    ASSERT_EQ(v.outcome, ExportResult::Outcome::Ok) << v.error;
    EXPECT_EQ(readAll(source_), sourceJpeg(6)) << "the source is untouched";

    // A folder of that name is not a file to replace.
    fs::create_directories(base_ / "dir" / "IMG_0001.jpg");
    ExportRequest dir = r;
    dir.folder = (base_ / "dir").string();
    ExportResult d = Exporter::instance().run(dir, RenderPlan());
    ASSERT_EQ(d.outcome, ExportResult::Outcome::Ok) << d.error;
    EXPECT_FALSE(d.replaced);
    EXPECT_EQ(fs::path(d.written_path).filename(), "IMG_0001 (2).jpg");
    EXPECT_TRUE(fs::is_directory(base_ / "dir" / "IMG_0001.jpg"));
}

TEST_F(ExportTest, ExifTravelsUprightWithoutThumbnailAndWithSoftwareVurio)
{
    ExportResult r = Exporter::instance().run(request(), RenderPlan::identity());
    ASSERT_EQ(r.outcome, ExportResult::Outcome::Ok) << r.error;
    EXPECT_TRUE(r.exif_copied);
    // Orientation 6 on a 640x480 source: the decode is upright, 480x640.
    EXPECT_EQ(r.width, 480);
    EXPECT_EQ(r.height, 640);
    cv::Mat exported = cv::imread(r.written_path, cv::IMREAD_COLOR);
    EXPECT_EQ(exported.cols, 480);
    EXPECT_EQ(exported.rows, 640);

    Parsed exif(readAll(r.written_path));
    EXPECT_EQ(exif.text(EXIF_TAG_MAKE), "Vurio Test Cameras");
    EXPECT_EQ(exif.text(EXIF_TAG_MODEL), "VT-1");
    EXPECT_EQ(exif.text(EXIF_TAG_SOFTWARE), "Vurio");
    EXPECT_FALSE(exif.has(EXIF_TAG_ORIENTATION));
    EXPECT_EQ(exif.ed->size, 0u) << "thumbnail must be dropped";
    EXPECT_EQ(exif.ed->ifd[EXIF_IFD_1]->count, 0u);
    EXPECT_EQ(exif.text(EXIF_TAG_EXPOSURE_TIME), "1/250 sec.");
    EXPECT_EQ(exif.text(EXIF_TAG_ISO_SPEED_RATINGS), "400");
    EXPECT_EQ(exif.text(EXIF_TAG_PIXEL_X_DIMENSION), "480");
    EXPECT_EQ(exif.text(EXIF_TAG_PIXEL_Y_DIMENSION), "640");
    EXPECT_TRUE(exif.has(static_cast<ExifTag>(EXIF_TAG_GPS_ALTITUDE)));
}

TEST_F(ExportTest, PngCarriesAnExifChunkAndTiffIsSixteenBitWithExifIfd)
{
    ExportResult png = Exporter::instance().run(request("png"), RenderPlan::identity());
    ASSERT_EQ(png.outcome, ExportResult::Outcome::Ok) << png.error;
    EXPECT_EQ(fs::path(png.written_path).extension(), ".png");
    std::vector<uint8_t> bytes = readAll(png.written_path);
    cv::Mat decoded = cv::imdecode(bytes, cv::IMREAD_COLOR);
    EXPECT_EQ(decoded.cols, 480);
    // The eXIf chunk parses back with libexif (header re-attached).
    std::string chunk_type(bytes.begin() + 8 + 12 + 13 + 4, bytes.begin() + 8 + 12 + 13 + 8);
    EXPECT_EQ(chunk_type, "eXIf");
    {
        uint32_t n = (uint32_t(bytes[33]) << 24) | (uint32_t(bytes[34]) << 16) | (uint32_t(bytes[35]) << 8) | bytes[36];
        std::vector<uint8_t> exif = {'E', 'x', 'i', 'f', 0, 0};
        exif.insert(exif.end(), bytes.begin() + 41, bytes.begin() + 41 + n);
        Parsed parsed(exif);
        EXPECT_EQ(parsed.text(EXIF_TAG_MAKE), "Vurio Test Cameras");
        EXPECT_EQ(parsed.text(EXIF_TAG_SOFTWARE), "Vurio");
        EXPECT_FALSE(parsed.has(EXIF_TAG_ORIENTATION));
    }

    ExportResult tiff = Exporter::instance().run(request("tiff"), RenderPlan::identity());
    ASSERT_EQ(tiff.outcome, ExportResult::Outcome::Ok) << tiff.error;
    EXPECT_EQ(fs::path(tiff.written_path).extension(), ".tif");
    cv::Mat t = cv::imread(tiff.written_path, cv::IMREAD_UNCHANGED);
    ASSERT_FALSE(t.empty());
    EXPECT_EQ(t.depth(), CV_16U);
    EXPECT_EQ(t.channels(), 3);
    EXPECT_EQ(t.cols, 480);
    EXPECT_EQ(t.rows, 640);
    TIFF *tif = TIFFOpen(tiff.written_path.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    char *software = nullptr;
    char *make = nullptr;
    uint16_t orientation = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SOFTWARE, &software), 1);
    EXPECT_STREQ(software, "Vurio");
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_MAKE, &make), 1);
    EXPECT_STREQ(make, "Vurio Test Cameras");
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orientation);
    EXPECT_EQ(orientation, ORIENTATION_TOPLEFT);
    uint64_t exif_offset = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_EXIFIFD, &exif_offset), 1);
    ASSERT_EQ(TIFFReadEXIFDirectory(tif, exif_offset), 1);
    float exposure = 0; // libtiff stores EXIF rationals as float
    ASSERT_EQ(TIFFGetField(tif, EXIFTAG_EXPOSURETIME, &exposure), 1);
    EXPECT_NEAR(exposure, 1.0f / 250.0f, 1e-6f);
    uint16_t iso_count = 0;
    uint16_t *iso = nullptr;
    ASSERT_EQ(TIFFGetField(tif, EXIFTAG_ISOSPEEDRATINGS, &iso_count, &iso), 1);
    ASSERT_EQ(iso_count, 1);
    EXPECT_EQ(iso[0], 400);
    TIFFClose(tif);
}

TEST_F(ExportTest, LongSideLimitRecipeNameAndRefusals)
{
    ExportRequest r = request();
    r.max_side = 300;
    r.name_suffix = "Moody Film";
    r.quality = 80;
    ExportResult ok = Exporter::instance().run(r, RenderPlan::identity());
    ASSERT_EQ(ok.outcome, ExportResult::Outcome::Ok) << ok.error;
    EXPECT_EQ(fs::path(ok.written_path).filename(), "IMG_0001-Moody Film.jpg");
    EXPECT_EQ(std::max(ok.width, ok.height), 300);

    r = request("bmp");
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Invalid);
    r = request();
    r.quality = 101;
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Invalid);
    r = request();
    r.folder = (base_ / "missing").string();
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Invalid);
    r = request();
    r.file_path = (base_ / "lib" / "gone.jpg").string();
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::NotFound);
    if (::geteuid() != 0)
    {
        fs::create_directories(base_ / "locked");
        ::chmod((base_ / "locked").c_str(), 0500);
        r = request();
        r.folder = (base_ / "locked").string();
        EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Denied);
        ::chmod((base_ / "locked").c_str(), 0700);
    }
    // Every attempt, failed or not, told the notifier.
    EXPECT_GE(events_.size(), 5u);
    EXPECT_FALSE(events_.back().ok);
    EXPECT_FALSE(events_.back().error.empty());
    // Nothing from the failed attempts landed anywhere.
    EXPECT_EQ(listing(base_ / "out"), std::set<std::string>({"IMG_0001-Moody Film.jpg"}));
}

TEST_F(ExportTest, SourcesWithoutExifExportWithOnlyASoftwareNote)
{
    // A bare JPEG (no APP1) still exports; the warning says why nothing was copied.
    cv::Mat img(100, 120, CV_8UC3, cv::Scalar(1, 2, 3));
    std::vector<uchar> jpg;
    cv::imencode(".jpg", img, jpg);
    const std::string bare = (base_ / "lib" / "bare.jpg").string();
    writeAll(bare, std::vector<uint8_t>(jpg.begin(), jpg.end()));
    ExportRequest r = request();
    r.file_path = bare;
    ExportResult res = Exporter::instance().run(r, RenderPlan::identity());
    ASSERT_EQ(res.outcome, ExportResult::Outcome::Ok) << res.error;
    EXPECT_FALSE(res.exif_copied);
    EXPECT_FALSE(res.warning.empty());
    EXPECT_EQ(fs::path(res.written_path).filename(), "bare-edit.jpg");

    // A Fujifilm RAF: fixed header, embedded JPEG at the offset bytes 84..91 name.
    {
        std::vector<uint8_t> jpeg = sourceJpeg(8);
        std::vector<uint8_t> raf(160, 0);
        std::memcpy(raf.data(), "FUJIFILMCCD-RAW 0201FF129502", 28);
        const uint32_t offset = 160, length = static_cast<uint32_t>(jpeg.size());
        for (int i = 0; i < 4; ++i)
        {
            raf[84 + i] = static_cast<uint8_t>(offset >> (24 - 8 * i));
            raf[88 + i] = static_cast<uint8_t>(length >> (24 - 8 * i));
        }
        raf.insert(raf.end(), jpeg.begin(), jpeg.end());
        std::string raf_note;
        std::vector<uint8_t> from_raf = ExifTransplant::fromBytes(raf, 30, 40, 0, &raf_note);
        ASSERT_FALSE(from_raf.empty()) << raf_note;
        Parsed parsed_raf(from_raf);
        EXPECT_EQ(parsed_raf.text(EXIF_TAG_MODEL), "VT-1");
        EXPECT_FALSE(parsed_raf.has(EXIF_TAG_ORIENTATION));
        EXPECT_EQ(parsed_raf.text(EXIF_TAG_PIXEL_X_DIMENSION), "30");
    }

    // TIFF-structured sources are read through the Exif-header trick.
    std::vector<uint8_t> tiff_exif = cameraExif(1);
    std::vector<uint8_t> as_tiff(tiff_exif.begin() + 6, tiff_exif.end());
    std::string note;
    std::vector<uint8_t> blob = ExifTransplant::fromBytes(as_tiff, 10, 20, 0, &note);
    ASSERT_FALSE(blob.empty()) << note;
    Parsed parsed(blob);
    EXPECT_EQ(parsed.text(EXIF_TAG_MAKE), "Vurio Test Cameras");
    EXPECT_FALSE(parsed.has(EXIF_TAG_ORIENTATION));
    EXPECT_FALSE(ExifTransplant::hasOrientation(blob));
    EXPECT_TRUE(ExifTransplant::hasOrientation(cameraExif(3)));
}

TEST_F(ExportTest, AnExportInsideARegisteredLocationIsJustANewFileForTheScan)
{
    // The library folder itself is the destination.
    ExportRequest r = request();
    r.folder = (base_ / "lib").string();
    ExportResult res = Exporter::instance().run(r, monochromePlan());
    ASSERT_EQ(res.outcome, ExportResult::Outcome::Ok) << res.error;

    std::set<std::string> seen;
    MediaDedup::Files::scan(base_ / "lib", [&](const MediaDedup::Files::FileRecord &rec) {
        if (!rec.hasError())
            seen.insert(fs::path(rec.fullPath).filename().string());
    });
    // The scan sees the original and the export — and nothing else: no
    // sidecar, no marker, no temp file.
    EXPECT_EQ(seen, std::set<std::string>({"IMG_0001.JPG", "IMG_0001-edit.jpg"}));
    EXPECT_EQ(listing(base_ / "lib"), seen);
}

// CHAIN-7h: the AI finishing steps. Refusals need no model; the runs are
// gated on the optional files being installed (ensure_models.sh).
TEST_F(ExportTest, AiFinishingRefusesBadRequestsAndRunsWhenTheModelsArePresent)
{
    ExportRequest r = request();
    r.denoise = 1.5;
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Invalid);
    r = request();
    r.upscale = 3;
    EXPECT_EQ(Exporter::instance().run(r, RenderPlan::identity()).outcome, ExportResult::Outcome::Invalid);

    ExportModels::Models models;
    models.denoise_model = "models/nafnet-sidd-w32.onnx";
    models.upscale_model = "models/realesrgan-x2.onnx";
    ExportModels::configure(models);
    if (!ExportModels::denoiseAvailable() || !ExportModels::upscaleAvailable())
    {
        // Without the files the request is refused with the path in the message.
        r = request();
        r.denoise = 0.5;
        ExportResult missing = Exporter::instance().run(r, RenderPlan::identity());
        if (!ExportModels::denoiseAvailable())
        {
            EXPECT_EQ(missing.outcome, ExportResult::Outcome::Invalid);
            EXPECT_NE(missing.error.find("nafnet"), std::string::npos);
        }
        GTEST_SKIP() << "export models not installed";
    }

    // A noisy flat source: denoise at full strength cuts the noise, the
    // half-strength run lands in between; ×2 doubles the dimensions.
    cv::Mat noisy(240, 320, CV_8UC3, cv::Scalar(120, 110, 100));
    cv::Mat noise(noisy.size(), CV_8SC3);
    cv::RNG rng(7);
    rng.fill(noise, cv::RNG::NORMAL, 0, 12);
    cv::add(noisy, noise, noisy, cv::noArray(), CV_8UC3);
    std::vector<uint8_t> bytes;
    cv::imencode(".png", noisy, bytes);
    const std::string noisy_path = (base_ / "lib" / "noisy.png").string();
    writeAll(noisy_path, bytes);
    auto stddev = [](const std::string &path) {
        cv::Mat img = cv::imread(path);
        cv::Scalar mean, sd;
        cv::meanStdDev(img, mean, sd);
        return sd[1];
    };
    const double before = stddev(noisy_path);
    ASSERT_GT(before, 6.0);

    r = request("png");
    r.file_path = noisy_path;
    r.denoise = 1.0;
    ExportResult full = Exporter::instance().run(r, RenderPlan::identity());
    ASSERT_EQ(full.outcome, ExportResult::Outcome::Ok) << full.error;
    const double after_full = stddev(full.written_path);
    EXPECT_LT(after_full, before * 0.5) << "the noise is mostly gone";
    r.denoise = 0.5;
    ExportResult half = Exporter::instance().run(r, RenderPlan::identity());
    ASSERT_EQ(half.outcome, ExportResult::Outcome::Ok) << half.error;
    const double after_half = stddev(half.written_path);
    EXPECT_GT(after_half, after_full);
    EXPECT_LT(after_half, before);

    r = request();
    r.upscale = 2;
    r.max_side = 200;
    ExportResult up = Exporter::instance().run(r, RenderPlan::identity());
    ASSERT_EQ(up.outcome, ExportResult::Outcome::Ok) << up.error;
    EXPECT_EQ(std::max(up.width, up.height), 400) << "limit first, then ×2";
    cv::Mat written = cv::imread(up.written_path);
    EXPECT_EQ(written.cols, up.width);
    ExportModels::unload();
}

// PIPE-OPT-1, step 1: an export says where its time went.
TEST_F(ExportTest, AnExportIsThePreviewAtTheSameSize)
{
    // PIPE-COMPILE-1 §12: one compiled chain for both, so an export and
    // the preview of the same edit at the same size are the same picture,
    // to within one level of 255 (rounding).
    const int w = 400, h = 300;
    cv::Mat picture(h, w, CV_8UC3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            picture.at<cv::Vec3b>(y, x) = cv::Vec3b(static_cast<uchar>(255 * x / (w - 1)), static_cast<uchar>(255 * y / (h - 1)),
                                                    static_cast<uchar>(255 - 255 * x / (w - 1)));
    const std::string source = (base_ / "lib" / "ramp.png").string();
    ASSERT_TRUE(cv::imwrite(source, picture));

    const char *json = R"({"format":"vurio-adjustments","version":2,"chain":[
        {"id":"a","tool":"exposure","version":1,"params":{"ev":0.6}},
        {"id":"b","tool":"bright_contrast","version":1,"params":{"contrast":0.25,"brightness":-0.05}},
        {"id":"c","tool":"saturation","version":1,"params":{"amount":0.3}},
        {"id":"d","tool":"gamma","version":1,"params":{"gamma":1.2}},
        {"id":"e","tool":"vignette","version":1,"params":{"amount":0.5}}]})";
    AdjustmentDocument doc;
    std::string error;
    ASSERT_TRUE(AdjustmentDocument::parse(json, doc, error)) << error;
    RenderPlan plan;
    ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;

    ExportRequest r = request("png");
    r.file_path = source;
    ExportResult out = Exporter::instance().run(r, plan);
    ASSERT_EQ(out.outcome, ExportResult::Outcome::Ok) << out.error;
    const cv::Mat exported = cv::imread(out.written_path, cv::IMREAD_COLOR);
    ASSERT_EQ(exported.size(), picture.size());

    PreviewSession session(source, picture, Size{double(w), double(h)}, 64ull * 1024 * 1024);
    PreviewResult preview;
    ASSERT_TRUE(session.render(plan, w, 90, preview, error, RenderPlan::RenderOptions(), true)) << error;
    ASSERT_EQ(preview.bgrx8.size(), picture.size());
    cv::Mat shown;
    cv::cvtColor(preview.bgrx8, shown, cv::COLOR_BGRA2BGR);
    EXPECT_GT(cv::norm(shown, picture, cv::NORM_INF), 20) << "the chain did nothing: not much of a comparison";
    EXPECT_LE(cv::norm(shown, exported, cv::NORM_INF), 1);
}

TEST_F(ExportTest, AChainWithLanesExportsAtNativeSizeAndUnderALimit)
{
    // Found in the trial: three lanes (two of colour steps, one of a
    // spatial step) between two steps, exported.
    const int w = 3000, h = 2000;
    cv::Mat picture(h, w, CV_8UC3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            picture.at<cv::Vec3b>(y, x) = cv::Vec3b(static_cast<uchar>(255 * x / (w - 1)), static_cast<uchar>(255 * y / (h - 1)), 128);
    const std::string source = (base_ / "lib" / "lanes.png").string();
    ASSERT_TRUE(cv::imwrite(source, picture));
    const char *json = R"({"format":"vurio-adjustments","version":2,"chain":[
        {"id":"s0","tool":"exposure","version":1,"params":{"ev":0.2}},
        {"id":"split1","tool":"split","version":1,"params":{},"lanes":[
          {"id":"sky","name":"sky","mask":{"components":[{"source":"linear","params":{"x0":0.5,"y0":0.1,"x1":0.5,"y1":0.5}}],"feather":0.05},
           "steps":[{"id":"l1a","tool":"exposure","version":1,"params":{"ev":-0.8}},{"id":"l1b","tool":"saturation","version":1,"params":{"amount":0.3}}],
           "merge":{"blend":"normal","strength":1.0}},
          {"id":"centre","name":"centre","mask":{"components":[{"source":"radial","params":{"cx":0.5,"cy":0.5,"rx":0.3,"ry":0.3}}],"feather":0.05},
           "steps":[{"id":"l2a","tool":"bright_contrast","version":1,"params":{"brightness":0.03,"contrast":0.25}}],
           "merge":{"blend":"normal","strength":1.0}},
          {"id":"ground","name":"ground","mask":{"components":[{"source":"linear","params":{"x0":0.5,"y0":0.9,"x1":0.5,"y1":0.5}}],"feather":0.05},
           "steps":[{"id":"l3a","tool":"clarity","version":1,"params":{"amount":0.4}}],
           "merge":{"blend":"normal","strength":1.0}}]},
        {"id":"s9","tool":"vignette","version":1,"params":{"amount":-0.3}}]})";
    AdjustmentDocument doc;
    std::string error;
    ASSERT_TRUE(AdjustmentDocument::parse(json, doc, error)) << error;
    RenderPlan plan;
    ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
    for (int limit : {0, 1280})
    {
        ExportRequest r = request("png");
        r.file_path = source;
        r.max_side = limit;
        ExportResult out = Exporter::instance().run(r, plan);
        ASSERT_EQ(out.outcome, ExportResult::Outcome::Ok) << "limit " << limit << ": " << out.error;
        EXPECT_EQ(out.width, limit ? limit : w);
    }
}

TEST_F(ExportTest, AnExportIsTimedStageByStage)
{
    RenderPlan plan = monochromePlan();
    ExportRequest r = request();
    r.max_side = 64;
    ExportResult out = Exporter::instance().run(r, plan);
    ASSERT_EQ(out.outcome, ExportResult::Outcome::Ok) << out.error;
    std::vector<std::string> names;
    for (const auto &s : out.timings.stages)
        if (s.depth == 0)
            names.push_back(s.name);
    auto at = [&](const std::string &name) { return std::find(names.begin(), names.end(), name) - names.begin(); };
    const auto none = static_cast<std::ptrdiff_t>(names.size());
    for (const char *stage : {"decode", "monochrome", "fit", "metadata", "encode", "write"})
        EXPECT_LT(at(stage), none) << "no stage " << stage;
    // In the order they happen.
    EXPECT_LT(at("decode"), at("monochrome"));
    EXPECT_LT(at("monochrome"), at("fit"));
    EXPECT_LT(at("fit"), at("encode"));
    EXPECT_LT(at("encode"), at("write"));
    EXPECT_GT(out.timings.total(), 0.0);
}

// CATCHUP-6: every export carries an sRGB profile.
namespace
{
    uint32_t be32At(const std::vector<uint8_t> &d, size_t at)
    {
        return (uint32_t(d[at]) << 24) | (uint32_t(d[at + 1]) << 16) | (uint32_t(d[at + 2]) << 8) | d[at + 3];
    }
    double fixedAt(const std::vector<uint8_t> &d, size_t at) { return static_cast<int32_t>(be32At(d, at)) / 65536.0; }

    // signature → (offset, size) of an ICC profile's tags; empty when the
    // bytes are not a profile that holds together.
    std::map<std::string, std::pair<size_t, size_t>> iccTags(const std::vector<uint8_t> &p)
    {
        std::map<std::string, std::pair<size_t, size_t>> tags;
        if (p.size() < 132 || be32At(p, 0) != p.size() || std::string(p.begin() + 36, p.begin() + 40) != "acsp")
            return tags;
        const uint32_t n = be32At(p, 128);
        for (uint32_t i = 0; i < n; ++i)
        {
            const size_t at = 132 + 12 * size_t(i);
            if (at + 12 > p.size())
                return {};
            const size_t offset = be32At(p, at + 4), size = be32At(p, at + 8);
            if (offset % 4 || offset + size > p.size())
                return {};
            tags[std::string(p.begin() + at, p.begin() + at + 4)] = {offset, size};
        }
        return tags;
    }
}

TEST_F(ExportTest, TheProfileIsSrgbAndHoldsTogether)
{
    namespace ColourProfile = MediaDedup::Adjustments::ColourProfile;
    const std::vector<uint8_t> &p = ColourProfile::srgb();
    EXPECT_LT(p.size(), 4000u);
    EXPECT_EQ(be32At(p, 8), 0x02100000u) << "version 2.1";
    EXPECT_EQ(std::string(p.begin() + 12, p.begin() + 24), "mntrRGB XYZ ");
    const auto tags = iccTags(p);
    for (const char *needed : {"desc", "cprt", "wtpt", "rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC", "chad"})
        ASSERT_TRUE(tags.count(needed)) << needed;
    // It names itself.
    {
        const auto [at, size] = tags.at("desc");
        EXPECT_EQ(std::string(p.begin() + at, p.begin() + at + 4), "desc");
        const uint32_t n = be32At(p, at + 8);
        EXPECT_EQ(std::string(p.begin() + at + 12, p.begin() + at + 12 + n - 1), ColourProfile::kSrgbName);
        EXPECT_EQ(size, 12 + n + 78) << "ASCII, then the empty Unicode and script parts";
    }
    // The three primaries add up to the connection space's white, and the
    // red one is sRGB's red (x 0.64, y 0.33) seen under D50.
    double sum[3] = {0, 0, 0};
    for (const char *c : {"rXYZ", "gXYZ", "bXYZ"})
        for (int k = 0; k < 3; ++k)
            sum[k] += fixedAt(p, tags.at(c).first + 8 + 4 * k);
    EXPECT_NEAR(sum[0], 0.9642, 2e-4);
    EXPECT_NEAR(sum[1], 1.0, 2e-4);
    EXPECT_NEAR(sum[2], 0.8249, 2e-4);
    EXPECT_NEAR(fixedAt(p, tags.at("rXYZ").first + 8), 0.4360, 2e-4);
    EXPECT_NEAR(fixedAt(p, tags.at("gXYZ").first + 12), 0.7169, 2e-4);
    EXPECT_NEAR(fixedAt(p, tags.at("wtpt").first + 8), 0.9642, 2e-4);
    // One curve for the three channels: the sRGB transfer function.
    EXPECT_EQ(tags.at("rTRC"), tags.at("gTRC"));
    EXPECT_EQ(tags.at("rTRC"), tags.at("bTRC"));
    {
        const size_t at = tags.at("rTRC").first;
        EXPECT_EQ(std::string(p.begin() + at, p.begin() + at + 4), "curv");
        const uint32_t n = be32At(p, at + 8);
        ASSERT_EQ(n, 1024u);
        auto point = [&](uint32_t i) { return ((p[at + 12 + 2 * i] << 8) | p[at + 13 + 2 * i]) / 65535.0; };
        EXPECT_EQ(point(0), 0.0);
        EXPECT_EQ(point(1023), 1.0);
        for (uint32_t i : {10u, 41u, 200u, 512u, 900u})
        {
            const double v = i / 1023.0;
            const double linear = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
            EXPECT_NEAR(point(i), linear, 1.0 / 65535.0) << i;
        }
    }
    // The same bytes every time.
    EXPECT_EQ(&ColourProfile::srgb(), &p);
}

TEST_F(ExportTest, EveryFormatCarriesTheProfile)
{
    namespace ColourProfile = MediaDedup::Adjustments::ColourProfile;
    const std::vector<uint8_t> &profile = ColourProfile::srgb();

    // JPEG: an APP2 segment after JFIF and EXIF; the picture still decodes
    // and the EXIF is still where a reader looks for it.
    ExportRequest with_dpi = request("jpeg");
    with_dpi.dpi = 300;
    ExportResult jpeg = Exporter::instance().run(with_dpi, RenderPlan::identity());
    ASSERT_EQ(jpeg.outcome, ExportResult::Outcome::Ok) << jpeg.error;
    {
        const std::vector<uint8_t> bytes = readAll(jpeg.written_path);
        EXPECT_EQ(ColourProfile::fromJpeg(bytes), profile);
        EXPECT_FALSE(cv::imdecode(bytes, cv::IMREAD_COLOR).empty());
        EXPECT_EQ(bytes[2], 0xFF);
        EXPECT_EQ(bytes[3], 0xE1) << "EXIF first, as before";
        Parsed parsed(bytes);
        EXPECT_EQ(parsed.text(EXIF_TAG_SOFTWARE), "Vurio");
    }

    // PNG: an iCCP chunk before the pixels.
    ExportResult png = Exporter::instance().run(request("png"), RenderPlan::identity());
    ASSERT_EQ(png.outcome, ExportResult::Outcome::Ok) << png.error;
    {
        const std::vector<uint8_t> bytes = readAll(png.written_path);
        EXPECT_EQ(ColourProfile::fromPng(bytes), profile);
        const cv::Mat decoded = cv::imdecode(bytes, cv::IMREAD_COLOR);
        ASSERT_FALSE(decoded.empty()) << "libpng checks the chunk's CRC and inflates the profile";
        EXPECT_EQ(decoded.cols, 480);
    }

    // TIFF: the ICC tag.
    ExportResult tiff = Exporter::instance().run(request("tiff"), RenderPlan::identity());
    ASSERT_EQ(tiff.outcome, ExportResult::Outcome::Ok) << tiff.error;
    {
        TIFF *tif = TIFFOpen(tiff.written_path.c_str(), "r");
        ASSERT_NE(tif, nullptr);
        uint32_t n = 0;
        void *data = nullptr;
        ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ICCPROFILE, &n, &data), 1);
        const auto *d = static_cast<const uint8_t *>(data);
        EXPECT_EQ(std::vector<uint8_t>(d, d + n), profile);
        TIFFClose(tif);
    }

    // HEIC, WebP, AVIF, where this ImageMagick writes them: the profile's
    // bytes are in the file.
    const auto formats = Exporter::formats();
    for (const std::string format : {"heic", "webp", "avif"})
    {
        if (std::find(formats.begin(), formats.end(), format) == formats.end())
            continue;
        SCOPED_TRACE(format);
        ExportResult result = Exporter::instance().run(request(format), RenderPlan::identity());
        ASSERT_EQ(result.outcome, ExportResult::Outcome::Ok) << result.error;
        const std::vector<uint8_t> bytes = readAll(result.written_path);
        EXPECT_NE(std::search(bytes.begin(), bytes.end(), profile.begin(), profile.end()), bytes.end());
    }

    // What is not a JPEG or a PNG comes back as it was; a file without a
    // profile has none.
    const std::vector<uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_EQ(ColourProfile::intoJpeg(junk, profile), junk);
    EXPECT_EQ(ColourProfile::intoPng(junk, profile), junk);
    EXPECT_TRUE(ColourProfile::fromJpeg(sourceJpeg(6)).empty());
    std::vector<uint8_t> bare;
    cv::imencode(".png", cv::Mat(8, 8, CV_8UC3, cv::Scalar(10, 20, 30)), bare);
    EXPECT_TRUE(ColourProfile::fromPng(bare).empty());
    EXPECT_EQ(ColourProfile::fromPng(ColourProfile::intoPng(bare, profile)), profile);
}
