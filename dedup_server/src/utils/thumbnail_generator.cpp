#include "utils/thumbnail_generator.hpp"
#include "core/grpc_server/full_res_cache_registry.hpp"
#include "adjustments/chain_engine.hpp"
#include "media_processors/image/backends/tiff_validator.hpp"
#include "media_processors/image/backends/raw_file_detector.hpp"
#include "media_processors/image/backends/raw_demosaic_renderer.hpp"
#include "media_processors/image/backends/raw_embedded_extractor.hpp"
#include "utils/subprocess_runner.hpp"
#include "utils/temp_paths.hpp"
#include "utils/tool_paths.hpp"
#include <Poco/Logger.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <Magick++.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace MediaDedup
{
    namespace
    {
        struct TempFileCleanup
        {
            std::string path;
            ~TempFileCleanup()
            {
                if (!path.empty())
                {
                    std::error_code ec;
                    std::filesystem::remove(path, ec);
                }
            }
        };

        /// Where the pixels for one render should come from.
        struct ResolvedInput
        {
            /// magick/OpenCV input spec (may carry a "jpeg:"/"png:"/"tiff:" prefix).
            std::string read_path;
            /// Set instead of `read_path` when the only adequate source is the
            /// RAW sensor data itself: the caller demosaics this in-process.
            std::string demosaic_source;
            /// Second chance if the demosaic fails — the camera's embedded
            /// preview. Better a small real image than no image at all.
            std::string fallback_read_path;
        };

        /// Shared front half of thumbnail generation: validates the source and
        /// resolves where to read pixels from. RAW files route through the
        /// single consolidated decoder (RawEmbeddedExtractor); everything else
        /// gets a magic-bytes format prefix. Returns false when the source is
        /// unusable.
        ///
        /// `size` is the caller's longest-edge target (kNativeResolution for the
        /// full-resolution viewer path). It decides whether a sub-full-size
        /// embedded RAW preview is good enough: at thumbnail sizes any embedded
        /// image is, at native resolution it is not — see the RAW branch.
        bool resolveInputPath(const std::string &source_path,
                              int size,
                              int timeout_ms,
                              ResolvedInput &input,
                              TempFileCleanup &cleanup,
                              Poco::Logger &logger)
        {
            std::string &read_path = input.read_path;
            if (!std::filesystem::exists(source_path))
            {
                logger.error("Source file not found: %s", source_path);
                return false;
            }

            // Fail fast on zero-filled/truncated copies — no decoder can read
            // them, and burning a magick attempt (and its timeout) is waste.
            if (RawFileDetector::HasZeroedHeader(source_path))
            {
                logger.error("Corrupted file (zeroed header), skipping: %s", source_path);
                return false;
            }

            // CRITICAL: Validate TIFF files BEFORE passing to ImageMagick
            if (TiffValidator::isTiffFile(source_path))
            {
                auto result = TiffValidator::validate(source_path);
                if (!result.is_valid)
                {
                    logger.warning("Skipping corrupted TIFF file (pre-validation failed): %s - %s",
                                   source_path, result.error_message);
                    return false;
                }
            }

            read_path = source_path;

            if (RawFileDetector::IsRawFile(source_path))
            {
                // PREVIEW-1: every picture of a RAW is Vurio's develop of
                // its sensor data, so a tile, a preview and the full-size
                // picture have one look. The camera's embedded JPEG (the
                // camera's own rendering) is only the fallback below, for a
                // file LibRaw cannot develop.
                if (size != ThumbnailGenerator::kNativeResolution)
                {
                    RawDemosaicRenderer::Preview developed;
                    if (RawDemosaicRenderer::renderPreviewToFile(source_path, size, timeout_ms, developed))
                    {
                        cleanup.path = developed.jpeg_path;
                        read_path = "jpeg:" + developed.jpeg_path;
                        return true;
                    }
                    logger.warning("RAW develop failed, the tile falls back to the embedded preview: %s",
                                   source_path);
                }
                if (auto embedded = RawEmbeddedExtractor::extract(source_path))
                {
                    cleanup.path = embedded->jpeg_path;

                    // FULLRES-1: at native resolution a RAW is always
                    // developed from its sensor data. The embedded JPEG is
                    // the camera's own rendering (a Fuji RAF's carries its
                    // film simulation and in-camera adjustments), which is
                    // not the image the edit chain is meant to stand on, even
                    // when it has the sensor's full resolution; and often it
                    // has not (1616x1080 out of 5496x3672 is an ordinary Sony
                    // ARW). It stays as the fallback if the develop fails,
                    // and the caller is told (DevelopedOriginal::used_fallback).
                    if (size != ThumbnailGenerator::kNativeResolution)
                    {
                        read_path = "jpeg:" + embedded->jpeg_path;
                    }
                    else
                    {
                        read_path.clear();
                        input.demosaic_source = source_path;
                        input.fallback_read_path = "jpeg:" + embedded->jpeg_path;
                    }
                }
                else
                {
                    // No usable embedded image (e.g. lossy/JXL-compressed
                    // Lightroom DNGs whose thumbs LibRaw hands back as JXL,
                    // which nothing downstream decodes). TIFF-magic RAWs still
                    // carry a plain preview IFD that magick's tiff reader can
                    // decode — far better than the bare-RAW delegate, which
                    // needs an external tool like darktable-cli that may not
                    // exist. At native resolution that preview IFD is still
                    // only a preview, so develop the sensor data and keep the
                    // IFD as the fallback.
                    std::string tiff_read_path;
                    if (RawFileDetector::DetectFormatFromMagicBytes(source_path) == ImageFormat::TIFF)
                        tiff_read_path = "tiff:" + source_path;

                    if (size == ThumbnailGenerator::kNativeResolution)
                    {
                        read_path.clear();
                        input.demosaic_source = source_path;
                        input.fallback_read_path = tiff_read_path;
                    }
                    else if (!tiff_read_path.empty())
                    {
                        read_path = tiff_read_path;
                    }
                }
                return true;
            }

            ImageFormat format = RawFileDetector::DetectFormatFromMagicBytes(source_path);
            if (format == ImageFormat::JPEG)
                read_path = "jpeg:" + source_path;
            else if (format == ImageFormat::PNG)
                read_path = "png:" + source_path;
            else if (format == ImageFormat::TIFF)
                read_path = "tiff:" + source_path;
            return true;
        }

#if defined(HAVE_OPENCV)
        /// MP-1: in-process thumbnail for JPEG/PNG inputs — no subprocess, no
        /// temp output file. Decodes at 1/4 resolution when the source is
        /// comfortably larger than the thumbnail (libjpeg scaled decode),
        /// resizes to fit `size` (matching magick's "SxS" geometry), and
        /// encodes a metadata-free JPEG. EXIF orientation is applied by
        /// cv::imread. Returns false on any failure — the caller falls back
        /// to the magick subprocess path.
        bool encodeThumbnailWithOpenCv(const std::string &path,
                                       int size,
                                       int quality,
                                       Magick::Blob &blob,
                                       Poco::Logger &logger)
        {
            try
            {
                cv::setNumThreads(0);
                cv::Mat img;
                if (size > 0)
                {
                    img = cv::imread(path, cv::IMREAD_REDUCED_COLOR_4);
                    if (!img.empty() && std::min(img.rows, img.cols) < size)
                        img = cv::Mat();
                }
                if (img.empty())
                    img = cv::imread(path, cv::IMREAD_COLOR);
                if (img.empty())
                    return false;

                if (size > 0)
                {
                    double scale = std::min(static_cast<double>(size) / img.cols,
                                            static_cast<double>(size) / img.rows);
                    int nw = std::max(1, static_cast<int>(std::lround(img.cols * scale)));
                    int nh = std::max(1, static_cast<int>(std::lround(img.rows * scale)));
                    if (nw != img.cols || nh != img.rows)
                        cv::resize(img, img, cv::Size(nw, nh), 0, 0,
                                   scale < 1.0 ? cv::INTER_AREA : cv::INTER_LINEAR);
                }

                std::vector<uchar> encoded;
                if (!cv::imencode(".jpg", img, encoded, {cv::IMWRITE_JPEG_QUALITY, quality}) || encoded.empty())
                    return false;
                blob.update(encoded.data(), encoded.size());
                logger.debug("Generated thumbnail in-process (OpenCV): %s (%zu bytes)", path, encoded.size());
                return true;
            }
            catch (...)
            {
                return false;
            }
        }
#endif

        /// CHAIN-1: decode a JPEG/PNG base no larger than the engine needs.
        /// libjpeg's scaled decode (1/8, 1/4, 1/2) is tried coarse to fine;
        /// the geometry is normalised, so the ratio of rendered size to base
        /// size is the same at every level and tells whether a level still
        /// reaches `target` on the output's longest side. `target` <= 0 is
        /// native: the full decode.
        // CHAIN-5: a thumbnail or full render computes a missing detected
        // mask inline (it is off the UI thread already, docs §5.6).
        Adjustments::RenderPlan::RenderOptions editOptions(const std::string &source_path)
        {
            Adjustments::RenderPlan::RenderOptions options;
            options.file_path = source_path;
            options.inline_masks = true;
            return options;
        }

        cv::Mat decodeBaseForTarget(const std::string &path, const Adjustments::RenderPlan &plan, int target)
        {
            if (target > 0)
            {
                for (int flag : {cv::IMREAD_REDUCED_COLOR_8, cv::IMREAD_REDUCED_COLOR_4, cv::IMREAD_REDUCED_COLOR_2})
                {
                    cv::Mat img;
                    try
                    {
                        img = cv::imread(path, flag);
                    }
                    catch (...)
                    {
                        img = cv::Mat();
                    }
                    if (img.empty())
                        break;
                    Adjustments::Size base{static_cast<double>(img.cols), static_cast<double>(img.rows)};
                    Adjustments::Size out = plan.displaySize(base);
                    if (std::max(out.width, out.height) >= target)
                        return img;
                }
            }
            return Adjustments::ChainEngine::decodeBgr8(path, 0);
        }

        /// CHAIN-1/CHAIN-6: the engine's base from a resolved read path.
        /// JPEG/PNG decode in-process (no larger than `target` needs);
        /// everything else is decoded once by magick to a temp PNG at native
        /// resolution, which is the one subprocess the exotic formats always
        /// cost. Empty on failure (logged).
        cv::Mat decodeEditBase(const std::string &read_path, const Adjustments::RenderPlan &plan, int target,
                               int timeout_ms, Poco::Logger &logger, const std::string &source_for_log)
        {
            cv::Mat base;
            std::string plain_path = read_path;
            bool opencv_ok_format = false;
            if (plain_path.rfind("jpeg:", 0) == 0)
            {
                plain_path = plain_path.substr(5);
                opencv_ok_format = true;
            }
            else if (plain_path.rfind("png:", 0) == 0)
            {
                plain_path = plain_path.substr(4);
                opencv_ok_format = true;
            }
            if (opencv_ok_format)
                base = decodeBaseForTarget(plain_path, plan, target);
            if (base.empty())
            {
                TempFileCleanup base_cleanup;
                base_cleanup.path = makeTempFilePath("adj_base", ".png");
                std::vector<std::string> args = {read_path, "-strip", "-depth", "8", "-auto-orient",
                                                 "-colorspace", "sRGB", "png:" + base_cleanup.path};
                SubprocessResult result = runProcessWithTimeout(ToolPaths::magickPath(), args, timeout_ms,
                                                                ToolPaths::magickResourceEnv());
                if (result.timed_out || result.exit_code != 0)
                {
                    logger.error("magick base decode failed for the edit chain: %s", source_for_log);
                    return {};
                }
                base = Adjustments::ChainEngine::decodeBgr8(base_cleanup.path);
            }
            return base;
        }

        /// Shared back half: run magick with a hard timeout to produce the
        /// output JPEG.
        bool runMagick(const std::string &read_path,
                       const std::string &output_path,
                       int size,
                       int quality,
                       int timeout_ms,
                       const std::string &source_for_log,
                       Poco::Logger &logger)
        {
            std::vector<std::string> args =
                ThumbnailGenerator::buildMagickArgs(read_path, output_path, size, quality);

            SubprocessResult result = runProcessWithTimeout(ToolPaths::magickPath(), args, timeout_ms,
                                                            ToolPaths::magickResourceEnv());
            if (result.timed_out)
            {
                logger.error("magick timed out after %d ms for file: %s", timeout_ms, source_for_log);
                return false;
            }
            if (result.exit_code != 0)
            {
                logger.error("magick command failed with exit code %d for file: %s", result.exit_code, source_for_log);
                return false;
            }
            if (!std::filesystem::exists(output_path))
            {
                logger.error("magick succeeded but output file is missing: %s", output_path);
                return false;
            }
            return true;
        }
    }

    std::vector<std::string> ThumbnailGenerator::buildMagickArgs(const std::string &read_path,
                                                                 const std::string &output_path,
                                                                 int size,
                                                                 int quality)
    {
        std::vector<std::string> args;
        args.push_back(read_path);
        // Drop EXIF/XMP/ICC/IPTC profiles from the output: at thumbnail sizes
        // they are most of the bytes, and nothing reads metadata off a cached
        // thumbnail. Placed right after the input so every later operator works
        // on the stripped image.
        args.push_back("-strip");
        args.push_back("-depth");
        args.push_back("8");
        args.push_back("-auto-orient");
        args.push_back("-colorspace");
        args.push_back("sRGB");
        if (size > 0)
        {
            args.push_back("-resize");
            args.push_back(std::to_string(size) + "x" + std::to_string(size));
        }
        args.push_back("-quality");
        args.push_back(std::to_string(quality));
        args.push_back("jpeg:" + output_path);
        return args;
    }

    // CL-2: the file-output generate() variant deleted (production uses
    // generateToBlob; the last file-variant callers died with the HTTP surface).

    bool ThumbnailGenerator::generateToBlob(const std::string &source_path,
                                             int size,
                                             Magick::Blob &blob,
                                             int quality,
                                             int timeout_ms,
                                             const Adjustments::RenderPlan &plan,
                                             DevelopedOriginal *original)
    {
        try
        {
            Poco::Logger &logger = Poco::Logger::get("ThumbnailGenerator");

            // MP-3: the native-resolution sentinel bypasses size snapping —
            // it is for the full-res viewer paths only, never cached.
            if (size != kNativeResolution && !isValidSize(size))
            {
                logger.warning("Invalid thumbnail size %d requested, using closest valid size", size);
                size = getClosestValidSize(size);
            }

            // FULLRES-1: an edited file's thumbnail is its full-size look,
            // scaled down: the chain runs on the full-resolution image (a
            // RAW's developed sensor data), never on a preview of it.
            if (!plan.isIdentity() && size != kNativeResolution)
                return thumbnailFromFullSize(source_path, size, quality, timeout_ms, plan, blob);

            TempFileCleanup cleanup;
            ResolvedInput input;
            if (!resolveInputPath(source_path, size, timeout_ms, input, cleanup, logger))
                return false;

            // Native resolution out of RAW sensor data: develop it in-process.
            // This IS the requested output — full resolution, encoded once at
            // the requested quality — so nothing below needs to run.
            TempFileCleanup demosaic_cleanup;
            if (!input.demosaic_source.empty())
            {
                // FULLRES-1: a look of a RAW whose developed original the
                // caller already has: run the chain on that, no develop.
                if (original && !plan.isIdentity() && !original->cached_path.empty())
                {
                    if (renderOnDevelopedOriginal(source_path, original->cached_path, size, quality, plan, blob))
                    {
                        original->used_cache = true;
                        return true;
                    }
                    logger.warning("Cached developed RAW unusable, developing again: %s", source_path);
                }
                if (RawDemosaicRenderer::renderToBlob(input.demosaic_source, quality, timeout_ms, blob))
                {
                    if (plan.isIdentity())
                        return true;
                    // CHAIN-1: the developed RAW is the engine's base.
                    std::vector<uint8_t> developed(static_cast<const uint8_t *>(blob.data()),
                                                   static_cast<const uint8_t *>(blob.data()) + blob.length());
                    if (original)
                        original->developed = developed;
                    cv::Mat base = Adjustments::ChainEngine::decodeBgr8(developed);
                    std::vector<uint8_t> jpeg;
                    if (!Adjustments::ChainEngine::renderToJpeg(base, plan, size, quality, jpeg, nullptr, nullptr, editOptions(source_path)))
                    {
                        logger.error("Edit chain failed on the developed RAW: %s", source_path);
                        return false;
                    }
                    blob.update(jpeg.data(), jpeg.size());
                    return true;
                }
                else
                {
                if (input.fallback_read_path.empty())
                    return false;
                // A small real image beats none, and beats letting a readable
                // file drift into the negative cache.
                logger.warning("RAW demosaic failed, falling back to the embedded preview for: %s", source_path);
                input.read_path = input.fallback_read_path;
                if (original)
                    original->used_fallback = true;
                }
            }

            const std::string &read_path = input.read_path;

            // CHAIN-1 (docs/todo_tool_chain.md §5.3): an edited file is
            // rendered by the engine on a decoded base. JPEG/PNG decode
            // in-process (with libjpeg's scaled decode when the working size
            // allows); everything else is decoded once by magick to a temp
            // PNG at native resolution, which is the one subprocess the
            // exotic formats always cost.
            if (!plan.isIdentity())
            {
                cv::Mat base = decodeEditBase(read_path, plan, size, timeout_ms, logger, source_path);
                if (base.empty())
                {
                    logger.error("Base image could not be decoded for the edit chain: %s", source_path);
                    return false;
                }
                std::vector<uint8_t> jpeg;
                if (!Adjustments::ChainEngine::renderToJpeg(base, plan, size, quality, jpeg, nullptr, nullptr, editOptions(source_path)))
                {
                    logger.error("Edit chain render failed for: %s", source_path);
                    return false;
                }
                blob.update(jpeg.data(), jpeg.size());
                logger.debug("Generated edited render in-process: %s (%zu bytes)", source_path, jpeg.size());
                return true;
            }

#if defined(HAVE_OPENCV)
            // MP-1: JPEG/PNG inputs (previews, RAW-embedded JPEGs, ordinary
            // photos — the overwhelming majority) encode in-process; magick
            // remains the fallback and the path for TIFF/HEIC/exotics.
            {
                std::string plain_path = read_path;
                bool opencv_ok_format = false;
                if (plain_path.rfind("jpeg:", 0) == 0)
                {
                    plain_path = plain_path.substr(5);
                    opencv_ok_format = true;
                }
                else if (plain_path.rfind("png:", 0) == 0)
                {
                    plain_path = plain_path.substr(4);
                    opencv_ok_format = true;
                }
                if (opencv_ok_format && encodeThumbnailWithOpenCv(plain_path, size, quality, blob, logger))
                    return true;
            }
#endif

            TempFileCleanup out_cleanup;
            out_cleanup.path = makeTempFilePath("thumb_out", ".jpg");

            if (!runMagick(read_path, out_cleanup.path, size, quality, timeout_ms, source_path, logger))
                return false;

            std::ifstream file(out_cleanup.path, std::ios::binary | std::ios::ate);
            if (!file.is_open())
            {
                logger.error("Failed to read temporary output file: %s", out_cleanup.path);
                return false;
            }

            std::streamsize out_size = file.tellg();
            file.seekg(0, std::ios::beg);

            if (out_size <= 0)
            {
                logger.error("Generated temporary file is empty: %s", out_cleanup.path);
                return false;
            }

            std::vector<std::uint8_t> data(out_size);
            if (file.read(reinterpret_cast<char *>(data.data()), out_size))
            {
                blob.update(data.data(), out_size);
                logger.debug("Generated thumbnail to blob: %s -> blob (%zu bytes)", source_path, static_cast<size_t>(out_size));
                return true;
            }

            logger.error("Failed to read data from temporary output file: %s", out_cleanup.path);
            return false;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailGenerator").error("Exception in generateToBlob: %s", std::string(e.what()));
            return false;
        }
    }

    namespace
    {
        // One full-size render of a (file, revision) at a time: the viewer's
        // request and the strip's thumbnail for the same edit arrive
        // together, and the second must find the first's render, not repeat it.
        std::mutex &fullSizeRenderGate(const std::string &key)
        {
            static std::mutex table_mutex;
            static std::unordered_map<std::string, std::unique_ptr<std::mutex>> table;
            std::lock_guard<std::mutex> lock(table_mutex);
            if (table.size() > 4096)
            {
                for (auto it = table.begin(); it != table.end();)
                {
                    if (it->second->try_lock())
                    {
                        it->second->unlock();
                        it = table.erase(it);
                    }
                    else
                        ++it;
                }
            }
            auto &slot = table[key];
            if (!slot)
                slot = std::make_unique<std::mutex>();
            return *slot;
        }

        std::mutex g_hook_mutex;
        std::function<void(const std::string &)> g_original_stored_hook;
    }

    void ThumbnailGenerator::setDevelopedOriginalStoredHook(std::function<void(const std::string &)> hook)
    {
        std::lock_guard<std::mutex> lock(g_hook_mutex);
        g_original_stored_hook = std::move(hook);
    }

    bool ThumbnailGenerator::renderFullSize(const std::string &source_path,
                                            const Adjustments::RenderPlan &plan,
                                            int timeout_ms,
                                            FullSizeRender &out)
    {
        using MediaDedup::FullResLruCache;
        namespace Store = MediaDedup::Core;
        const int revision = plan.isIdentity() ? 0 : plan.revision();
        // A chain with no revision (a plan compiled outside the store) has
        // no name to be kept under: rendered, handed back in a temp file.
        const bool keyed = plan.isIdentity() || revision != 0;
        const int64_t mtime = Store::fullResSourceMtime(source_path);
        auto temp_path = []() { return makeTempFilePath("fullres", ".jpg"); };

        std::unique_lock<std::mutex> gate;
        if (keyed)
        {
            gate = std::unique_lock<std::mutex>(fullSizeRenderGate(FullResLruCache::revisionKey(source_path, revision)));
            if (auto hit = Store::fullResCache().getFresh(FullResLruCache::storeKey(source_path, revision), mtime, revision))
            {
                out.path = hit->temp_path;
                out.develop_fallback = hit->develop_fallback;
                out.temporary = false;
                return true;
            }
        }

        // A look runs on the developed original. Developing is most of the
        // wait and the same for every look of the file, so the original is
        // kept in the store (it is also what a muted chain shows): found
        // there, the develop step is skipped; made here, it is stored for
        // the next look. Reading it also marks it used, so the store drops
        // a photo's looks before its original.
        DevelopedOriginal original;
        bool on_fallback = false;
        if (revision != 0)
        {
            if (auto base = Store::fullResCache().getFresh(FullResLruCache::storeKey(source_path, 0), mtime, 0))
            {
                // An original that is itself the fallback is not a developed
                // one: try to develop again rather than build on it.
                if (!base->develop_fallback)
                    original.cached_path = base->temp_path;
            }
            // Not there yet: develop it through the same door (and gate) as
            // the viewer's own request for the original, so the two arriving
            // together develop the RAW once. Other formats decode directly.
            if (original.cached_path.empty() && RawFileDetector::IsRawFile(source_path))
            {
                FullSizeRender developed;
                if (renderFullSize(source_path, Adjustments::RenderPlan::identity(), timeout_ms, developed) &&
                    !developed.develop_fallback && !developed.temporary)
                    original.cached_path = developed.path;
            }
        }

        Magick::Blob blob;
        // size 0 = native resolution, quality 95
        if (!generateToBlob(source_path, kNativeResolution, blob, 95, timeout_ms, plan, &original))
            return false;
        on_fallback = original.used_fallback;

        if (!original.developed.empty())
        {
            Store::storeFullRes(source_path, 0, mtime, original.developed.data(), original.developed.size(), temp_path);
            notifyDevelopedOriginalStored(source_path);
        }

        if (!keyed)
        {
            out.path = temp_path();
            std::ofstream file(out.path, std::ios::binary);
            file.write(static_cast<const char *>(blob.data()), static_cast<std::streamsize>(blob.length()));
            file.close();
            if (file.fail())
                return false;
            out.temporary = true;
            out.develop_fallback = on_fallback;
            return true;
        }

        out.path = Store::storeFullRes(source_path, revision, mtime, blob.data(), blob.length(), temp_path, on_fallback);
        if (out.path.empty())
            return false;
        if (revision == 0)
            notifyDevelopedOriginalStored(source_path);
        out.develop_fallback = on_fallback;
        out.temporary = false;
        return true;
    }

    void ThumbnailGenerator::notifyDevelopedOriginalStored(const std::string &source_path)
    {
        std::function<void(const std::string &)> hook;
        {
            std::lock_guard<std::mutex> lock(g_hook_mutex);
            hook = g_original_stored_hook;
        }
        if (hook)
            hook(source_path);
    }

    bool ThumbnailGenerator::thumbnailFromFullSize(const std::string &source_path,
                                                   int size,
                                                   int quality,
                                                   int timeout_ms,
                                                   const Adjustments::RenderPlan &plan,
                                                   Magick::Blob &blob)
    {
        Poco::Logger &logger = Poco::Logger::get("ThumbnailGenerator");
        FullSizeRender full;
        if (!renderFullSize(source_path, plan, timeout_ms, full))
        {
            logger.error("Full-size look could not be rendered for the thumbnail of: %s", source_path);
            return false;
        }
        TempFileCleanup cleanup;
        if (full.temporary)
            cleanup.path = full.path;
        if (!encodeThumbnailWithOpenCv(full.path, size, quality, blob, logger))
        {
            logger.error("Thumbnail could not be scaled from the full-size look of: %s", source_path);
            return false;
        }
        return true;
    }

    bool ThumbnailGenerator::renderOnDevelopedOriginal(const std::string &source_path,
                                                       const std::string &developed_path,
                                                       int size,
                                                       int quality,
                                                       const Adjustments::RenderPlan &plan,
                                                       Magick::Blob &blob)
    {
        try
        {
            // Through the same decoder as freshly developed bytes, so both
            // routes hand the chain one and the same base.
            std::ifstream cached(developed_path, std::ios::binary);
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(cached)), std::istreambuf_iterator<char>());
            if (bytes.empty())
                return false;
            cv::Mat base = Adjustments::ChainEngine::decodeBgr8(bytes);
            if (base.empty())
                return false;
            std::vector<uint8_t> jpeg;
            if (!Adjustments::ChainEngine::renderToJpeg(base, plan, size, quality, jpeg, nullptr, nullptr, editOptions(source_path)))
                return false;
            blob.update(jpeg.data(), jpeg.size());
            return true;
        }
        catch (const std::exception &e)
        {
            Poco::Logger::get("ThumbnailGenerator").error("Exception in renderOnDevelopedOriginal: %s", std::string(e.what()));
            return false;
        }
    }

    bool ThumbnailGenerator::isValidSize(int size)
    {
        for (int valid_size : VALID_SIZES)
        {
            if (size == valid_size)
                return true;
        }
        return false;
    }

    int ThumbnailGenerator::getClosestValidSize(int requested_size)
    {
        // MP-3: 0 is no longer a cached-thumbnail size — small/zero requests
        // snap to the smallest real size instead of a full-resolution render.
        // (The live bug: the gRPC default size=80 normalized to 0 and cached
        // full-resolution files forever.)
        if (requested_size <= 0)
            return DEFAULT_SIZE;

        int closest = VALID_SIZES[0];
        int min_diff = std::abs(requested_size - closest);

        for (int valid_size : VALID_SIZES)
        {
            int diff = std::abs(requested_size - valid_size);
            if (diff < min_diff)
            {
                min_diff = diff;
                closest = valid_size;
            }
        }

        return closest;
    }

    cv::Mat ThumbnailGenerator::decodeNativeBase(const std::string &source_path, int timeout_ms)
    {
        Poco::Logger &logger = Poco::Logger::get("ThumbnailGenerator");
        try
        {
            TempFileCleanup cleanup;
            ResolvedInput input;
            if (!resolveInputPath(source_path, kNativeResolution, timeout_ms, input, cleanup, logger))
                return {};
            if (!input.demosaic_source.empty())
            {
                // Developed sensor data is the export's base; the intermediate
                // JPEG is at quality 100 so it costs nothing visible.
                Magick::Blob blob;
                if (RawDemosaicRenderer::renderToBlob(input.demosaic_source, 100, timeout_ms, blob))
                {
                    std::vector<uint8_t> developed(static_cast<const uint8_t *>(blob.data()),
                                                   static_cast<const uint8_t *>(blob.data()) + blob.length());
                    cv::Mat base = Adjustments::ChainEngine::decodeBgr8(developed);
                    if (!base.empty())
                        return base;
                }
                if (input.fallback_read_path.empty())
                    return {};
                logger.warning("RAW demosaic failed, exporting from the embedded preview: %s", source_path);
                input.read_path = input.fallback_read_path;
            }
            return decodeEditBase(input.read_path, Adjustments::RenderPlan::identity(), kNativeResolution, timeout_ms,
                                  logger, source_path);
        }
        catch (const std::exception &e)
        {
            logger.error("native base decode failed for %s: %s", source_path, std::string(e.what()));
            return {};
        }
    }

} // namespace MediaDedup
