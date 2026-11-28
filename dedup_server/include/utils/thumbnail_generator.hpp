#pragma once

#include <functional>
#include <string>
#include <opencv2/core.hpp>
#include <cstdint>
#include <vector>
#include <Magick++.h>
#include "adjustments/render_plan.hpp"

namespace MediaDedup
{
    /**
     * @brief Utility for generating image thumbnails using ImageMagick
     *
     * Thread-safe static methods for creating JPEG thumbnails with configurable
     * size and quality. Supports ALL image formats including RAW files (ARW, CR2, NEF, etc.)
     * directly without transcoding. Runs synchronously in caller's thread.
     * Concurrency controlled by HTTP server thread pool.
     */
    class ThumbnailGenerator
    {
    public:
        /**
         * @brief FULLRES-1: the developed original of a RAW, shared between
         * the renders of its looks.
         *
         * A native-resolution render of an edited RAW develops the sensor
         * data (seconds) and then runs the chain on the result. The developed
         * image is the same for every look of the file, so the caller keeps
         * it: pass the path of one made earlier in `cached_path` and the
         * develop step is skipped (`used_cache`); when it had to be made, it
         * comes back in `developed` (JPEG at the requested quality — exactly
         * what the chain ran on) for the caller to keep. Only the RAW
         * develop path takes part; other formats decode cheaply or lossless
         * and are left as they were.
         */
        struct DevelopedOriginal
        {
            std::string cached_path;
            std::vector<uint8_t> developed;
            bool used_cache = false;
            /// The develop failed and the camera's embedded preview stood
            /// in. The result is not the developed image; say so to the user.
            bool used_fallback = false;
        };

        /**
         * @brief FULLRES-1: one full-size render, where it is, and what it
         * was made from.
         */
        struct FullSizeRender
        {
            std::string path;
            /// Rendered on the embedded preview: the RAW could not be developed.
            bool develop_fallback = false;
            /// Not kept in the store: the caller deletes the file.
            bool temporary = false;
        };

        /**
         * @brief FULLRES-1: THE full-size render of a file under a plan —
         * the original (identity plan: a RAW developed from its sensor data)
         * or a look. Served from the full-resolution store when it is there;
         * otherwise rendered (on the stored developed original when there is
         * one, else developing it and storing it too) and stored. One render
         * per (file, revision) at a time: the viewer's request and the
         * strip's thumbnail for the same edit share it.
         */
        static bool renderFullSize(const std::string &source_path,
                                   const Adjustments::RenderPlan &plan,
                                   int timeout_ms,
                                   FullSizeRender &out);

        /**
         * @brief Called (off the caller's locks) whenever a file's developed
         * original lands in the store: whatever holds a stand-in base for
         * that file (the live preview session) drops it for the real one.
         */
        static void setDevelopedOriginalStoredHook(std::function<void(const std::string &)> hook);

        /**
         * @brief Generate a thumbnail to a blob in memory
         *
         * @param source_path Path to the source image file
         * @param size Target size in pixels (longer edge will be this size)
         * @param quality JPEG quality (0-100, default 85)
         * @param blob Output blob containing the JPEG thumbnail data
         * @param timeout_ms Hard limit on the magick subprocess; expired decodes are killed
         * @param plan CHAIN-1: the file's non-destructive edits. An identity
         *        plan takes the paths below unchanged (OpenCV fast path,
         *        magick subprocess, LibRaw demosaic). A non-identity plan is
         *        rendered by the engine: the base is decoded (OpenCV for
         *        JPEG/PNG, magick to a temp file for everything else, LibRaw
         *        for native-resolution RAW), brought to the working size for
         *        `size`, run through the plan and encoded
         *        (docs/todo_tool_chain.md §5.3).
         * @return true if thumbnail generated successfully, false otherwise
         */
        static bool generateToBlob(const std::string &source_path,
                                    int size,
                                    Magick::Blob &blob,
                                    int quality = 85,
                                    int timeout_ms = DEFAULT_TIMEOUT_MS,
                                    const Adjustments::RenderPlan &plan = Adjustments::RenderPlan::identity(),
                                    DevelopedOriginal *original = nullptr);

        /**
         * @brief FULLRES-1: run `plan` on a developed original kept from an
         * earlier render (see DevelopedOriginal) instead of developing the
         * RAW again. False when the file is missing or unreadable, or the
         * chain fails; the caller then develops as usual.
         */
        static bool renderOnDevelopedOriginal(const std::string &source_path,
                                              const std::string &developed_path,
                                              int size,
                                              int quality,
                                              const Adjustments::RenderPlan &plan,
                                              Magick::Blob &blob);


        /**
         * @brief Build the magick CLI argument vector for one thumbnail render.
         *
         * Exposed for unit testing. `-strip` is load-bearing: without it the
         * source's EXIF/XMP/ICC profiles are copied into every thumbnail and
         * dwarf the pixel data at thumbnail sizes (measured 75-98% of output
         * bytes); `-colorspace sRGB` already fixes the rendering intent.
         *
         * @param read_path Magick input spec (may carry a format prefix)
         * @param output_path Output JPEG path (written with a jpeg: prefix)
         * @param size Longest-edge target; <= 0 skips the resize (native)
         * @param quality JPEG quality
         */
        static std::vector<std::string> buildMagickArgs(const std::string &read_path,
                                                        const std::string &output_path,
                                                        int size,
                                                        int quality);

        /**
         * @brief MP-3: explicit native-resolution sentinel.
         *
         * Renders at source resolution and is ONLY for the full-res viewer
         * paths, which stream/hold the result themselves and never store it
         * in the thumbnail cache. It is deliberately NOT a valid cached
         * thumbnail size: size=0 used to pass validation and produce
         * full-resolution "thumbnails" cached forever that the best-fit
         * query could never serve.
         */
        static constexpr int kNativeResolution = 0;

        /**
         * @brief CHAIN-6 (docs/todo_tool_chain.md §8): the file's pixels at
         * native resolution, upright, 8-bit BGR, with no edit applied — the
         * export's base. JPEG/PNG decode in-process; RAW sensor data is
         * developed (quality 100 intermediate); everything else goes once
         * through magick to a temp PNG. Empty on failure.
         */
        static cv::Mat decodeNativeBase(const std::string &source_path, int timeout_ms = DEFAULT_TIMEOUT_MS);

        /**
         * @brief Validate if a size is supported for CACHED thumbnails
         * @param size Size to validate
         * @return true if size is one of: 128, 256, 512, 1024
         */
        static bool isValidSize(int size);

        /**
         * @brief Get the closest valid cached-thumbnail size
         * @param requested_size Requested size
         * @return Closest valid size (128, 256, 512, or 1024)
         */
        static int getClosestValidSize(int requested_size);

    private:
        static void notifyDevelopedOriginalStored(const std::string &source_path);
        static bool thumbnailFromFullSize(const std::string &source_path, int size, int quality, int timeout_ms,
                                          const Adjustments::RenderPlan &plan, Magick::Blob &blob);

        // Supported CACHED thumbnail sizes (native resolution is the
        // kNativeResolution sentinel, never cached)
        static constexpr int VALID_SIZES[] = {128, 256, 512, 1024};
        static constexpr int DEFAULT_SIZE = 256;
        static constexpr int DEFAULT_QUALITY = 85;

    public:
        // Hard cap on one magick subprocess. Generous enough for a legitimate
        // full-RAW demosaic on a slow volume; a hung decoder is killed so it
        // can never pin a pool thread forever.
        static constexpr int DEFAULT_TIMEOUT_MS = 60000;

    private:
    };

} // namespace MediaDedup
