#pragma once

#include "autodj/planner.hpp"
#include "db/library_scanner.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace xcm {

class AudioEngine;
namespace net { class LanMeshService; }

struct AsyncCoverResult {
    uint64_t             gen             = 0;
    bool                 ok              = false;
    int                  width           = 0;
    int                  height          = 0;
    int                  original_width  = 0;
    int                  original_height = 0;
    CoverArtSource       source          = CoverArtSource::None;
    std::string          source_label;
    std::vector<uint8_t> rgba;
    std::string          uri;
};

struct AsyncPreloadNextResult {
    uint64_t    gen         = 0;
    bool        ok          = false;
    bool        failed_over = false;
    int         target_qpos = -1;
    std::string filepath;
};

struct AsyncAutoDjPlanRequest {
    uint64_t                                             gen                   = 0;
    AutoDjPlanner                                        planner_snapshot{};
    uint64_t                                             deck_a_tid            = 0;
    bool                                                 commit_step           = false;
    bool                                                 deterministic_preview = false;
    bool                                                 preload_deck_b        = false;
    uint64_t                                             already_loaded_b_id   = 0;
    AudioEngine*                                         engine                = nullptr;
    std::unordered_map<uint64_t, float>                  track_rg_db_map;
    std::unordered_map<uint64_t, std::vector<std::string>> track_fallback_uris;
};

struct AsyncAutoDjPlanResult {
    uint64_t             gen                = 0;
    uint64_t             deck_a_tid         = 0;
    bool                 commit_step        = false;
    TransitionPlanResult plan{};
    uint32_t             next_prng_state    = 0;
    bool                 deck_b_loaded      = false;
    bool                 deck_b_failed_over = false;
    bool                 deck_b_load_failed = false;
    uint64_t             loaded_deck_b_id   = 0;
    std::string          loaded_deck_b_uri;
};

/**
 * Single lightweight background worker offloading non-RT UI-thread stalls:
 *  - Active track & Metadata Editor cover art decoding (TagLib + stb_image)
 *  - Standard queue next-track preloading (AudioEngine::preload_next_queue_track)
 *  - AutoDJ Depth-3 Width-8 Beam Search planning & Deck B preloading
 *
 * Uses latest-wins slot coalescing per lane with monotonic generation tokens
 * so rapid user navigation never builds up stale backlog.
 */
class UiAsyncWorker {
public:
    UiAsyncWorker() = default;
    ~UiAsyncWorker();

    UiAsyncWorker(const UiAsyncWorker&) = delete;
    UiAsyncWorker& operator=(const UiAsyncWorker&) = delete;

    void stop();
    void wait_idle();
    void set_lan_service(net::LanMeshService* svc) noexcept {
        lan_service_.store(svc, std::memory_order_release);
    }

    uint64_t enqueue_active_cover(const std::string& filepath);
    void     cancel_active_cover();
    std::optional<AsyncCoverResult> take_active_cover_result();

    uint64_t enqueue_editor_cover(const std::string& filepath);
    void     cancel_editor_cover();
    std::optional<AsyncCoverResult> take_editor_cover_result();

    uint64_t enqueue_viewer_cover(const std::string& filepath, int max_dim = 1600);
    void     cancel_viewer_cover();
    std::optional<AsyncCoverResult> take_viewer_cover_result();

    uint64_t enqueue_preload_next(AudioEngine* engine,
                                  int target_qpos,
                                  const std::string& filepath,
                                  float replaygain_db,
                                  double duration_hint_sec = 0.0,
                                  std::vector<std::string> fallback_filepaths = {});
    void     cancel_preload_next();
    std::optional<AsyncPreloadNextResult> take_preload_next_result();

    uint64_t enqueue_autodj_plan(AsyncAutoDjPlanRequest req);
    void     cancel_autodj_plan();
    std::optional<AsyncAutoDjPlanResult> take_autodj_plan_result();

    uint64_t active_cover_gen() const noexcept;
    uint64_t editor_cover_gen() const noexcept;
    uint64_t viewer_cover_gen() const noexcept;
    uint64_t preload_next_gen() const noexcept;
    uint64_t autodj_plan_gen() const noexcept;

    bool is_busy() const noexcept;

private:
    struct CoverRequest {
        uint64_t    gen     = 0;
        std::string filepath;
        int         max_dim = 256;
    };

    struct PreloadNextRequest {
        uint64_t                 gen               = 0;
        AudioEngine*             engine            = nullptr;
        int                      target_qpos       = -1;
        std::string              filepath;
        float                    replaygain_db     = 0.0f;
        double                   duration_hint_sec = 0.0;
        std::vector<std::string> fallback_filepaths;
    };

    void ensure_started_unlocked();
    void worker_loop();

    mutable std::mutex      mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::thread             worker_thread_;
    bool                    stop_requested_ = false;
    bool                    busy_           = false;

    uint64_t active_cover_gen_ = 0;
    uint64_t editor_cover_gen_ = 0;
    uint64_t viewer_cover_gen_ = 0;
    uint64_t preload_next_gen_ = 0;
    uint64_t autodj_plan_gen_  = 0;

    std::optional<CoverRequest>           pending_active_cover_;
    std::optional<CoverRequest>           pending_editor_cover_;
    std::optional<CoverRequest>           pending_viewer_cover_;
    std::optional<PreloadNextRequest>     pending_preload_next_;
    std::optional<AsyncAutoDjPlanRequest> pending_autodj_plan_;

    std::optional<AsyncCoverResult>       completed_active_cover_;
    std::optional<AsyncCoverResult>       completed_editor_cover_;
    std::optional<AsyncCoverResult>       completed_viewer_cover_;
    std::optional<AsyncPreloadNextResult> completed_preload_next_;
    std::optional<AsyncAutoDjPlanResult>  completed_autodj_plan_;
    std::atomic<net::LanMeshService*>     lan_service_{nullptr};
};

} // namespace xcm
