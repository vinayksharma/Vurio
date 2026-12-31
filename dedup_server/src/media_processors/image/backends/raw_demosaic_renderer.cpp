#include "media_processors/image/backends/raw_demosaic_renderer.hpp"

#include "utils/temp_paths.hpp"

#include <Poco/Logger.h>
#include <algorithm>
#include <chrono>
#include <libraw/libraw.h>
#include <memory>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace MediaDedup
{
    namespace
    {
        struct Deadline
        {
            std::chrono::steady_clock::time_point at;
            bool expired() const { return std::chrono::steady_clock::now() >= at; }
        };

        /// LibRaw calls this between decode stages; a non-zero return aborts the
        /// decode with LIBRAW_CANCELLED_BY_CALLBACK. It is what keeps a huge or
        /// pathological RAW from occupying a pool thread past its budget, the
        /// same guarantee the subprocess paths get from their kill timeout.
        int abortOnDeadline(void *data, enum LibRaw_progress, int, int)
        {
            auto *deadline = static_cast<Deadline *>(data);
            return (deadline && deadline->expired()) ? 1 : 0;
        }
    }

    bool RawDemosaicRenderer::previewUsesHalfSize(int sensor_long_edge, bool xtrans, int long_edge)
    {
        if (sensor_long_edge <= 0 || long_edge <= 0)
            return false;
        const double half = sensor_long_edge / 2.0;
        // X-Trans: a 2x2 cell of its 6x6 pattern does not hold all three
        // colours, so the half-size picture is speckled until it is reduced
        // again. Bayer: every 2x2 cell is a full RGGB set.
        return xtrans ? half >= 2.0 * long_edge : half >= 0.95 * long_edge;
    }

    bool RawDemosaicRenderer::renderPreviewToFile(const std::string &source_path,
                                                  int long_edge,
                                                  int timeout_ms,
                                                  Preview &preview)
    {
        Poco::Logger &logger = Poco::Logger::get("RawDemosaicRenderer");
        try
        {
            Deadline deadline{std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)};

            // The sensor's size and pattern are in the header; half_size has
            // to be set before the file is opened, so the header is read
            // first and the file opened again when half size is chosen.
            bool half = false;
            {
                auto probe = std::make_unique<LibRaw>();
                if (probe->open_file(source_path.c_str()) != LIBRAW_SUCCESS)
                {
                    logger.debug("LibRaw could not open RAW file for a preview: %s", source_path);
                    return false;
                }
                const int sensor = std::max<int>(probe->imgdata.sizes.iwidth, probe->imgdata.sizes.iheight);
                half = previewUsesHalfSize(sensor, probe->imgdata.idata.filters == 9, long_edge);
                probe->recycle();
            }

            auto raw = std::make_unique<LibRaw>();
            raw->set_progress_handler(abortOnDeadline, &deadline);
            // As renderToBlob, so the two pictures have one look.
            raw->imgdata.params.use_camera_wb = 1;
            raw->imgdata.params.output_color = 1; // sRGB
            raw->imgdata.params.output_bps = 8;
            raw->imgdata.params.user_qual = 3; // AHD
            raw->imgdata.params.half_size = half ? 1 : 0;

            int rc = raw->open_file(source_path.c_str());
            if (rc == LIBRAW_SUCCESS)
                rc = raw->unpack();
            if (rc == LIBRAW_SUCCESS)
                rc = raw->dcraw_process();
            if (rc != LIBRAW_SUCCESS)
            {
                logger.debug("LibRaw preview develop failed (%d) for: %s", rc, source_path);
                raw->recycle();
                return false;
            }
            int err = 0;
            libraw_processed_image_t *image = raw->dcraw_make_mem_image(&err);
            if (!image)
            {
                logger.warning("LibRaw dcraw_make_mem_image failed (%d) for: %s", err, source_path);
                raw->recycle();
                return false;
            }

            bool ok = false;
            if (image->type == LIBRAW_IMAGE_BITMAP && image->colors == 3 && image->bits == 8)
            {
                const cv::Mat rgb(image->height, image->width, CV_8UC3, image->data);
                cv::Mat bgr;
                cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
                const double scale = static_cast<double>(long_edge) / std::max(bgr.cols, bgr.rows);
                if (scale < 1.0)
                    cv::resize(bgr, bgr, cv::Size(), scale, scale, cv::INTER_AREA);
                const std::string out_path = makeTempFilePath("raw_preview", ".jpg");
                // An intermediate: whoever asked encodes the picture it serves.
                ok = cv::imwrite(out_path, bgr, {cv::IMWRITE_JPEG_QUALITY, 95});
                if (ok)
                {
                    preview.jpeg_path = out_path;
                    preview.width = bgr.cols;
                    preview.height = bgr.rows;
                    preview.half_size = half;
                    logger.debug("Developed RAW preview %dx%d (%s) for: %s", bgr.cols, bgr.rows,
                                 std::string(half ? "half size" : "full size"), source_path);
                }
            }
            else
            {
                logger.warning("Unexpected demosaic output (type %d, %d colors, %d bits) for: %s",
                               static_cast<int>(image->type), static_cast<int>(image->colors),
                               static_cast<int>(image->bits), source_path);
            }
            LibRaw::dcraw_clear_mem(image);
            raw->recycle();
            return ok;
        }
        catch (const std::exception &e)
        {
            logger.error("Exception developing a preview of %s: %s", source_path, std::string(e.what()));
            return false;
        }
        catch (...)
        {
            logger.error("Unknown exception developing a preview of: %s", source_path);
            return false;
        }
    }

    bool RawDemosaicRenderer::renderToBlob(const std::string &source_path,
                                           int quality,
                                           int timeout_ms,
                                           Magick::Blob &blob)
    {
        Poco::Logger &logger = Poco::Logger::get("RawDemosaicRenderer");

        try
        {
            Deadline deadline{std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)};

            auto raw = std::make_unique<LibRaw>();
            raw->set_progress_handler(abortOnDeadline, &deadline);

            // Faithful-to-the-camera development: the camera's own white
            // balance, sRGB out at 8 bits (this feeds a JPEG), and the camera's
            // orientation applied to the pixels. AHD interpolation is LibRaw's
            // good-quality default — the user is zoomed in and looking closely,
            // which is the whole reason this path runs.
            raw->imgdata.params.use_camera_wb = 1;
            raw->imgdata.params.output_color = 1; // sRGB
            raw->imgdata.params.output_bps = 8;
            raw->imgdata.params.user_qual = 3;    // AHD
            raw->imgdata.params.half_size = 0;

            int rc = raw->open_file(source_path.c_str());
            if (rc != LIBRAW_SUCCESS)
            {
                logger.debug("LibRaw could not open RAW file (%d): %s", rc, source_path);
                return false;
            }

            rc = raw->unpack();
            if (rc != LIBRAW_SUCCESS)
            {
                logger.debug("LibRaw unpack failed (%d) for: %s", rc, source_path);
                raw->recycle();
                return false;
            }

            rc = raw->dcraw_process();
            if (rc != LIBRAW_SUCCESS)
            {
                logger.warning("LibRaw demosaic failed (%d) for: %s", rc, source_path);
                raw->recycle();
                return false;
            }

            int err = 0;
            libraw_processed_image_t *image = raw->dcraw_make_mem_image(&err);
            if (!image)
            {
                logger.warning("LibRaw dcraw_make_mem_image failed (%d) for: %s", err, source_path);
                raw->recycle();
                return false;
            }

            bool ok = false;
            if (image->type == LIBRAW_IMAGE_BITMAP && image->colors == 3 && image->bits == 8)
            {
                try
                {
                    Magick::Image encoded(image->width, image->height, "RGB",
                                          Magick::CharPixel, image->data);
                    encoded.magick("JPEG");
                    encoded.quality(quality);
                    encoded.write(&blob);
                    ok = blob.length() > 0;
                    logger.debug("Demosaiced RAW to %dx%d JPEG (%zu bytes): %s",
                                 static_cast<int>(image->width), static_cast<int>(image->height),
                                 blob.length(), source_path);
                }
                catch (const std::exception &e)
                {
                    logger.warning("Failed to JPEG-encode demosaiced RAW %s: %s",
                                   source_path, std::string(e.what()));
                }
            }
            else
            {
                logger.warning("Unexpected demosaic output (type %d, %d colors, %d bits) for: %s",
                               static_cast<int>(image->type), static_cast<int>(image->colors),
                               static_cast<int>(image->bits), source_path);
            }

            LibRaw::dcraw_clear_mem(image);
            raw->recycle();
            return ok;
        }
        catch (const std::exception &e)
        {
            logger.error("Exception demosaicing %s: %s", source_path, std::string(e.what()));
            return false;
        }
        catch (...)
        {
            logger.error("Unknown exception demosaicing: %s", source_path);
            return false;
        }
    }

} // namespace MediaDedup
