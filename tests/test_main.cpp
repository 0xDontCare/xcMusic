#include "test_helpers.hpp"

#include "autodj/indexer.hpp"
#include "autodj/planner.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "ui/ui_state.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

struct SuiteEntry {
    const char* name;
    int (*fn)();
};

static const SuiteEntry kSuites[] = {
    {"db_library", xcm::test::run_suite_db_library},
    {"audio_dsp",  xcm::test::run_suite_audio_dsp},
    {"autodj",     xcm::test::run_suite_autodj},
    {"replaygain", xcm::test::run_suite_replaygain},
    {"ui_themes",  xcm::test::run_suite_ui_themes},
    {"mpris",      xcm::test::run_suite_mpris},
    {"lan_mesh",   xcm::test::run_suite_lan_mesh},
    {"live_radio", xcm::test::run_suite_live_radio}
};

int run_library_diagnostics(const std::string& folder_path) {
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) return 1;
    xcm::LibraryScanner scanner;
    scanner.scan_directories_sync(db, {folder_path});
    xcm::MirIndexer indexer;
    indexer.analyze_pending_sync(db, true);

    auto tracks = db.load_all_tracks();
    auto analyses = db.load_all_mir_analyses();
    std::printf("=== MIR Diagnostics for %zu tracks ===\n", tracks.size());
    for (const auto& t : tracks) {
        const xcm::MirTrackAnalysis* ma = nullptr;
        for (const auto& a : analyses) {
            if (a.track_id == t.track_id) { ma = &a; break; }
        }
        std::printf("Track: [%s] %s - %s (%.1fs)\n",
                    t.album.c_str(), t.artist.c_str(), t.title.c_str(), t.duration_sec);
        std::printf("  BPM: %.1f | Key: %s (%u) | Energy: %.3f | Vocal: %.3f | Beats: %u | Cues: %zu\n",
                    t.nominal_bpm, xcm::UiState::camelot_key_name(t.camelot_key), t.camelot_key,
                    t.global_energy, t.vocal_activity, t.num_beats, ma ? ma->cues.size() : 0);
        if (ma) {
            for (size_t c = 0; c < ma->cues.size(); ++c) {
                const auto& cue = ma->cues[c];
                std::printf("    Cue %2zu: %-5s @ %6.2fs (rel=%.2f, rem=%.1fs) | %2uB | Key=%s | Voc=%.2f | RMS(L/M/H)=%.3f/%.3f/%.3f\n",
                            c, xcm::AutoDjPlanner::section_type_name(cue.type),
                            cue.timestamp_sec,
                            cue.timestamp_sec / std::max(1.0, t.duration_sec),
                            t.duration_sec - cue.timestamp_sec,
                            cue.phrase_length_bars,
                            xcm::UiState::camelot_key_name(cue.camelot_key),
                            cue.vocal_activity,
                            cue.rms_low, cue.rms_mid, cue.rms_high);
            }
        }
    }

    xcm::AutoDjPlanner planner;
    planner.rebuild_graph_from_db(db);
    if (!tracks.empty()) {
        std::printf("\n=== Sample Transition Sequence ===\n");
        uint64_t cur_id = tracks[0].track_id;
        for (size_t step = 0; step < std::min<size_t>(10, tracks.size()); ++step) {
            auto plan = planner.plan_next_transition(cur_id, true, true);
            if (!plan.valid) break;
            const auto* na = planner.find_node(plan.command.outgoing_track_id);
            const auto* nb = planner.find_node(plan.command.incoming_track_id);
            std::printf("Step %zu: %s (%.1f BPM, out=%.1fs / %.1fs, rem=%.1fs) -> %s (%.1f BPM, in=%.1fs) | %s (%uB, shift=%+d, J=%.3f)\n",
                        step + 1,
                        na ? na->title.c_str() : "?", na ? na->nominal_bpm : 0.0f,
                        plan.command.out_cue.timestamp_sec, na ? na->duration_sec : 0.0,
                        (na ? na->duration_sec : 0.0) - plan.command.out_cue.timestamp_sec,
                        nb ? nb->title.c_str() : "?", nb ? nb->nominal_bpm : 0.0f,
                        plan.command.in_cue.timestamp_sec,
                        xcm::AutoDjPlanner::template_short_name(plan.command.template_id),
                        plan.command.overlap_bars, plan.command.semitone_shift, plan.command.edge_cost);
            cur_id = plan.command.incoming_track_id;
        }
    }
    return 0;
}

void print_usage(const char* argv0) {
    std::printf("Usage: %s [--suite <name>] [--diagnose-library <folder>] [--list]\n", argv0);
    std::printf("Available suites:\n");
    for (const auto& s : kSuites) {
        std::printf("  - %s\n", s.name);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 1) {
        std::printf("[xcMusic_tests] Running all %zu test suites...\n",
                    sizeof(kSuites) / sizeof(kSuites[0]));
        for (const auto& s : kSuites) {
            std::printf("[suite:%s] Running...\n", s.name);
            int rc = s.fn();
            if (rc != 0) {
                std::fprintf(stderr, "[suite:%s] FAILED (rc=%d)\n", s.name, rc);
                return rc;
            }
            std::printf("[suite:%s] PASSED\n", s.name);
        }
        std::printf("[xcMusic_tests] All test suites verified successfully.\n");
        return 0;
    }

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (std::strcmp(argv[i], "--list") == 0) {
            for (const auto& s : kSuites) {
                std::printf("%s\n", s.name);
            }
            return 0;
        }
        if (std::strcmp(argv[i], "--diagnose-library") == 0 && i + 1 < argc) {
            return run_library_diagnostics(argv[i + 1]);
        }
        if (std::strcmp(argv[i], "--suite") == 0 && i + 1 < argc) {
            const char* target = argv[i + 1];
            for (const auto& s : kSuites) {
                if (std::strcmp(s.name, target) == 0) {
                    int rc = s.fn();
                    if (rc != 0) {
                        std::fprintf(stderr, "[suite:%s] FAILED (rc=%d)\n", s.name, rc);
                    } else {
                        std::printf("[suite:%s] PASSED\n", s.name);
                    }
                    return rc;
                }
            }
            std::fprintf(stderr, "[xcMusic_tests] Unknown suite: %s\n", target);
            print_usage(argv[0]);
            return 2;
        }
    }

    print_usage(argv[0]);
    return 2;
}
