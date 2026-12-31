#pragma once

#include <Magick++.h>
#include <string>

namespace MediaDedup
{
    /**
     * @brief Renders a RAW file to a full-resolution JPEG by demosaicing it.
     *
     * The counterpart to RawEmbeddedExtractor: where that lifts out whatever
     * JPEG the camera embedded (routinely a fraction of the sensor's
     * resolution — 1616x1080 out of 5496x3672 is an ordinary Sony ARW), this
     * develops the sensor data itself and is the ONLY way to a genuinely
     * full-resolution image. It is correspondingly expensive (seconds), so it
     * belongs on the viewer's on-demand zoom path, never on a bulk one.
     *
     * Deliberately in-process via LibRaw, which the server already links,
     * rather than through `magick`: ImageMagick has no built-in RAW decoder
     * and shells out to an external delegate (darktable-cli / ufraw) that is
     * not part of this application's dependencies and is absent on a stock
     * machine — so every "full resolution" render through it failed and fell
     * back to the camera's small embedded preview.
     */
    class RawDemosaicRenderer
    {
    public:
        /**
         * @brief Demosaic `source_path` and JPEG-encode it at native resolution.
         *
         * Camera orientation is baked into the pixels (LibRaw applies the flip),
         * so the output needs no EXIF and carries none.
         *
         * @param source_path RAW file to develop
         * @param quality JPEG quality for the encode
         * @param timeout_ms Wall-clock budget; the decode is aborted via LibRaw's
         *        progress callback once it is exceeded, so a pathological file
         *        can never pin a thread-pool thread indefinitely
         * @param blob Receives the encoded JPEG on success
         * @return true on success; false if LibRaw cannot read/develop the file
         *         or the budget ran out — callers should fall back to the
         *         embedded preview rather than treat the file as unreadable
         */
        static bool renderToBlob(const std::string &source_path,
                                 int quality,
                                 int timeout_ms,
                                 Magick::Blob &blob);

        /// What renderPreviewToFile wrote.
        struct Preview
        {
            /// A temporary JPEG; the caller removes it.
            std::string jpeg_path;
            int width = 0;
            int height = 0;
            /// The develop skipped interpolation (LibRaw `half_size`).
            bool half_size = false;
        };

        /**
         * @brief PREVIEW-1: develop `source_path` for a picture no larger than
         *        `long_edge` and write it as a JPEG, upright, without EXIF.
         *
         * The same develop as renderToBlob (camera white balance, sRGB), so a
         * thumbnail, a preview and the full-size picture of one RAW have one
         * look and differ in sharpness only. It replaces the camera's
         * embedded JPEG, which carries the camera's own rendering.
         *
         * The develop is done at half size, which is several times quicker,
         * when that still covers the picture asked for: on a Bayer sensor
         * when half the sensor is within 5% of `long_edge`; on an X-Trans
         * sensor, where the half-size picture carries coloured speckle, only
         * when it is then reduced to half again or less (a thumbnail). The
         * result is scaled down to `long_edge` when larger.
         *
         * @return false when LibRaw cannot develop the file or the budget ran
         *         out: the caller falls back to the embedded preview.
         */
        static bool renderPreviewToFile(const std::string &source_path,
                                        int long_edge,
                                        int timeout_ms,
                                        Preview &preview);

        /// The rule above: whether a sensor of `sensor_long_edge` pixels is
        /// developed at half size for a picture of `long_edge`.
        static bool previewUsesHalfSize(int sensor_long_edge, bool xtrans, int long_edge);
    };

} // namespace MediaDedup
