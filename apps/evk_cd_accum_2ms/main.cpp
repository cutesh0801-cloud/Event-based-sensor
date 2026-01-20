#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <metavision/sdk/base/events/event_cd.h>
#include <metavision/sdk/base/utils/log.h>
#include <metavision/sdk/stream/camera.h>

#ifdef HAVE_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace {
struct Options {
    Metavision::timestamp accum_us = 2000;
    bool show                      = true;
    std::string save_dir;
    std::uint64_t max_frames = 0;
    std::string input_file;
    std::size_t max_print_events = 2000;
    bool show_help                = false;
};

void print_usage(const char *program) {
    std::cout << "Usage: " << program << " [options]\n\n"
              << "Options:\n"
              << "  --accum_us <us>          Accumulation window in microseconds (default: 2000)\n"
              << "  --show <0|1>             Show accumulation frame (default: 1, requires OpenCV)\n"
              << "  --save_dir <path>        Save PNG frames to directory (default: disabled)\n"
              << "  --max_frames <N>         Stop after N frames (default: 0 = infinite)\n"
              << "  --input_file <path>      RAW/EVT input file (default: live camera)\n"
              << "  --max_print_events <N>   Max events to print per frame (default: 2000)\n"
              << "  --help                   Show this message\n";
}

bool parse_options(int argc, char **argv, Options &opts) {
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--help") {
            opts.show_help = true;
            return true;
        } else if (arg == "--accum_us" && i + 1 < argc) {
            opts.accum_us = static_cast<Metavision::timestamp>(std::stoll(argv[++i]));
        } else if (arg == "--show" && i + 1 < argc) {
            opts.show = std::stoi(argv[++i]) != 0;
        } else if (arg == "--save_dir" && i + 1 < argc) {
            opts.save_dir = argv[++i];
        } else if (arg == "--max_frames" && i + 1 < argc) {
            opts.max_frames = static_cast<std::uint64_t>(std::stoull(argv[++i]));
        } else if (arg == "--input_file" && i + 1 < argc) {
            opts.input_file = argv[++i];
        } else if (arg == "--max_print_events" && i + 1 < argc) {
            opts.max_print_events = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else {
            MV_LOG_ERROR() << "Unknown or incomplete option: " << arg;
            return false;
        }
    }
    if (opts.accum_us <= 0) {
        MV_LOG_ERROR() << "--accum_us must be positive.";
        return false;
    }
    return true;
}

#ifdef HAVE_OPENCV
cv::Mat build_accumulation_frame(const std::vector<int32_t> &accum, int width, int height) {
    cv::Mat frame(height, width, CV_8UC1);
    auto *dst = frame.ptr<std::uint8_t>(0);
    const int32_t max_abs = 127;
    for (std::size_t idx = 0; idx < accum.size(); ++idx) {
        int32_t val = std::clamp(accum[idx], -max_abs, max_abs);
        dst[idx]    = static_cast<std::uint8_t>(128 + val);
    }
    return frame;
}
#endif

void reset_accumulation(std::vector<int32_t> &accum) {
    std::fill(accum.begin(), accum.end(), 0);
}
} // namespace

int main(int argc, char **argv) {
    Options opts;
    if (!parse_options(argc, argv, opts)) {
        print_usage(argv[0]);
        return 1;
    }
    if (opts.show_help) {
        print_usage(argv[0]);
        return 0;
    }

#ifndef HAVE_OPENCV
    if (opts.show || !opts.save_dir.empty()) {
        MV_LOG_WARNING() << "OpenCV not found: disabling --show and --save_dir.";
        opts.show = false;
        opts.save_dir.clear();
    }
#endif

    if (!opts.save_dir.empty()) {
        std::filesystem::create_directories(opts.save_dir);
    }

    Metavision::Camera camera;
    try {
        if (!opts.input_file.empty()) {
            camera = Metavision::Camera::from_file(opts.input_file,
                                                   Metavision::FileConfigHints().real_time_playback(true));
        } else {
            camera = Metavision::Camera::from_first_available();
        }
    } catch (const Metavision::CameraException &e) {
        MV_LOG_ERROR() << e.what();
        return 2;
    }

    const int width  = camera.geometry().get_width();
    const int height = camera.geometry().get_height();

    std::vector<int32_t> accumulation(static_cast<std::size_t>(width * height), 0);
    std::mutex queue_mutex;
    std::deque<Metavision::EventCD> event_queue;

    camera.cd().add_callback([&](const Metavision::EventCD *begin, const Metavision::EventCD *end) {
        std::lock_guard<std::mutex> lock(queue_mutex);
        event_queue.insert(event_queue.end(), begin, end);
    });

#ifdef HAVE_OPENCV
    const std::string window_name = "evk_cd_accum_2ms";
    if (opts.show) {
        cv::namedWindow(window_name, cv::WINDOW_NORMAL);
        cv::resizeWindow(window_name, width, height);
    }
#endif

    std::vector<Metavision::EventCD> pending_events;
    pending_events.reserve(100000);
    std::size_t pending_index = 0;

    bool has_frame_start = false;
    Metavision::timestamp frame_start_ts = 0;
    std::uint64_t frame_index            = 0;
    bool stop_requested                  = false;

    auto process_frame = [&](const std::vector<Metavision::EventCD> &frame_events, Metavision::timestamp t0,
                             Metavision::timestamp t1) {
        std::cout << "frame=" << frame_index << " t0=" << t0 << " t1=" << t1
                  << " n_events=" << frame_events.size() << "\n";
        const std::size_t to_print = std::min(frame_events.size(), opts.max_print_events);
        for (std::size_t i = 0; i < to_print; ++i) {
            const auto &ev = frame_events[i];
            std::cout << "t=" << ev.t << " x=" << ev.x << " y=" << ev.y << " p=" << ev.p << "\n";
        }
        if (frame_events.size() > to_print) {
            std::cout << "... truncated " << (frame_events.size() - to_print) << " events\n";
        }

#ifdef HAVE_OPENCV
        if (opts.show || !opts.save_dir.empty()) {
            cv::Mat frame = build_accumulation_frame(accumulation, width, height);
            if (opts.show) {
                cv::imshow(window_name, frame);
                cv::waitKey(1);
            }
            if (!opts.save_dir.empty()) {
                std::ostringstream filename;
                filename << "frame_" << std::setw(6) << std::setfill('0') << frame_index << ".png";
                std::filesystem::path out_path = std::filesystem::path(opts.save_dir) / filename.str();
                cv::imwrite(out_path.string(), frame);
            }
        }
#endif
        reset_accumulation(accumulation);
        ++frame_index;
        if (opts.max_frames > 0 && frame_index >= opts.max_frames) {
            stop_requested = true;
        }
    };

    camera.start();

    std::vector<Metavision::EventCD> current_frame_events;
    current_frame_events.reserve(100000);

    while (camera.is_running() && !stop_requested) {
        std::vector<Metavision::EventCD> new_events;
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            if (!event_queue.empty()) {
                new_events.assign(event_queue.begin(), event_queue.end());
                event_queue.clear();
            }
        }
        if (!new_events.empty()) {
            pending_events.insert(pending_events.end(), new_events.begin(), new_events.end());
        }

        if (!has_frame_start && pending_index < pending_events.size()) {
            frame_start_ts = pending_events[pending_index].t;
            has_frame_start = true;
        }

        while (has_frame_start) {
            const Metavision::timestamp frame_end_ts = frame_start_ts + opts.accum_us;
            if (pending_index >= pending_events.size()) {
                break;
            }
            if (pending_events[pending_index].t >= frame_end_ts) {
                current_frame_events.clear();
                process_frame(current_frame_events, frame_start_ts, frame_end_ts);
                frame_start_ts = frame_end_ts;
                if (stop_requested) {
                    break;
                }
                continue;
            }

            current_frame_events.clear();
            while (pending_index < pending_events.size() && pending_events[pending_index].t < frame_end_ts) {
                const auto &ev = pending_events[pending_index];
                const std::size_t idx = static_cast<std::size_t>(ev.y) * static_cast<std::size_t>(width) +
                                        static_cast<std::size_t>(ev.x);
                if (idx < accumulation.size()) {
                    accumulation[idx] += (ev.p ? 1 : -1);
                }
                current_frame_events.push_back(ev);
                ++pending_index;
            }
            process_frame(current_frame_events, frame_start_ts, frame_end_ts);
            frame_start_ts = frame_end_ts;
            if (stop_requested) {
                break;
            }
        }

        if (pending_index > 0 && pending_index >= pending_events.size()) {
            pending_events.clear();
            pending_index = 0;
        } else if (pending_index > 10000) {
            pending_events.erase(pending_events.begin(), pending_events.begin() +
                                                         static_cast<std::ptrdiff_t>(pending_index));
            pending_index = 0;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    camera.stop();

    if (has_frame_start && pending_index < pending_events.size() && !stop_requested) {
        const Metavision::timestamp frame_end_ts = frame_start_ts + opts.accum_us;
        current_frame_events.clear();
        while (pending_index < pending_events.size() && pending_events[pending_index].t < frame_end_ts) {
            const auto &ev = pending_events[pending_index];
            const std::size_t idx = static_cast<std::size_t>(ev.y) * static_cast<std::size_t>(width) +
                                    static_cast<std::size_t>(ev.x);
            if (idx < accumulation.size()) {
                accumulation[idx] += (ev.p ? 1 : -1);
            }
            current_frame_events.push_back(ev);
            ++pending_index;
        }
        process_frame(current_frame_events, frame_start_ts, frame_end_ts);
    }

#ifdef HAVE_OPENCV
    if (opts.show) {
        cv::destroyAllWindows();
    }
#endif

    return 0;
}