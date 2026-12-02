#include "ui/ui_async_worker.hpp"
#include "audio/audio_engine.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "net/lan_service.hpp"

#include <algorithm>

namespace xcm {

namespace {

bool extract_cover_local_or_lan(const std::string& filepath,
                                int max_dim,
                                CoverArtDecoded& out,
                                bool resolve_art_uri,
                                net::LanMeshService* lan_svc) {
    std::string peer_uuid;
    uint64_t remote_tid = 0;
    if (DatabaseManager::parse_remote_stream_uri(filepath, peer_uuid, remote_tid)) {
        if (!lan_svc) return false;
        std::vector<uint8_t> raw_bytes;
        std::string mime;
        if (!lan_svc->fetch_peer_artwork(peer_uuid, remote_tid, raw_bytes, &mime) || raw_bytes.empty()) {
            return false;
        }
        return LibraryScanner::decode_cover_art_from_memory(
            raw_bytes.data(), raw_bytes.size(), max_dim,
            CoverArtSource::Embedded, "LAN Peer Artwork", out, resolve_art_uri);
    }
    return LibraryScanner::extract_cover_art(filepath, max_dim, out, resolve_art_uri);
}

} // namespace

UiAsyncWorker::~UiAsyncWorker() {
    stop();
}

void UiAsyncWorker::ensure_started_unlocked() {
    if (!worker_thread_.joinable()) {
        stop_requested_ = false;
        worker_thread_ = std::thread(&UiAsyncWorker::worker_loop, this);
    }
}

void UiAsyncWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_ = true;
        pending_active_cover_.reset();
        pending_editor_cover_.reset();
        pending_viewer_cover_.reset();
        pending_preload_next_.reset();
        pending_autodj_plan_.reset();
        completed_active_cover_.reset();
        completed_editor_cover_.reset();
        completed_viewer_cover_.reset();
        completed_preload_next_.reset();
        completed_autodj_plan_.reset();
        ++active_cover_gen_;
        ++editor_cover_gen_;
        ++viewer_cover_gen_;
        ++preload_next_gen_;
        ++autodj_plan_gen_;
    }
    cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_ = false;
        busy_ = false;
    }
    idle_cv_.notify_all();
}

void UiAsyncWorker::wait_idle() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_cv_.wait(lock, [this]() {
        return !busy_ &&
               !pending_active_cover_.has_value() &&
               !pending_editor_cover_.has_value() &&
               !pending_viewer_cover_.has_value() &&
               !pending_preload_next_.has_value() &&
               !pending_autodj_plan_.has_value();
    });
}

uint64_t UiAsyncWorker::enqueue_active_cover(const std::string& filepath) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_started_unlocked();
    const uint64_t gen = ++active_cover_gen_;
    pending_active_cover_ = CoverRequest{gen, filepath, 256};
    completed_active_cover_.reset();
    cv_.notify_one();
    return gen;
}

void UiAsyncWorker::cancel_active_cover() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++active_cover_gen_;
    pending_active_cover_.reset();
    completed_active_cover_.reset();
}

std::optional<AsyncCoverResult> UiAsyncWorker::take_active_cover_result() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!completed_active_cover_.has_value()) {
        return std::nullopt;
    }
    auto res = std::move(*completed_active_cover_);
    completed_active_cover_.reset();
    if (res.gen != active_cover_gen_) {
        return std::nullopt;
    }
    return res;
}

uint64_t UiAsyncWorker::enqueue_editor_cover(const std::string& filepath) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_started_unlocked();
    const uint64_t gen = ++editor_cover_gen_;
    pending_editor_cover_ = CoverRequest{gen, filepath, 256};
    completed_editor_cover_.reset();
    cv_.notify_one();
    return gen;
}

void UiAsyncWorker::cancel_editor_cover() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++editor_cover_gen_;
    pending_editor_cover_.reset();
    completed_editor_cover_.reset();
}

std::optional<AsyncCoverResult> UiAsyncWorker::take_editor_cover_result() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!completed_editor_cover_.has_value()) {
        return std::nullopt;
    }
    auto res = std::move(*completed_editor_cover_);
    completed_editor_cover_.reset();
    if (res.gen != editor_cover_gen_) {
        return std::nullopt;
    }
    return res;
}

uint64_t UiAsyncWorker::enqueue_viewer_cover(const std::string& filepath, int max_dim) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_started_unlocked();
    const uint64_t gen = ++viewer_cover_gen_;
    pending_viewer_cover_ = CoverRequest{gen, filepath, max_dim > 0 ? max_dim : 1600};
    completed_viewer_cover_.reset();
    cv_.notify_one();
    return gen;
}

void UiAsyncWorker::cancel_viewer_cover() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++viewer_cover_gen_;
    pending_viewer_cover_.reset();
    completed_viewer_cover_.reset();
}

std::optional<AsyncCoverResult> UiAsyncWorker::take_viewer_cover_result() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!completed_viewer_cover_.has_value()) {
        return std::nullopt;
    }
    auto res = std::move(*completed_viewer_cover_);
    completed_viewer_cover_.reset();
    if (res.gen != viewer_cover_gen_) {
        return std::nullopt;
    }
    return res;
}

uint64_t UiAsyncWorker::enqueue_preload_next(AudioEngine* engine,
                                             int target_qpos,
                                             const std::string& filepath,
                                             float replaygain_db,
                                             double duration_hint_sec,
                                             std::vector<std::string> fallback_filepaths) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_started_unlocked();
    const uint64_t gen = ++preload_next_gen_;
    PreloadNextRequest req{};
    req.gen                = gen;
    req.engine             = engine;
    req.target_qpos        = target_qpos;
    req.filepath           = filepath;
    req.replaygain_db      = replaygain_db;
    req.duration_hint_sec  = duration_hint_sec;
    req.fallback_filepaths = std::move(fallback_filepaths);
    pending_preload_next_  = std::move(req);
    completed_preload_next_.reset();
    cv_.notify_one();
    return gen;
}

void UiAsyncWorker::cancel_preload_next() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++preload_next_gen_;
    pending_preload_next_.reset();
    completed_preload_next_.reset();
}

std::optional<AsyncPreloadNextResult> UiAsyncWorker::take_preload_next_result() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!completed_preload_next_.has_value()) {
        return std::nullopt;
    }
    auto res = std::move(*completed_preload_next_);
    completed_preload_next_.reset();
    if (res.gen != preload_next_gen_) {
        return std::nullopt;
    }
    return res;
}

uint64_t UiAsyncWorker::enqueue_autodj_plan(AsyncAutoDjPlanRequest req) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_started_unlocked();
    const uint64_t gen = ++autodj_plan_gen_;
    req.gen = gen;
    pending_autodj_plan_ = std::move(req);
    completed_autodj_plan_.reset();
    cv_.notify_one();
    return gen;
}

void UiAsyncWorker::cancel_autodj_plan() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++autodj_plan_gen_;
    pending_autodj_plan_.reset();
    completed_autodj_plan_.reset();
}

std::optional<AsyncAutoDjPlanResult> UiAsyncWorker::take_autodj_plan_result() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!completed_autodj_plan_.has_value()) {
        return std::nullopt;
    }
    auto res = std::move(*completed_autodj_plan_);
    completed_autodj_plan_.reset();
    if (res.gen != autodj_plan_gen_) {
        return std::nullopt;
    }
    return res;
}

uint64_t UiAsyncWorker::active_cover_gen() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_cover_gen_;
}

uint64_t UiAsyncWorker::editor_cover_gen() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return editor_cover_gen_;
}

uint64_t UiAsyncWorker::viewer_cover_gen() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return viewer_cover_gen_;
}

uint64_t UiAsyncWorker::preload_next_gen() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return preload_next_gen_;
}

uint64_t UiAsyncWorker::autodj_plan_gen() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return autodj_plan_gen_;
}

bool UiAsyncWorker::is_busy() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return busy_ ||
           pending_active_cover_.has_value() ||
           pending_editor_cover_.has_value() ||
           pending_viewer_cover_.has_value() ||
           pending_preload_next_.has_value() ||
           pending_autodj_plan_.has_value();
}

void UiAsyncWorker::worker_loop() {
    while (true) {
        std::optional<CoverRequest>           cov_req;
        std::optional<CoverRequest>           ed_req;
        std::optional<CoverRequest>           view_req;
        std::optional<PreloadNextRequest>     pre_req;
        std::optional<AsyncAutoDjPlanRequest> adj_req;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() {
                return stop_requested_ ||
                       pending_preload_next_.has_value() ||
                       pending_autodj_plan_.has_value() ||
                       pending_viewer_cover_.has_value() ||
                       pending_active_cover_.has_value() ||
                       pending_editor_cover_.has_value();
            });
            if (stop_requested_) {
                busy_ = false;
                idle_cv_.notify_all();
                return;
            }
            busy_ = true;
            // Prioritize audio continuity tasks (next-track preload & AutoDJ plan) ahead of artwork
            if (pending_preload_next_.has_value()) {
                pre_req = std::move(*pending_preload_next_);
                pending_preload_next_.reset();
            } else if (pending_autodj_plan_.has_value()) {
                adj_req = std::move(*pending_autodj_plan_);
                pending_autodj_plan_.reset();
            } else if (pending_viewer_cover_.has_value()) {
                view_req = std::move(*pending_viewer_cover_);
                pending_viewer_cover_.reset();
            } else if (pending_active_cover_.has_value()) {
                cov_req = std::move(*pending_active_cover_);
                pending_active_cover_.reset();
            } else if (pending_editor_cover_.has_value()) {
                ed_req = std::move(*pending_editor_cover_);
                pending_editor_cover_.reset();
            }
        }

        if (pre_req.has_value()) {
            AsyncPreloadNextResult out{};
            out.gen         = pre_req->gen;
            out.target_qpos = pre_req->target_qpos;
            out.filepath    = pre_req->filepath;
            bool still_fresh_before = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                still_fresh_before = (!stop_requested_ && out.gen == preload_next_gen_);
            }
            if (still_fresh_before && pre_req->engine && !pre_req->filepath.empty()) {
                out.ok = pre_req->engine->preload_next_queue_track(
                    pre_req->filepath, pre_req->replaygain_db, pre_req->duration_hint_sec);
                if (!out.ok && !pre_req->fallback_filepaths.empty()) {
                    for (const std::string& fb : pre_req->fallback_filepaths) {
                        if (fb.empty() || fb == pre_req->filepath) continue;
                        if (pre_req->engine->preload_next_queue_track(
                                fb, pre_req->replaygain_db, pre_req->duration_hint_sec)) {
                            out.ok          = true;
                            out.failed_over = true;
                            out.filepath    = fb;
                            break;
                        }
                    }
                }
            }
            bool should_clear_stale = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!stop_requested_ && out.gen == preload_next_gen_) {
                    completed_preload_next_ = std::move(out);
                } else if (out.ok && pre_req->engine && !pending_preload_next_.has_value()) {
                    should_clear_stale = true;
                }
            }
            if (should_clear_stale && !pre_req->engine->is_standard_crossfade_active()) {
                pre_req->engine->clear_next_queue_track();
            }
        } else if (adj_req.has_value()) {
            AsyncAutoDjPlanResult out{};
            out.gen         = adj_req->gen;
            out.deck_a_tid  = adj_req->deck_a_tid;
            out.commit_step = adj_req->commit_step;
            out.plan        = adj_req->planner_snapshot.plan_next_transition(
                adj_req->deck_a_tid, adj_req->commit_step, adj_req->deterministic_preview);
            out.next_prng_state = adj_req->planner_snapshot.prng_state();

            if (out.plan.valid && adj_req->preload_deck_b && adj_req->engine) {
                const uint64_t next_b_id = out.plan.command.incoming_track_id;
                const PlannerTrackNode* pn_b = adj_req->planner_snapshot.find_node(next_b_id);
                if (pn_b && !pn_b->filepath.empty()) {
                    // Check if still current generation before opening file on AudioEngine
                    bool still_fresh = false;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        still_fresh = (!stop_requested_ && out.gen == autodj_plan_gen_);
                    }
                    if (still_fresh) {
                        if (adj_req->already_loaded_b_id == next_b_id) {
                            out.deck_b_loaded     = true;
                            out.loaded_deck_b_id  = next_b_id;
                            out.loaded_deck_b_uri = pn_b->filepath;
                        } else {
                            // Pre-stage Deck B at exact in_cue (and full T2 loop window) outside deck_mutex_
                            const double prestage_sec = std::max(0.0, out.plan.command.in_cue.timestamp_sec);
                            double prestage_win = 6.0;
                            if (out.plan.command.template_id == TRANS_T2_INTRO_BEAT_LOOP_ROLL) {
                                const double b_beat = 60.0 / std::clamp<double>(pn_b->nominal_bpm, 60.0, 200.0);
                                const uint32_t bars = (out.plan.command.in_cue.phrase_length_bars >= 4) ? 4U : 2U;
                                prestage_win = std::clamp(static_cast<double>(bars * 4U) * b_beat + 4.0, 6.0, 12.0);
                            }

                            std::vector<std::string> candidates;
                            candidates.push_back(pn_b->filepath);
                            if (auto fit = adj_req->track_fallback_uris.find(next_b_id);
                                fit != adj_req->track_fallback_uris.end()) {
                                for (const std::string& fb : fit->second) {
                                    if (!fb.empty() && fb != pn_b->filepath) {
                                        candidates.push_back(fb);
                                    }
                                }
                            }

                            bool loaded_ok = false;
                            for (size_t ci = 0; ci < candidates.size(); ++ci) {
                                if (adj_req->engine->load_deck_b(
                                        candidates[ci], pn_b->nominal_bpm,
                                        pn_b->global_camelot_key, pn_b->duration_sec,
                                        prestage_sec, prestage_win)) {
                                    float rg_db = 0.0f;
                                    if (auto it = adj_req->track_rg_db_map.find(next_b_id);
                                        it != adj_req->track_rg_db_map.end()) {
                                        rg_db = it->second;
                                    }
                                    adj_req->engine->set_deck_b_replaygain_db(rg_db);
                                    adj_req->engine->set_deck_b_beat_grid(
                                        pn_b->nominal_bpm, pn_b->beat_timestamps, pn_b->is_downbeat);
                                    out.deck_b_loaded      = true;
                                    out.deck_b_failed_over = (ci > 0);
                                    out.loaded_deck_b_id   = next_b_id;
                                    out.loaded_deck_b_uri  = candidates[ci];
                                    loaded_ok              = true;
                                    break;
                                }
                            }
                            if (!loaded_ok) {
                                out.deck_b_load_failed = true;
                            }
                        }
                    }
                }
            }

            std::lock_guard<std::mutex> lock(mutex_);
            if (!stop_requested_ && out.gen == autodj_plan_gen_) {
                completed_autodj_plan_ = std::move(out);
            }
        } else if (view_req.has_value()) {
            AsyncCoverResult out{};
            out.gen = view_req->gen;
            if (!view_req->filepath.empty()) {
                CoverArtDecoded dec{};
                if (extract_cover_local_or_lan(view_req->filepath, view_req->max_dim, dec, false,
                                               lan_service_.load(std::memory_order_acquire))) {
                    out.ok              = true;
                    out.width           = dec.width;
                    out.height          = dec.height;
                    out.original_width  = dec.original_width;
                    out.original_height = dec.original_height;
                    out.source          = dec.source;
                    out.source_label    = std::move(dec.source_label);
                    out.rgba            = std::move(dec.rgba);
                }
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (!stop_requested_ && out.gen == viewer_cover_gen_) {
                completed_viewer_cover_ = std::move(out);
            }
        } else if (cov_req.has_value()) {
            AsyncCoverResult out{};
            out.gen = cov_req->gen;
            if (!cov_req->filepath.empty()) {
                CoverArtDecoded dec{};
                if (extract_cover_local_or_lan(cov_req->filepath, cov_req->max_dim, dec, true,
                                               lan_service_.load(std::memory_order_acquire))) {
                    out.ok              = true;
                    out.width           = dec.width;
                    out.height          = dec.height;
                    out.original_width  = dec.original_width;
                    out.original_height = dec.original_height;
                    out.source          = dec.source;
                    out.source_label    = std::move(dec.source_label);
                    out.rgba            = std::move(dec.rgba);
                    out.uri             = std::move(dec.art_uri);
                }
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (!stop_requested_ && out.gen == active_cover_gen_) {
                completed_active_cover_ = std::move(out);
            }
        } else if (ed_req.has_value()) {
            AsyncCoverResult out{};
            out.gen = ed_req->gen;
            if (!ed_req->filepath.empty()) {
                CoverArtDecoded dec{};
                if (extract_cover_local_or_lan(ed_req->filepath, ed_req->max_dim, dec, false,
                                               lan_service_.load(std::memory_order_acquire))) {
                    out.ok              = true;
                    out.width           = dec.width;
                    out.height          = dec.height;
                    out.original_width  = dec.original_width;
                    out.original_height = dec.original_height;
                    out.source          = dec.source;
                    out.source_label    = std::move(dec.source_label);
                    out.rgba            = std::move(dec.rgba);
                }
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (!stop_requested_ && out.gen == editor_cover_gen_) {
                completed_editor_cover_ = std::move(out);
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            if (!pending_active_cover_.has_value() &&
                !pending_editor_cover_.has_value() &&
                !pending_viewer_cover_.has_value() &&
                !pending_preload_next_.has_value() &&
                !pending_autodj_plan_.has_value()) {
                idle_cv_.notify_all();
            }
        }
    }
}

} // namespace xcm
