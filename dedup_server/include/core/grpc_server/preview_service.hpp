#pragma once

// CHAIN-1 (docs/todo_tool_chain.md §5.4): the gRPC face of the live preview.
// Marshalling only; the session manager renders. Status codes follow the
// media tier (AR-7): NOT_FOUND when the file cannot be decoded for preview,
// INVALID_ARGUMENT for a document the engine refuses.

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include "core/grpc_server/grpc_service_common.hpp"
#include "adjustments/preview_session.hpp"

namespace MediaDedup {
namespace Core {

class PreviewServiceImpl final : public vurio::dedup::PreviewService::Service {
public:
    PreviewServiceImpl() = default;

    grpc::Status RenderPreview(grpc::ServerContext*, const vurio::dedup::RenderPreviewRequest* request,
                               vurio::dedup::PreviewFrame* reply) override {
        using Outcome = MediaDedup::Adjustments::PreviewSessionManager::Outcome;
        MediaDedup::Adjustments::PreviewRequest req;
        req.document_json = request->document_json();
        req.max_side = request->max_side();
        req.quality = request->quality();
        req.truncate_at_node_id = request->truncate_at_node_id();
        req.before = request->before();
        req.solo_lane_id = request->solo_lane_id();
        req.overlay_lane_id = request->overlay_lane_id();
        req.focus_lane_id = request->focus_lane_id();
        // PIPE-OPT-1: a client on this machine takes the frame as raw
        // pixels in shared memory: no JPEG is encoded, sent or decoded.
        req.raw_pixels = request->accept_shared_frame();
        auto response = MediaDedup::Adjustments::PreviewSessionManager::instance().render(request->file_path(), req);
        reply->set_seq(request->seq());
        switch (response.outcome) {
            case Outcome::Ok: break;
            case Outcome::Invalid: return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, response.error);
            case Outcome::NotFound: return grpc::Status(grpc::StatusCode::NOT_FOUND, response.error);
            case Outcome::Internal: return grpc::Status(grpc::StatusCode::INTERNAL, response.error);
        }
        const auto& r = response.result;
        if (!r.bgrx8.empty()) {
            std::string name;
            if (MediaDedup::Adjustments::SharedFrames::instance().publish(r.bgrx8, name)) {
                auto* shared = reply->mutable_shared();
                shared->set_name(name);
                shared->set_bytes_per_row(r.bgrx8.cols * 4);
                shared->set_byte_count(static_cast<int64_t>(r.bgrx8.cols) * 4 * r.bgrx8.rows);
                shared->set_pixel_format("bgrx8");
            } else {
                // Shared memory is not to be had: the JPEG after all.
                std::vector<uint8_t> jpeg;
                cv::Mat bgr;
                cv::cvtColor(r.bgrx8, bgr, cv::COLOR_BGRA2BGR);
                cv::imencode(".jpg", bgr, jpeg, {cv::IMWRITE_JPEG_QUALITY, req.quality > 0 ? req.quality : 85});
                reply->set_jpeg(jpeg.data(), jpeg.size());
            }
        } else {
            reply->set_jpeg(r.jpeg.data(), r.jpeg.size());
        }
        reply->set_width(r.width);
        reply->set_height(r.height);
        reply->set_render_ms(r.render_ms);
        reply->set_base_width(static_cast<int>(std::lround(r.base_full.width)));
        reply->set_base_height(static_cast<int>(std::lround(r.base_full.height)));
        reply->set_display_width(static_cast<int>(std::lround(r.display_full.width)));
        reply->set_display_height(static_cast<int>(std::lround(r.display_full.height)));
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                reply->add_base_to_canvas(r.base_to_canvas(i, j));
        for (const auto& lane : r.pending_lanes)
            reply->add_pending_lane_ids(lane);
        for (const auto& stage : r.timings.stages) {
            auto* s = reply->add_stages();
            s->set_name(stage.name);
            s->set_ms(static_cast<float>(stage.ms));
            s->set_depth(stage.depth);
        }
        return grpc::Status::OK;
    }

    grpc::Status PickParams(grpc::ServerContext*, const vurio::dedup::PickParamsRequest* request,
                            vurio::dedup::PickParamsResponse* reply) override {
        using Outcome = MediaDedup::Adjustments::PreviewSessionManager::Outcome;
        auto response = MediaDedup::Adjustments::PreviewSessionManager::instance().pick(
            request->file_path(), request->document_json(), request->node_id(), request->x(), request->y());
        switch (response.outcome) {
            case Outcome::Ok: break;
            case Outcome::Invalid: return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, response.error);
            case Outcome::NotFound: return grpc::Status(grpc::StatusCode::NOT_FOUND, response.error);
            case Outcome::Internal: return grpc::Status(grpc::StatusCode::INTERNAL, response.error);
        }
        for (const auto& v : response.values) (*reply->mutable_values())[v.first] = v.second;
        reply->set_note(response.note);
        return grpc::Status::OK;
    }

    grpc::Status ReleasePreview(grpc::ServerContext*, const vurio::dedup::AdjustmentsFileRequest* request,
                                vurio::dedup::Empty*) override {
        MediaDedup::Adjustments::PreviewSessionManager::instance().release(request->file_path());
        return grpc::Status::OK;
    }
};

} // namespace Core
} // namespace MediaDedup
