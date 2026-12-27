// CHAIN-6 (docs/todo_tool_chain.md §8): export — see the header.
#include "adjustments/export_renderer.hpp"
#include <memory>
#include <cmath>
#include <chrono>
#include "adjustments/export_models.hpp"
#include "adjustments/chain_engine.hpp"

#include <Magick++.h>
#include <Poco/Logger.h>
#include <libexif/exif-data.h>
#include <libexif/exif-mem.h>
#include <libexif/exif-utils.h>
#include <tiffio.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <unistd.h>

namespace fs = std::filesystem;

namespace MediaDedup::Adjustments
{
    namespace
    {
        Poco::Logger &log() { return Poco::Logger::get("Exporter"); }

        const unsigned char kExifHeader[6] = {'E', 'x', 'i', 'f', 0, 0};
        const unsigned char kPngSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

        bool isJpeg(const std::vector<uint8_t> &d) { return d.size() > 4 && d[0] == 0xFF && d[1] == 0xD8; }
        bool isPng(const std::vector<uint8_t> &d) { return d.size() > 33 && std::memcmp(d.data(), kPngSignature, 8) == 0; }
        bool isTiff(const std::vector<uint8_t> &d)
        {
            return d.size() > 8 && ((d[0] == 'I' && d[1] == 'I' && d[2] == 0x2A && d[3] == 0) ||
                                    (d[0] == 'M' && d[1] == 'M' && d[2] == 0 && d[3] == 0x2A));
        }

        // Fujifilm RAF: a fixed header whose bytes 84..91 give the offset and
        // length of the embedded JPEG, which carries the camera's full EXIF.
        bool isRaf(const std::vector<uint8_t> &d) { return d.size() > 92 && std::memcmp(d.data(), "FUJIFILMCCD-RAW", 15) == 0; }

        uint32_t be32(const uint8_t *p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
        void putBe32(std::vector<uint8_t> &out, uint32_t v)
        {
            out.push_back(uint8_t(v >> 24));
            out.push_back(uint8_t(v >> 16));
            out.push_back(uint8_t(v >> 8));
            out.push_back(uint8_t(v));
        }

        // PNG chunk CRC (ISO 3309), the table built once.
        uint32_t crc32(const uint8_t *data, size_t n, uint32_t crc = 0)
        {
            static const auto table = [] {
                std::array<uint32_t, 256> t{};
                for (uint32_t i = 0; i < 256; ++i)
                {
                    uint32_t c = i;
                    for (int k = 0; k < 8; ++k)
                        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                    t[i] = c;
                }
                return t;
            }();
            crc ^= 0xFFFFFFFFu;
            for (size_t i = 0; i < n; ++i)
                crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
            return crc ^ 0xFFFFFFFFu;
        }

        // The PNG's eXIf chunk payload (a TIFF blob), or empty.
        std::vector<uint8_t> pngExifChunk(const std::vector<uint8_t> &png)
        {
            size_t pos = 8;
            while (pos + 12 <= png.size())
            {
                uint32_t len = be32(&png[pos]);
                if (pos + 12 + size_t(len) > png.size())
                    break;
                if (std::memcmp(&png[pos + 4], "eXIf", 4) == 0)
                    return std::vector<uint8_t>(png.begin() + pos + 8, png.begin() + pos + 8 + len);
                if (std::memcmp(&png[pos + 4], "IEND", 4) == 0)
                    break;
                pos += 12 + len;
            }
            return {};
        }

        struct ExifHolder
        {
            ExifData *ed = nullptr;
            ExifHolder()
            {
                ed = exif_data_new();
                // No "fixing": the specification's mandatory tags are not
                // invented and nothing we remove (Orientation) is put back.
                exif_data_unset_option(ed, EXIF_DATA_OPTION_FOLLOW_SPECIFICATION);
            }
            ~ExifHolder()
            {
                if (ed)
                    exif_data_unref(ed);
            }
            ExifHolder(const ExifHolder &) = delete;
            ExifHolder &operator=(const ExifHolder &) = delete;
        };

        bool hasAnyEntry(const ExifData *ed)
        {
            for (int i = 0; i < EXIF_IFD_COUNT; ++i)
                if (ed->ifd[i]->count)
                    return true;
            return false;
        }

        void removeTag(ExifContent *c, ExifTag tag)
        {
            while (ExifEntry *e = exif_content_get_entry(c, tag))
                exif_content_remove_entry(c, e);
        }

        void clearContent(ExifContent *c)
        {
            std::vector<ExifEntry *> entries(c->entries, c->entries + c->count);
            for (ExifEntry *e : entries)
                exif_content_remove_entry(c, e);
        }

        void setAscii(ExifContent *c, ExifTag tag, const std::string &text)
        {
            removeTag(c, tag);
            ExifMem *mem = exif_mem_new_default();
            ExifEntry *e = exif_entry_new_mem(mem);
            e->tag = tag;
            e->format = EXIF_FORMAT_ASCII;
            e->components = text.size() + 1;
            e->size = static_cast<unsigned int>(e->components);
            e->data = static_cast<unsigned char *>(exif_mem_alloc(mem, e->size));
            std::memcpy(e->data, text.c_str(), e->size);
            exif_content_add_entry(c, e);
            exif_entry_unref(e);
            exif_mem_unref(mem);
        }

        void setLong(ExifContent *c, ExifTag tag, uint32_t value, ExifByteOrder order)
        {
            removeTag(c, tag);
            ExifMem *mem = exif_mem_new_default();
            ExifEntry *e = exif_entry_new_mem(mem);
            e->tag = tag;
            e->format = EXIF_FORMAT_LONG;
            e->components = 1;
            e->size = 4;
            e->data = static_cast<unsigned char *>(exif_mem_alloc(mem, 4));
            exif_set_long(e->data, order, value);
            exif_content_add_entry(c, e);
            exif_entry_unref(e);
            exif_mem_unref(mem);
        }

        // Tags of IFD0 that describe the source container's pixel layout or
        // its orientation. The export's own container carries its own.
        const ExifTag kLayoutTags[] = {
            static_cast<ExifTag>(0x00fe), static_cast<ExifTag>(0x00ff), EXIF_TAG_IMAGE_WIDTH, EXIF_TAG_IMAGE_LENGTH,
            EXIF_TAG_BITS_PER_SAMPLE, EXIF_TAG_COMPRESSION, EXIF_TAG_PHOTOMETRIC_INTERPRETATION,
            static_cast<ExifTag>(0x0107), EXIF_TAG_FILL_ORDER, EXIF_TAG_DOCUMENT_NAME, EXIF_TAG_STRIP_OFFSETS,
            EXIF_TAG_ORIENTATION, EXIF_TAG_SAMPLES_PER_PIXEL, EXIF_TAG_ROWS_PER_STRIP, EXIF_TAG_STRIP_BYTE_COUNTS,
            static_cast<ExifTag>(0x0118), static_cast<ExifTag>(0x0119), EXIF_TAG_PLANAR_CONFIGURATION,
            static_cast<ExifTag>(0x0122), static_cast<ExifTag>(0x0123), static_cast<ExifTag>(0x0124),
            static_cast<ExifTag>(0x0125), static_cast<ExifTag>(0x013d), static_cast<ExifTag>(0x0140),
            static_cast<ExifTag>(0x0142), static_cast<ExifTag>(0x0143), static_cast<ExifTag>(0x0144), static_cast<ExifTag>(0x0145),
            EXIF_TAG_SUB_IFDS, EXIF_TAG_JPEG_INTERCHANGE_FORMAT, EXIF_TAG_JPEG_INTERCHANGE_FORMAT_LENGTH,
            EXIF_TAG_YCBCR_SUB_SAMPLING, EXIF_TAG_YCBCR_POSITIONING, EXIF_TAG_REFERENCE_BLACK_WHITE,
            EXIF_TAG_SOFTWARE};

        void prepare(ExifData *ed, int width, int height)
        {
            ExifByteOrder order = exif_data_get_byte_order(ed);
            ExifContent *ifd0 = ed->ifd[EXIF_IFD_0];
            for (ExifTag t : kLayoutTags)
                removeTag(ifd0, t);
            removeTag(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_ORIENTATION);
            // The thumbnail and the IFD that describes it.
            clearContent(ed->ifd[EXIF_IFD_1]);
            if (ed->data)
            {
                ExifMem *mem = exif_mem_new_default();
                exif_mem_free(mem, ed->data);
                exif_mem_unref(mem);
                ed->data = nullptr;
                ed->size = 0;
            }
            setAscii(ifd0, EXIF_TAG_SOFTWARE, "Vurio");
            if (width > 0 && height > 0)
            {
                setLong(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_X_DIMENSION, static_cast<uint32_t>(width), order);
                setLong(ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_PIXEL_Y_DIMENSION, static_cast<uint32_t>(height), order);
            }
        }

        std::vector<uint8_t> serialise(ExifData *ed)
        {
            unsigned char *buf = nullptr;
            unsigned int len = 0;
            exif_data_save_data(ed, &buf, &len);
            std::vector<uint8_t> out;
            if (buf && len)
                out.assign(buf, buf + len);
            if (buf)
                free(buf); // libexif's default allocator
            return out;
        }

        // ---- libexif entry → libtiff custom-directory field --------------

        double entryNumber(const ExifEntry *e, size_t i, ExifByteOrder order)
        {
            switch (e->format)
            {
            case EXIF_FORMAT_BYTE:
            case EXIF_FORMAT_UNDEFINED:
                return i < e->size ? e->data[i] : 0.0;
            case EXIF_FORMAT_SBYTE:
                return i < e->size ? static_cast<signed char>(e->data[i]) : 0.0;
            case EXIF_FORMAT_SHORT:
                return exif_get_short(e->data + 2 * i, order);
            case EXIF_FORMAT_SSHORT:
                return exif_get_sshort(e->data + 2 * i, order);
            case EXIF_FORMAT_LONG:
                return exif_get_long(e->data + 4 * i, order);
            case EXIF_FORMAT_SLONG:
                return exif_get_slong(e->data + 4 * i, order);
            case EXIF_FORMAT_RATIONAL:
            {
                ExifRational r = exif_get_rational(e->data + 8 * i, order);
                return r.denominator ? static_cast<double>(r.numerator) / r.denominator : 0.0;
            }
            case EXIF_FORMAT_SRATIONAL:
            {
                ExifSRational r = exif_get_srational(e->data + 8 * i, order);
                return r.denominator ? static_cast<double>(r.numerator) / r.denominator : 0.0;
            }
            case EXIF_FORMAT_FLOAT:
            {
                float f;
                std::memcpy(&f, e->data + 4 * i, 4);
                return f;
            }
            case EXIF_FORMAT_DOUBLE:
            {
                double d;
                std::memcpy(&d, e->data + 8 * i, 8);
                return d;
            }
            default:
                return 0.0;
            }
        }

        template <typename T>
        bool setArrayField(TIFF *tif, uint32_t tag, const TIFFField *field, int passcount, int write_count,
                           const std::vector<T> &values)
        {
            if (values.empty())
                return false;
            if (passcount)
            {
                if (TIFFFieldSetGetCountSize(field) == 2)
                    return TIFFSetField(tif, tag, static_cast<uint16_t>(values.size()), values.data()) == 1;
                return TIFFSetField(tif, tag, static_cast<uint32_t>(values.size()), values.data()) == 1;
            }
            if (write_count == 1)
                return false; // scalar: handled by the caller
            if (write_count > 1 && static_cast<size_t>(write_count) == values.size())
                return TIFFSetField(tif, tag, values.data()) == 1;
            return false;
        }

        // Copy one entry into libtiff's current (custom) directory, by the
        // type libtiff expects for the tag — not the type the camera wrote.
        bool copyEntryToTiff(TIFF *tif, const ExifEntry *e, ExifByteOrder order)
        {
            const TIFFField *field = TIFFFieldWithTag(tif, e->tag);
            if (!field || e->size == 0 || e->components == 0)
                return false;
            const TIFFDataType dt = TIFFFieldDataType(field);
            const int passcount = TIFFFieldPassCount(field);
            const int write_count = TIFFFieldWriteCount(field);
            const int storage = TIFFFieldSetGetSize(field);
            const size_t n = e->components;

            if (dt == TIFF_ASCII)
            {
                if (e->format != EXIF_FORMAT_ASCII)
                    return false;
                std::string s(reinterpret_cast<const char *>(e->data), e->size);
                while (!s.empty() && s.back() == '\0')
                    s.pop_back();
                return TIFFSetField(tif, e->tag, s.c_str()) == 1;
            }
            if (dt == TIFF_UNDEFINED || dt == TIFF_BYTE || dt == TIFF_SBYTE)
            {
                if (passcount)
                {
                    if (TIFFFieldSetGetCountSize(field) == 2)
                        return TIFFSetField(tif, e->tag, static_cast<uint16_t>(e->size), e->data) == 1;
                    return TIFFSetField(tif, e->tag, static_cast<uint32_t>(e->size), e->data) == 1;
                }
                if (write_count > 1 && static_cast<unsigned>(write_count) == e->size)
                    return TIFFSetField(tif, e->tag, e->data) == 1;
                if (write_count == 1 && e->size == 1)
                    return TIFFSetField(tif, e->tag, static_cast<int>(e->data[0])) == 1;
                return false;
            }

            const bool scalar = !passcount && write_count == 1;
            switch (dt)
            {
            case TIFF_SHORT:
            {
                if (scalar)
                    return TIFFSetField(tif, e->tag, static_cast<uint16_t>(entryNumber(e, 0, order))) == 1;
                std::vector<uint16_t> v(n);
                for (size_t i = 0; i < n; ++i)
                    v[i] = static_cast<uint16_t>(entryNumber(e, i, order));
                return setArrayField(tif, e->tag, field, passcount, write_count, v);
            }
            case TIFF_SSHORT:
            {
                if (scalar)
                    return TIFFSetField(tif, e->tag, static_cast<int16_t>(entryNumber(e, 0, order))) == 1;
                std::vector<int16_t> v(n);
                for (size_t i = 0; i < n; ++i)
                    v[i] = static_cast<int16_t>(entryNumber(e, i, order));
                return setArrayField(tif, e->tag, field, passcount, write_count, v);
            }
            case TIFF_LONG:
            case TIFF_IFD:
            {
                if (scalar)
                    return TIFFSetField(tif, e->tag, static_cast<uint32_t>(entryNumber(e, 0, order))) == 1;
                std::vector<uint32_t> v(n);
                for (size_t i = 0; i < n; ++i)
                    v[i] = static_cast<uint32_t>(entryNumber(e, i, order));
                return setArrayField(tif, e->tag, field, passcount, write_count, v);
            }
            case TIFF_SLONG:
            {
                if (scalar)
                    return TIFFSetField(tif, e->tag, static_cast<int32_t>(entryNumber(e, 0, order))) == 1;
                std::vector<int32_t> v(n);
                for (size_t i = 0; i < n; ++i)
                    v[i] = static_cast<int32_t>(entryNumber(e, i, order));
                return setArrayField(tif, e->tag, field, passcount, write_count, v);
            }
            case TIFF_RATIONAL:
            case TIFF_SRATIONAL:
            case TIFF_FLOAT:
            case TIFF_DOUBLE:
            {
                if (scalar)
                    return TIFFSetField(tif, e->tag, entryNumber(e, 0, order)) == 1; // double in varargs either way
                if (storage == 8 || dt == TIFF_DOUBLE)
                {
                    std::vector<double> v(n);
                    for (size_t i = 0; i < n; ++i)
                        v[i] = entryNumber(e, i, order);
                    return setArrayField(tif, e->tag, field, passcount, write_count, v);
                }
                std::vector<float> v(n);
                for (size_t i = 0; i < n; ++i)
                    v[i] = static_cast<float>(entryNumber(e, i, order));
                return setArrayField(tif, e->tag, field, passcount, write_count, v);
            }
            default:
                return false;
            }
        }

        // Write a sub-IFD (EXIF or GPS) from `content` and link it from IFD0.
        void writeSubIfd(TIFF *tif, ExifContent *content, ExifByteOrder order, bool gps, uint64_t &offset_out)
        {
            offset_out = 0;
            if (!content || content->count == 0)
                return;
            // Both return 0 on success (TIFFCreateCustomDirectory convention).
            if ((gps ? TIFFCreateGPSDirectory(tif) : TIFFCreateEXIFDirectory(tif)) != 0)
                return;
            int copied = 0;
            for (unsigned i = 0; i < content->count; ++i)
                if (copyEntryToTiff(tif, content->entries[i], order))
                    ++copied;
            uint64_t offset = 0;
            if (copied > 0 && TIFFWriteCustomDirectory(tif, &offset) == 1)
                offset_out = offset;
        }

        void quietTiffErrors(const char *, const char *, va_list) {}

        // EXPORT-1: HEIC, WebP and AVIF go through ImageMagick.
        void initMagick()
        {
            static std::once_flag once;
            std::call_once(once, [] { Magick::InitializeMagick(nullptr); });
        }

        const char *magickName(const std::string &format)
        {
            if (format == "heic")
                return "HEIC";
            if (format == "webp")
                return "WEBP";
            if (format == "avif")
                return "AVIF";
            return nullptr;
        }

        bool magickWrites(const std::string &format)
        {
            const char *name = magickName(format);
            if (!name)
                return false;
            initMagick();
            try
            {
                return Magick::CoderInfo(name).isWritable();
            }
            catch (...)
            {
                return false;
            }
        }

        bool magickEncode(const cv::Mat &bgr8, const std::string &format, int quality, int dpi,
                          const std::vector<uint8_t> &exif, std::vector<uint8_t> &bytes, std::string &error)
        {
            initMagick();
            try
            {
                cv::Mat packed = bgr8.isContinuous() ? bgr8 : bgr8.clone();
                Magick::Image image(static_cast<size_t>(packed.cols), static_cast<size_t>(packed.rows), "BGR",
                                    Magick::CharPixel, packed.data);
                image.magick(magickName(format));
                image.quality(static_cast<size_t>(quality));
                if (dpi > 0)
                {
                    image.resolutionUnits(Magick::PixelsPerInchResolution);
                    image.density(Magick::Point(dpi, dpi));
                }
                if (exif.size() > 6)
                    image.exifProfile(Magick::Blob(exif.data(), exif.size()));
                // CATCHUP-6: the picture is sRGB and says so.
                const std::vector<uint8_t> &icc = ColourProfile::srgb();
                image.iccColorProfile(Magick::Blob(icc.data(), icc.size()));
                Magick::Blob blob;
                image.write(&blob);
                const auto *data = static_cast<const uint8_t *>(blob.data());
                bytes.assign(data, data + blob.length());
                return !bytes.empty();
            }
            catch (const std::exception &e)
            {
                error = std::string("encoding the export failed: ") + e.what();
                return false;
            }
        }

        void setEntry(ExifData *ed, ExifTag tag, int dpi)
        {
            ExifContent *ifd0 = ed->ifd[EXIF_IFD_0];
            ExifEntry *e = exif_content_get_entry(ifd0, tag);
            if (e)
                exif_content_remove_entry(ifd0, e);
            e = exif_entry_new();
            exif_content_add_entry(ifd0, e); // the entry must belong to a content before it is initialised
            exif_entry_initialize(e, tag);
            const ExifByteOrder order = exif_data_get_byte_order(ed);
            if (tag == EXIF_TAG_RESOLUTION_UNIT)
                exif_set_short(e->data, order, 2); // inches
            else
                exif_set_rational(e->data, order, ExifRational{static_cast<ExifLong>(dpi), 1});
            exif_entry_unref(e);
        }
    }

    // ---- ColourProfile --------------------------------------------------

    namespace ColourProfile
    {
        namespace
        {
            void putBe16(std::vector<uint8_t> &out, uint16_t v)
            {
                out.push_back(uint8_t(v >> 8));
                out.push_back(uint8_t(v));
            }
            void putTag(std::vector<uint8_t> &out, const char *four) { out.insert(out.end(), four, four + 4); }
            // ICC s15Fixed16Number.
            void putFixed(std::vector<uint8_t> &out, double v)
            {
                putBe32(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(v * 65536.0))));
            }
            void pad4(std::vector<uint8_t> &out)
            {
                while (out.size() % 4)
                    out.push_back(0);
            }
            std::vector<uint8_t> xyz(double x, double y, double z)
            {
                std::vector<uint8_t> t;
                putTag(t, "XYZ ");
                putBe32(t, 0);
                putFixed(t, x);
                putFixed(t, y);
                putFixed(t, z);
                return t;
            }

            std::vector<uint8_t> buildSrgb()
            {
                // Tag data, each element 4-byte aligned.
                std::vector<std::pair<std::string, std::vector<uint8_t>>> data;
                {
                    // textDescriptionType: ASCII, then empty Unicode and
                    // script-code parts.
                    std::vector<uint8_t> t;
                    const std::string name = kSrgbName;
                    putTag(t, "desc");
                    putBe32(t, 0);
                    putBe32(t, static_cast<uint32_t>(name.size() + 1));
                    t.insert(t.end(), name.begin(), name.end());
                    t.push_back(0);
                    putBe32(t, 0); // Unicode language code
                    putBe32(t, 0); // Unicode count
                    putBe16(t, 0); // script code
                    t.push_back(0); // script count
                    t.insert(t.end(), 67, 0);
                    data.emplace_back("desc", std::move(t));
                }
                {
                    std::vector<uint8_t> t;
                    const std::string text = "No copyright, use freely";
                    putTag(t, "text");
                    putBe32(t, 0);
                    t.insert(t.end(), text.begin(), text.end());
                    t.push_back(0);
                    data.emplace_back("cprt", std::move(t));
                }
                // The connection space's white (D50), and the primaries
                // adapted to it: the columns of the linear-sRGB → XYZ(D50)
                // matrix.
                data.emplace_back("wtpt", xyz(0.9642, 1.0, 0.8249));
                data.emplace_back("rXYZ", xyz(0.4360413, 0.2224845, 0.0139202));
                data.emplace_back("gXYZ", xyz(0.3851129, 0.7169051, 0.0970672));
                data.emplace_back("bXYZ", xyz(0.1430458, 0.0606104, 0.7139126));
                {
                    // Encoded value → linear light, 1024 points.
                    std::vector<uint8_t> t;
                    constexpr int kPoints = 1024;
                    putTag(t, "curv");
                    putBe32(t, 0);
                    putBe32(t, kPoints);
                    for (int i = 0; i < kPoints; ++i)
                    {
                        const double v = static_cast<double>(i) / (kPoints - 1);
                        const double linear = v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
                        putBe16(t, static_cast<uint16_t>(std::lround(linear * 65535.0)));
                    }
                    data.emplace_back("TRC ", std::move(t));
                }
                {
                    // Bradford, D65 → D50.
                    std::vector<uint8_t> t;
                    putTag(t, "sf32");
                    putBe32(t, 0);
                    // Rows of the matrix; from the Bradford cone responses and the
                    // whites x 0.3127 y 0.3290 (D65) and XYZ 0.9642 1 0.8249 (D50).
                    for (double v : {1.0478860, 0.0229188, -0.0502161, 0.0295818, 0.9904835, -0.0170787, -0.0092519, 0.0150726, 0.7516781})
                        putFixed(t, v);
                    data.emplace_back("chad", std::move(t));
                }

                // The tag table: the three curve tags share one element.
                const std::vector<std::pair<std::string, std::string>> tags = {
                    {"desc", "desc"}, {"cprt", "cprt"}, {"wtpt", "wtpt"}, {"rXYZ", "rXYZ"}, {"gXYZ", "gXYZ"},
                    {"bXYZ", "bXYZ"}, {"rTRC", "TRC "}, {"gTRC", "TRC "}, {"bTRC", "TRC "}, {"chad", "chad"}};
                const size_t table = 128 + 4 + 12 * tags.size();
                std::vector<uint8_t> body;
                std::map<std::string, std::pair<uint32_t, uint32_t>> where; // element → offset, size
                for (const auto &[key, bytes] : data)
                {
                    where[key] = {static_cast<uint32_t>(table + body.size()), static_cast<uint32_t>(bytes.size())};
                    body.insert(body.end(), bytes.begin(), bytes.end());
                    pad4(body);
                }

                std::vector<uint8_t> p;
                putBe32(p, static_cast<uint32_t>(table + body.size())); // profile size
                putBe32(p, 0);                                          // preferred CMM: none
                putBe32(p, 0x02100000);                                 // version 2.1
                putTag(p, "mntr");
                putTag(p, "RGB ");
                putTag(p, "XYZ ");
                for (uint16_t v : {2026, 1, 1, 0, 0, 0}) // a fixed date: the bytes never change
                    putBe16(p, v);
                putTag(p, "acsp");
                putBe32(p, 0);  // platform
                putBe32(p, 0);  // flags
                putBe32(p, 0);  // device manufacturer
                putBe32(p, 0);  // device model
                putBe32(p, 0);  // attributes
                putBe32(p, 0);
                putBe32(p, 0);  // rendering intent: perceptual
                putFixed(p, 0.9642); // the connection space's illuminant, D50
                putFixed(p, 1.0);
                putFixed(p, 0.8249);
                putBe32(p, 0);  // creator
                p.resize(128, 0);
                putBe32(p, static_cast<uint32_t>(tags.size()));
                for (const auto &[signature, element] : tags)
                {
                    putTag(p, signature.c_str());
                    putBe32(p, where[element].first);
                    putBe32(p, where[element].second);
                }
                p.insert(p.end(), body.begin(), body.end());
                return p;
            }

            uint32_t adler32(const std::vector<uint8_t> &d)
            {
                uint32_t a = 1, b = 0;
                for (uint8_t v : d)
                {
                    a = (a + v) % 65521;
                    b = (b + a) % 65521;
                }
                return (b << 16) | a;
            }

            // A zlib stream of stored (uncompressed) blocks: valid for any
            // inflater, and a profile is too small for deflating to matter.
            std::vector<uint8_t> zlibStored(const std::vector<uint8_t> &d)
            {
                std::vector<uint8_t> z = {0x78, 0x01};
                size_t at = 0;
                do
                {
                    const size_t n = std::min<size_t>(65535, d.size() - at);
                    z.push_back(at + n >= d.size() ? 1 : 0); // last block or not; stored
                    z.push_back(uint8_t(n & 0xFF));
                    z.push_back(uint8_t(n >> 8));
                    z.push_back(uint8_t(~n & 0xFF));
                    z.push_back(uint8_t((~n >> 8) & 0xFF));
                    z.insert(z.end(), d.begin() + static_cast<std::ptrdiff_t>(at), d.begin() + static_cast<std::ptrdiff_t>(at + n));
                    at += n;
                } while (at < d.size());
                putBe32(z, adler32(d));
                return z;
            }

            constexpr char kIccMarker[] = "ICC_PROFILE"; // 12 bytes with its NUL
        }

        const std::vector<uint8_t> &srgb()
        {
            static const std::vector<uint8_t> profile = buildSrgb();
            return profile;
        }

        std::vector<uint8_t> intoJpeg(std::vector<uint8_t> jpeg, const std::vector<uint8_t> &profile)
        {
            // One segment holds 65533 bytes less the 14 of the marker.
            if (profile.empty() || !isJpeg(jpeg) || profile.size() > 65533 - 14)
                return jpeg;
            // Past SOI and the APP0 (JFIF) and APP1 (EXIF) segments.
            size_t at = 2;
            while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && (jpeg[at + 1] == 0xE0 || jpeg[at + 1] == 0xE1))
                at += 2 + ((size_t(jpeg[at + 2]) << 8) | jpeg[at + 3]);
            if (at > jpeg.size())
                return jpeg;
            std::vector<uint8_t> segment = {0xFF, 0xE2};
            putBe16(segment, static_cast<uint16_t>(2 + 14 + profile.size()));
            segment.insert(segment.end(), kIccMarker, kIccMarker + 12);
            segment.push_back(1); // chunk 1
            segment.push_back(1); // of 1
            segment.insert(segment.end(), profile.begin(), profile.end());
            jpeg.insert(jpeg.begin() + static_cast<std::ptrdiff_t>(at), segment.begin(), segment.end());
            return jpeg;
        }

        std::vector<uint8_t> intoPng(std::vector<uint8_t> png, const std::vector<uint8_t> &profile, const std::string &name)
        {
            if (profile.empty() || !isPng(png) || name.empty() || name.size() > 79)
                return png;
            const uint32_t ihdr_len = be32(&png[8]);
            const size_t insert_at = 8 + 12 + ihdr_len;
            if (insert_at > png.size())
                return png;
            std::vector<uint8_t> payload(name.begin(), name.end());
            payload.push_back(0); // the name's end
            payload.push_back(0); // compression method: deflate
            const std::vector<uint8_t> packed = zlibStored(profile);
            payload.insert(payload.end(), packed.begin(), packed.end());
            std::vector<uint8_t> chunk;
            putBe32(chunk, static_cast<uint32_t>(payload.size()));
            const size_t type_at = chunk.size();
            chunk.insert(chunk.end(), {'i', 'C', 'C', 'P'});
            chunk.insert(chunk.end(), payload.begin(), payload.end());
            putBe32(chunk, crc32(chunk.data() + type_at, 4 + payload.size()));
            png.insert(png.begin() + static_cast<std::ptrdiff_t>(insert_at), chunk.begin(), chunk.end());
            return png;
        }

        std::vector<uint8_t> fromJpeg(const std::vector<uint8_t> &jpeg)
        {
            if (!isJpeg(jpeg))
                return {};
            size_t at = 2;
            while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] != 0xDA)
            {
                const size_t len = (size_t(jpeg[at + 2]) << 8) | jpeg[at + 3];
                if (len < 2 || at + 2 + len > jpeg.size())
                    break;
                if (jpeg[at + 1] == 0xE2 && len >= 16 && std::memcmp(&jpeg[at + 4], kIccMarker, 12) == 0)
                    return std::vector<uint8_t>(jpeg.begin() + static_cast<std::ptrdiff_t>(at + 18),
                                                jpeg.begin() + static_cast<std::ptrdiff_t>(at + 2 + len));
                at += 2 + len;
            }
            return {};
        }

        std::vector<uint8_t> fromPng(const std::vector<uint8_t> &png)
        {
            if (!isPng(png))
                return {};
            size_t at = 8;
            while (at + 12 <= png.size())
            {
                const size_t len = be32(&png[at]);
                if (at + 12 + len > png.size())
                    break;
                if (std::memcmp(&png[at + 4], "iCCP", 4) == 0)
                {
                    const uint8_t *d = &png[at + 8];
                    size_t name_end = 0;
                    while (name_end < len && d[name_end] != 0)
                        ++name_end;
                    // name, NUL, method, zlib header (2), then stored blocks.
                    size_t p = name_end + 2 + 2;
                    std::vector<uint8_t> out;
                    while (p + 5 <= len)
                    {
                        const bool last = d[p] & 1;
                        if ((d[p] >> 1) & 3)
                            return {}; // deflated: not written here, not read here
                        const size_t n = d[p + 1] | (size_t(d[p + 2]) << 8);
                        if (p + 5 + n > len)
                            return {};
                        out.insert(out.end(), d + p + 5, d + p + 5 + n);
                        p += 5 + n;
                        if (last)
                            break;
                    }
                    return out;
                }
                if (std::memcmp(&png[at + 4], "IDAT", 4) == 0)
                    break;
                at += 12 + len;
            }
            return {};
        }
    }

    // ---- ExifTransplant -------------------------------------------------

    namespace ExifTransplant
    {
        std::vector<uint8_t> fromBytes(const std::vector<uint8_t> &file, int width, int height, size_t max_bytes,
                                       std::string *note)
        {
            auto say = [&](const char *why) {
                if (note)
                    *note = why;
            };
            ExifHolder holder;
            if (isJpeg(file))
            {
                exif_data_load_data(holder.ed, file.data(), static_cast<unsigned int>(file.size()));
            }
            else if (isPng(file))
            {
                std::vector<uint8_t> chunk = pngExifChunk(file);
                if (chunk.empty())
                {
                    say("the PNG carries no EXIF");
                    return {};
                }
                std::vector<uint8_t> with_header(kExifHeader, kExifHeader + 6);
                with_header.insert(with_header.end(), chunk.begin(), chunk.end());
                exif_data_load_data(holder.ed, with_header.data(), static_cast<unsigned int>(with_header.size()));
            }
            else if (isRaf(file))
            {
                const uint32_t offset = be32(&file[84]), length = be32(&file[88]);
                if (offset == 0 || length < 4 || size_t(offset) + length > file.size() || file[offset] != 0xFF || file[offset + 1] != 0xD8)
                {
                    say("the RAF carries no readable embedded JPEG");
                    return {};
                }
                exif_data_load_data(holder.ed, file.data() + offset, length);
            }
            else if (isTiff(file))
            {
                // libexif reads TIFF structure only behind the Exif header;
                // the file's own IFD0 chain is exactly that structure.
                std::vector<uint8_t> with_header(kExifHeader, kExifHeader + 6);
                with_header.insert(with_header.end(), file.begin(), file.end());
                exif_data_load_data(holder.ed, with_header.data(), static_cast<unsigned int>(with_header.size()));
            }
            else
            {
                say("EXIF is not copied from this file type");
                return {};
            }
            if (!hasAnyEntry(holder.ed))
            {
                say("the source carries no EXIF");
                return {};
            }
            prepare(holder.ed, width, height);
            std::vector<uint8_t> blob = serialise(holder.ed);
            if (max_bytes > 0 && blob.size() > max_bytes)
            {
                removeTag(holder.ed->ifd[EXIF_IFD_EXIF], EXIF_TAG_MAKER_NOTE);
                blob = serialise(holder.ed);
                if (blob.size() > max_bytes)
                {
                    say("the source's EXIF is too large for the output format");
                    return {};
                }
                say("the maker note did not fit and was left out");
            }
            if (blob.size() <= 6)
            {
                say("the source carries no EXIF");
                return {};
            }
            return blob;
        }

        std::vector<uint8_t> fromSource(const std::string &source_path, int width, int height, size_t max_bytes,
                                        std::string *note)
        {
            std::ifstream in(source_path, std::ios::binary);
            if (!in)
            {
                if (note)
                    *note = "the source could not be read for its EXIF";
                return {};
            }
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return fromBytes(bytes, width, height, max_bytes, note);
        }

        std::vector<uint8_t> intoJpeg(std::vector<uint8_t> jpeg, const std::vector<uint8_t> &exif)
        {
            if (exif.empty() || !isJpeg(jpeg) || exif.size() > kMaxJpegApp1)
                return jpeg;
            std::vector<uint8_t> segment;
            segment.reserve(exif.size() + 4);
            segment.push_back(0xFF);
            segment.push_back(0xE1);
            const uint16_t len = static_cast<uint16_t>(exif.size() + 2);
            segment.push_back(static_cast<uint8_t>(len >> 8));
            segment.push_back(static_cast<uint8_t>(len & 0xFF));
            segment.insert(segment.end(), exif.begin(), exif.end());
            jpeg.insert(jpeg.begin() + 2, segment.begin(), segment.end());
            return jpeg;
        }

        std::vector<uint8_t> intoPng(std::vector<uint8_t> png, const std::vector<uint8_t> &exif)
        {
            if (exif.size() <= 6 || !isPng(png))
                return png;
            // After IHDR: signature(8) + length(4) + type(4) + 13 + crc(4).
            const uint32_t ihdr_len = be32(&png[8]);
            const size_t insert_at = 8 + 12 + ihdr_len;
            if (insert_at > png.size())
                return png;
            std::vector<uint8_t> chunk;
            const uint32_t n = static_cast<uint32_t>(exif.size() - 6);
            putBe32(chunk, n);
            const size_t type_at = chunk.size();
            chunk.insert(chunk.end(), {'e', 'X', 'I', 'f'});
            chunk.insert(chunk.end(), exif.begin() + 6, exif.end());
            putBe32(chunk, crc32(chunk.data() + type_at, 4 + n));
            png.insert(png.begin() + insert_at, chunk.begin(), chunk.end());
            return png;
        }

        std::vector<uint8_t> withResolution(const std::vector<uint8_t> &exif, int dpi)
        {
            if (exif.size() <= 6 || dpi <= 0)
                return exif;
            ExifHolder holder;
            exif_data_load_data(holder.ed, exif.data(), static_cast<unsigned int>(exif.size()));
            setEntry(holder.ed, EXIF_TAG_X_RESOLUTION, dpi);
            setEntry(holder.ed, EXIF_TAG_Y_RESOLUTION, dpi);
            setEntry(holder.ed, EXIF_TAG_RESOLUTION_UNIT, dpi);
            std::vector<uint8_t> blob = serialise(holder.ed);
            return blob.size() > 6 ? blob : exif;
        }

        std::vector<uint8_t> jpegDensity(std::vector<uint8_t> jpeg, int dpi)
        {
            // SOI, then APP0 "JFIF\0": version(2) units(1) Xdensity(2) Ydensity(2).
            if (dpi <= 0 || dpi > 65535 || jpeg.size() < 18 || !isJpeg(jpeg) || jpeg[2] != 0xFF || jpeg[3] != 0xE0 ||
                std::memcmp(&jpeg[6], "JFIF\0", 5) != 0)
                return jpeg;
            jpeg[13] = 1; // dots per inch
            jpeg[14] = jpeg[16] = static_cast<uint8_t>(dpi >> 8);
            jpeg[15] = jpeg[17] = static_cast<uint8_t>(dpi & 0xFF);
            return jpeg;
        }

        std::vector<uint8_t> pngDensity(std::vector<uint8_t> png, int dpi)
        {
            if (dpi <= 0 || !isPng(png))
                return png;
            const uint32_t ihdr_len = be32(&png[8]);
            const size_t insert_at = 8 + 12 + ihdr_len;
            if (insert_at > png.size())
                return png;
            const uint32_t per_metre = static_cast<uint32_t>(std::lround(dpi / 0.0254));
            std::vector<uint8_t> chunk;
            putBe32(chunk, 9);
            const size_t type_at = chunk.size();
            chunk.insert(chunk.end(), {'p', 'H', 'Y', 's'});
            putBe32(chunk, per_metre);
            putBe32(chunk, per_metre);
            chunk.push_back(1); // the unit is the metre
            putBe32(chunk, crc32(chunk.data() + type_at, 4 + 9));
            png.insert(png.begin() + insert_at, chunk.begin(), chunk.end());
            return png;
        }

        bool hasOrientation(const std::vector<uint8_t> &exif)
        {
            if (exif.size() <= 6)
                return false;
            ExifHolder holder;
            exif_data_load_data(holder.ed, exif.data(), static_cast<unsigned int>(exif.size()));
            return exif_data_get_entry(holder.ed, EXIF_TAG_ORIENTATION) != nullptr;
        }

        bool writeTiff16(const std::string &path, const cv::Mat &bgr16, const std::vector<uint8_t> &exif,
                         std::string &error, int dpi)
        {
            if (bgr16.empty() || bgr16.type() != CV_16UC3)
            {
                error = "TIFF export needs a 16-bit 3-channel image";
                return false;
            }
            ExifHolder holder;
            if (exif.size() > 6)
                exif_data_load_data(holder.ed, exif.data(), static_cast<unsigned int>(exif.size()));
            const ExifByteOrder order = exif_data_get_byte_order(holder.ed);

            // An odd camera tag must not spray libtiff's default handler
            // over stderr; the export succeeds without that one tag.
            TIFFErrorHandler previous = TIFFSetErrorHandler(quietTiffErrors);
            struct Restore
            {
                TIFFErrorHandler h;
                ~Restore() { TIFFSetErrorHandler(h); }
            } restore{previous};

            TIFF *tif = TIFFOpen(path.c_str(), "w");
            if (!tif)
            {
                error = "could not open the TIFF for writing";
                return false;
            }
            const uint32_t w = static_cast<uint32_t>(bgr16.cols), h = static_cast<uint32_t>(bgr16.rows);
            TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, w);
            TIFFSetField(tif, TIFFTAG_IMAGELENGTH, h);
            TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(16));
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, static_cast<uint16_t>(3));
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, static_cast<uint16_t>(PHOTOMETRIC_RGB));
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, static_cast<uint16_t>(PLANARCONFIG_CONTIG));
            TIFFSetField(tif, TIFFTAG_ORIENTATION, static_cast<uint16_t>(ORIENTATION_TOPLEFT));
            TIFFSetField(tif, TIFFTAG_COMPRESSION, static_cast<uint16_t>(COMPRESSION_LZW));
            TIFFSetField(tif, TIFFTAG_PREDICTOR, static_cast<uint16_t>(PREDICTOR_HORIZONTAL));
            TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tif, 0));
            TIFFSetField(tif, TIFFTAG_SOFTWARE, "Vurio");
            {
                // CATCHUP-6: the picture is sRGB and says so.
                const std::vector<uint8_t> &icc = ColourProfile::srgb();
                TIFFSetField(tif, TIFFTAG_ICCPROFILE, static_cast<uint32_t>(icc.size()), icc.data());
            }
            if (dpi > 0)
            {
                TIFFSetField(tif, TIFFTAG_RESOLUTIONUNIT, static_cast<uint16_t>(RESUNIT_INCH));
                TIFFSetField(tif, TIFFTAG_XRESOLUTION, static_cast<double>(dpi));
                TIFFSetField(tif, TIFFTAG_YRESOLUTION, static_cast<double>(dpi));
            }
            // Descriptive IFD0 tags the TIFF carries natively.
            const std::pair<ExifTag, uint32_t> kIfd0Ascii[] = {
                {EXIF_TAG_MAKE, TIFFTAG_MAKE},     {EXIF_TAG_MODEL, TIFFTAG_MODEL},
                {EXIF_TAG_DATE_TIME, TIFFTAG_DATETIME}, {EXIF_TAG_ARTIST, TIFFTAG_ARTIST},
                {EXIF_TAG_COPYRIGHT, TIFFTAG_COPYRIGHT}, {EXIF_TAG_IMAGE_DESCRIPTION, TIFFTAG_IMAGEDESCRIPTION}};
            for (const auto &[exif_tag, tiff_tag] : kIfd0Ascii)
            {
                ExifEntry *e = exif_content_get_entry(holder.ed->ifd[EXIF_IFD_0], exif_tag);
                if (e && e->format == EXIF_FORMAT_ASCII && e->size > 0)
                {
                    std::string s(reinterpret_cast<const char *>(e->data), e->size);
                    while (!s.empty() && s.back() == '\0')
                        s.pop_back();
                    if (!s.empty())
                        TIFFSetField(tif, tiff_tag, s.c_str());
                }
            }

            // Pixels: BGR → RGB, one scanline at a time.
            std::vector<uint16_t> row(static_cast<size_t>(w) * 3);
            for (uint32_t y = 0; y < h; ++y)
            {
                const cv::Vec3w *src = bgr16.ptr<cv::Vec3w>(static_cast<int>(y));
                for (uint32_t x = 0; x < w; ++x)
                {
                    row[3 * x] = src[x][2];
                    row[3 * x + 1] = src[x][1];
                    row[3 * x + 2] = src[x][0];
                }
                if (TIFFWriteScanline(tif, row.data(), y, 0) < 0)
                {
                    TIFFClose(tif);
                    error = "writing TIFF scanlines failed";
                    return false;
                }
            }
            if (!TIFFWriteDirectory(tif))
            {
                TIFFClose(tif);
                error = "writing the TIFF directory failed";
                return false;
            }

            // EXIF and GPS sub-IFDs, then relink IFD0 to them.
            uint64_t exif_offset = 0, gps_offset = 0;
            writeSubIfd(tif, holder.ed->ifd[EXIF_IFD_EXIF], order, false, exif_offset);
            if (exif_offset || holder.ed->ifd[EXIF_IFD_GPS]->count)
            {
                if (holder.ed->ifd[EXIF_IFD_GPS]->count)
                    writeSubIfd(tif, holder.ed->ifd[EXIF_IFD_GPS], order, true, gps_offset);
            }
            if (exif_offset || gps_offset)
            {
                if (TIFFSetDirectory(tif, 0))
                {
                    if (exif_offset)
                        TIFFSetField(tif, TIFFTAG_EXIFIFD, exif_offset);
                    if (gps_offset)
                        TIFFSetField(tif, TIFFTAG_GPSIFD, gps_offset);
                    TIFFRewriteDirectory(tif);
                }
            }
            TIFFClose(tif);
            return true;
        }
    }

    // ---- Exporter -------------------------------------------------------

    Exporter &Exporter::instance()
    {
        static Exporter inst;
        return inst;
    }

    void Exporter::configure(Defaults defaults, BaseLoader loader, Notifier notifier)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (normalizeFormat(defaults.format).empty())
            defaults.format = "jpeg";
        else
            defaults.format = normalizeFormat(defaults.format);
        if (defaults.quality < 1 || defaults.quality > 100)
            defaults.quality = 92;
        defaults_ = defaults;
        loader_ = std::move(loader);
        notifier_ = std::move(notifier);
    }

    void Exporter::reset()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        defaults_ = Defaults{};
        loader_ = nullptr;
        notifier_ = nullptr;
    }

    Exporter::Defaults Exporter::defaults() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return defaults_;
    }

    std::string Exporter::normalizeFormat(const std::string &format)
    {
        std::string f = format;
        std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return std::tolower(c); });
        if (f == "jpeg" || f == "jpg")
            return "jpeg";
        if (f == "png")
            return "png";
        if (f == "tiff" || f == "tif")
            return "tiff";
        if (f == "heic" || f == "heif")
            return "heic";
        if (f == "webp")
            return "webp";
        if (f == "avif")
            return "avif";
        return "";
    }

    std::vector<std::string> Exporter::formats()
    {
        std::vector<std::string> out = {"jpeg", "png", "tiff"};
        for (const char *f : {"heic", "webp", "avif"})
            if (magickWrites(f))
                out.push_back(f);
        return out;
    }

    bool Exporter::takesQuality(const std::string &format)
    {
        const std::string f = normalizeFormat(format);
        return f == "jpeg" || f == "heic" || f == "webp" || f == "avif";
    }

    std::string Exporter::extensionFor(const std::string &format)
    {
        const std::string f = normalizeFormat(format);
        if (f == "png")
            return "png";
        if (f == "tiff")
            return "tif";
        if (f == "heic" || f == "webp" || f == "avif")
            return f;
        return "jpg";
    }

    std::string Exporter::sanitizeSuffix(const std::string &suffix)
    {
        std::string out;
        for (unsigned char c : suffix)
        {
            if (c == '/' || c == '\\' || c == ':' || c < 0x20 || c == 0x7f)
                out.push_back('-');
            else
                out.push_back(static_cast<char>(c));
        }
        // Trim spaces and dots at both ends (a trailing dot hides the extension on some systems).
        const auto notTrim = [](unsigned char c) { return c != ' ' && c != '.'; };
        out.erase(out.begin(), std::find_if(out.begin(), out.end(), notTrim));
        out.erase(std::find_if(out.rbegin(), out.rend(), notTrim).base(), out.end());
        if (out.size() > 80)
            out.resize(80);
        if (out.empty())
            return "edit";
        return out;
    }

    std::string Exporter::claimUniquePath(const std::string &folder, const std::string &stem, const std::string &suffix,
                                          const std::string &ext, std::string &error, bool &denied)
    {
        return claimUniqueName(folder, stem + "-" + suffix, ext, error, denied);
    }

    std::string Exporter::claimUniqueName(const std::string &folder, const std::string &base, const std::string &ext,
                                          std::string &error, bool &denied)
    {
        denied = false;
        for (int n = 1; n <= 9999; ++n)
        {
            std::string name = base;
            if (n > 1)
                name += " (" + std::to_string(n) + ")";
            if (!ext.empty())
                name += "." + ext;
            const fs::path candidate = fs::path(folder) / name;
            // O_EXCL is the guarantee: the name is ours only if nothing had it.
            int fd = ::open(candidate.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
            if (fd >= 0)
            {
                ::close(fd);
                return candidate.string();
            }
            if (errno == EEXIST)
                continue;
            denied = (errno == EACCES || errno == EPERM || errno == EROFS);
            error = std::string("could not create the export: ") + std::strerror(errno);
            return "";
        }
        error = "no free file name for the export";
        return "";
    }

    namespace
    {
        // EXPORT-1: where an export is written. `write` is the claimed
        // file the bytes go to; `final` is the name the export ends with.
        // They differ only when an existing file is being replaced.
        struct Claim
        {
            std::string write, final;
            bool replaces() const { return write != final; }
        };

        Claim claim(const ExportRequest &request, const std::string &base, const std::string &ext, std::string &error,
                    bool &denied)
        {
            if (request.overwrite)
            {
                const fs::path wanted = fs::path(request.folder) / (ext.empty() ? base : base + "." + ext);
                std::error_code ec;
                const auto status = fs::symlink_status(wanted, ec);
                if (!ec && fs::exists(status))
                {
                    // The name as the disk spells it: on a volume that
                    // ignores case IMG.jpg and IMG.JPG are one file.
                    const fs::path real = fs::canonical(wanted, ec);
                    const std::string spelled = ec ? wanted.string() : real.string();
                    std::error_code same_ec;
                    const bool replaceable = fs::is_regular_file(status) &&
                                             !fs::equivalent(wanted, request.file_path, same_ec) &&
                                             !(request.keep && (request.keep(spelled) || request.keep(wanted.string())));
                    if (replaceable)
                    {
                        const std::string temporary =
                            Exporter::claimUniqueName(request.folder, "." + base + ".exporting", ext, error, denied);
                        if (temporary.empty())
                            return {};
                        return {temporary, spelled};
                    }
                }
            }
            const std::string path = Exporter::claimUniqueName(request.folder, base, ext, error, denied);
            return {path, path};
        }

        // Put a finished export under its final name. False leaves the
        // old file as it was and removes ours.
        bool settle(const Claim &c, std::string &error)
        {
            if (!c.replaces())
                return true;
            std::error_code ec;
            fs::rename(c.write, c.final, ec);
            if (!ec)
                return true;
            error = "replacing the existing file failed: " + ec.message();
            fs::remove(c.write, ec);
            return false;
        }
    }

    ExportResult Exporter::run(const ExportRequest &request, const RenderPlan &plan)
    {
        ExportResult result;
        Defaults defaults;
        BaseLoader loader;
        Notifier notifier;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            defaults = defaults_;
            loader = loader_;
            notifier = notifier_;
        }
        auto finish = [&](ExportResult::Outcome outcome, const std::string &error) -> ExportResult & {
            result.outcome = outcome;
            result.error = error;
            if (notifier)
                notifier(request.file_path, outcome == ExportResult::Outcome::Ok, error);
            if (outcome != ExportResult::Outcome::Ok)
                log().warning("export of %s failed: %s", request.file_path, error);
            return result;
        };

        // ---- validate
        const std::string format = normalizeFormat(request.format.empty() ? defaults.format : request.format);
        if (format.empty())
            return finish(ExportResult::Outcome::Invalid, "unknown export format '" + request.format + "'");
        if (!request.original && magickName(format) && !magickWrites(format))
            return finish(ExportResult::Outcome::Invalid, "this build cannot write " + format + " files");
        if (request.dpi < 0 || request.dpi > kMaxDpi)
            return finish(ExportResult::Outcome::Invalid, "the resolution must be between 1 and " + std::to_string(kMaxDpi) + " dpi");
        int quality = request.quality == 0 ? defaults.quality : request.quality;
        if (quality < 1 || quality > 100)
            return finish(ExportResult::Outcome::Invalid, "quality must be between 1 and 100");
        if (request.max_side < 0)
            return finish(ExportResult::Outcome::Invalid, "the long-side limit cannot be negative");
        if (request.denoise < 0 || request.denoise > 1)
            return finish(ExportResult::Outcome::Invalid, "the denoise strength must be within [0, 1]");
        if (request.upscale != 1 && request.upscale != ExportModels::kUpscaleFactor)
            return finish(ExportResult::Outcome::Invalid, "upscale must be 1 (off) or 2");
        if (request.denoise > 0 && !ExportModels::denoiseAvailable())
            return finish(ExportResult::Outcome::Invalid, "the denoise model is not installed (" + ExportModels::denoiseStatus().model_path + ")");
        if (request.upscale > 1 && !ExportModels::upscaleAvailable())
            return finish(ExportResult::Outcome::Invalid, "the upscale model is not installed (" + ExportModels::upscaleStatus().model_path + ")");
        if (request.file_path.empty() || !fs::exists(request.file_path))
            return finish(ExportResult::Outcome::NotFound, "the source file does not exist");
        std::error_code ec;
        if (request.folder.empty() || !fs::is_directory(request.folder, ec))
            return finish(ExportResult::Outcome::Invalid, "the destination folder does not exist");
        if (::access(request.folder.c_str(), W_OK) != 0)
            return finish(ExportResult::Outcome::Denied, "the destination folder is not writable");
        // EXPORT-1: the source file itself, byte for byte, under its own name.
        if (request.original)
        {
            const fs::path source(request.file_path);
            std::string ext = source.extension().string();
            if (!ext.empty())
                ext.erase(0, 1);
            std::string error;
            bool denied = false;
            const Claim target = claim(request, source.stem().string(), ext, error, denied);
            if (target.write.empty())
                return finish(denied ? ExportResult::Outcome::Denied : ExportResult::Outcome::Internal, error);
            const std::string &path = target.write;
            fs::copy_file(source, path, fs::copy_options::overwrite_existing, ec); // over our own empty claim
            if (ec)
            {
                const std::string why = ec.message();
                fs::remove(path, ec);
                return finish(ExportResult::Outcome::Internal, "copying the source failed: " + why);
            }
            const auto modified = fs::last_write_time(source, ec);
            if (!ec)
                fs::last_write_time(path, modified, ec);
            if (!settle(target, error))
                return finish(ExportResult::Outcome::Internal, error);
            result.written_path = target.final;
            result.replaced = target.replaces();
            log().information("exported %s -> %s (the source file, copied%s)", request.file_path, target.final,
                              std::string(result.replaced ? ", replacing the file that was there" : ""));
            return finish(ExportResult::Outcome::Ok, "");
        }
        if (!loader)
            return finish(ExportResult::Outcome::Internal, "the exporter has no decoder configured");

        try
        {
            // ---- render at native resolution
            auto timings = std::make_shared<RenderTimings>();
            Frame frame;
            {
                StageTimer timer(timings.get(), "decode");
                cv::Mat base = loader(request.file_path);
                if (base.empty())
                    return finish(ExportResult::Outcome::Internal, "the source could not be decoded");
                frame = ChainEngine::fromBgr8(base);
            }
            RenderPlan::RenderOptions options;
            options.file_path = request.file_path;
            options.inline_masks = true; // an export waits for its masks
            options.timings = timings;
            // CHAIN-7h: the long-side limit first, then denoise, then
            // upscale: the models only see the pixels that stay ("limit to
            // 2048 and ×2" gives 4096), and noise is removed before it
            // could be enlarged. PIPE-COMPILE-1 §7: the render does the
            // fit, in one resampling with a chain's closing geometry.
            options.fit_max_side = request.max_side > 0 ? request.max_side : 0;
            plan.render(frame, 0, nullptr, options);
            // PIPE-COMPILE-1 §4: the finishing models and the encoders take
            // encoded values (a chain with no step leaves the frame linear).
            ChainEngine::ensure(frame, Frame::Domain::Encoded);
            std::string ai_error;
            if (request.denoise > 0)
            {
                StageTimer timer(timings.get(), "denoise");
                auto progress = [&](int done, int total) {
                    if (done == total || done % 20 == 0)
                        log().information("AI denoise of %s: tile %d/%d", request.file_path, done, total);
                };
                if (!ExportModels::denoise(frame.pixels, request.denoise, &ai_error, progress))
                    return finish(ExportResult::Outcome::Internal, "AI denoise failed: " + ai_error);
            }
            if (request.upscale > 1)
            {
                long long pixels = static_cast<long long>(frame.width()) * request.upscale * frame.height() * request.upscale;
                if (pixels > kMaxUpscaledPixels)
                    return finish(ExportResult::Outcome::Invalid,
                                  "the upscaled export would be " + std::to_string(pixels / 1000000) +
                                      " megapixels; limit the long side first (at most " +
                                      std::to_string(kMaxUpscaledPixels / 1000000) + " MP)");
                auto progress = [&](int done, int total) {
                    if (done == total || done % 20 == 0)
                        log().information("AI upscale of %s: tile %d/%d", request.file_path, done, total);
                };
                StageTimer timer(timings.get(), "upscale");
                if (!ExportModels::upscale(frame.pixels, &ai_error, progress))
                    return finish(ExportResult::Outcome::Internal, "AI upscale failed: " + ai_error);
            }
            result.width = frame.width();
            result.height = frame.height();

            // ---- metadata
            std::string note;
            const auto metadata_from = std::chrono::steady_clock::now();
            std::vector<uint8_t> exif = ExifTransplant::fromSource(request.file_path, result.width, result.height,
                                                                   format == "jpeg" ? ExifTransplant::kMaxJpegApp1 : 0,
                                                                   &note);
            timings->add("metadata",
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - metadata_from).count());
            result.exif_copied = !exif.empty();
            result.warning = note;
            exif = ExifTransplant::withResolution(exif, request.dpi);

            // ---- claim the name, then write
            const std::string stem = fs::path(request.file_path).stem().string();
            std::string error;
            bool denied = false;
            const Claim target = claim(
                request, request.plain_name ? stem : stem + "-" + sanitizeSuffix(request.name_suffix),
                extensionFor(format), error, denied);
            if (target.write.empty())
                return finish(denied ? ExportResult::Outcome::Denied : ExportResult::Outcome::Internal, error);
            const std::string &path = target.write;

            bool ok = false;
            // Encoding and writing are one stage for TIFF (the writer
            // does both) and two for the rest.
            const auto encode_from = std::chrono::steady_clock::now();
            auto since = [](std::chrono::steady_clock::time_point from) {
                return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
            };
            if (format == "tiff")
            {
                cv::Mat bgr16;
                frame.pixels.convertTo(bgr16, CV_16UC3, 65535.0);
                ok = ExifTransplant::writeTiff16(path, bgr16, exif, error, request.dpi);
                timings->add("encode", since(encode_from));
            }
            else
            {
                std::vector<uint8_t> bytes;
                cv::Mat bgr8 = ChainEngine::toBgr8(frame);
                if (format == "jpeg")
                {
                    ok = cv::imencode(".jpg", bgr8, bytes, {cv::IMWRITE_JPEG_QUALITY, quality});
                    if (ok)
                        bytes = ColourProfile::intoJpeg(
                            ExifTransplant::intoJpeg(ExifTransplant::jpegDensity(std::move(bytes), request.dpi), exif),
                            ColourProfile::srgb());
                }
                else if (magickName(format))
                {
                    ok = magickEncode(bgr8, format, quality, request.dpi, exif, bytes, error);
                }
                else
                {
                    ok = cv::imencode(".png", bgr8, bytes, {cv::IMWRITE_PNG_COMPRESSION, 6});
                    if (ok)
                        // The profile first, so that it lands after the
                        // two chunks put in front of it (all follow IHDR).
                        bytes = ExifTransplant::intoPng(
                            ExifTransplant::pngDensity(ColourProfile::intoPng(std::move(bytes), ColourProfile::srgb()),
                                                       request.dpi),
                            exif);
                }
                timings->add("encode", since(encode_from));
                if (ok)
                {
                    const auto write_from = std::chrono::steady_clock::now();
                    std::ofstream out(path, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                    out.flush();
                    ok = out.good();
                    timings->add("write", since(write_from));
                    if (!ok)
                        error = "writing the export failed";
                }
                else if (error.empty())
                    error = "encoding the export failed";
            }
            if (!ok)
            {
                fs::remove(path, ec); // ours: claimed above, never anyone else's
                return finish(ExportResult::Outcome::Internal, error);
            }
            if (!settle(target, error))
                return finish(ExportResult::Outcome::Internal, error);
            result.written_path = target.final;
            result.replaced = target.replaces();
            log().information("exported %s -> %s (%dx%d, %s%s%s)", request.file_path, target.final, result.width,
                              result.height, format, std::string(result.exif_copied ? ", EXIF copied" : ", no EXIF"),
                              std::string(result.replaced ? ", replacing the file that was there" : ""));
            result.timings = *timings;
            log().information("export of %s took %d ms: %s", request.file_path,
                              static_cast<int>(std::lround(timings->total())), timings->summary());
            // PIPE-COMPILE-1 §10: what the chain was compiled to.
            if (log().debug())
                log().debug("export of %s was compiled to: %s", request.file_path, timings->plan);
            return finish(ExportResult::Outcome::Ok, "");
        }
        catch (const std::exception &e)
        {
            return finish(ExportResult::Outcome::Internal, std::string("export failed: ") + e.what());
        }
    }
}
