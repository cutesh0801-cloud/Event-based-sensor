#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <metavision/sdk/base/events/event_cd.h>
#include <metavision/sdk/stream/camera.h>
#include <metavision/sdk/stream/camera_stream_slicer.h>

namespace fs = std::filesystem;

struct Options {
    Metavision::timestamp accum_us = 2000;
    fs::path out_dir               = fs::path("out");
    std::string mode               = "append";
    std::size_t max_events         = 0;
    bool include_time              = false;
    bool include_polarity          = false;
};

struct WindowData {
    std::size_t frame_index       = 0;
    Metavision::timestamp t_start = 0;
    Metavision::timestamp t_end   = 0;
    std::size_t total_events      = 0;
    std::size_t recorded_events   = 0;
    std::size_t dropped_events    = 0;
    std::vector<Metavision::EventCD> events;
};

struct Stats {
    std::atomic<std::size_t> total_frames{0};
    std::atomic<std::size_t> total_events{0};
    std::atomic<std::size_t> recorded_events{0};
    std::atomic<std::size_t> dropped_events{0};
    std::atomic<std::size_t> dropped_frames{0};
};

std::atomic<bool> g_stop_requested{false};

void handle_sigint(int) {
    g_stop_requested = true;
}

void print_usage(const char *argv0) {
    std::cout << "Usage: " << argv0 << " [options]\n"
              << "Options:\n"
              << "  --accum_us <int>              Accumulation window in microseconds (default 2000)\n"
              << "  --out_dir <path>              Output directory (default ./out)\n"
              << "  --mode <window_files|append>  Output mode (default append)\n"
              << "  --max_events_per_window <n>   Max events to record per window, 0 = no limit (default 0)\n"
              << "  --include_time <0|1>          Include timestamps in output (default 0)\n"
              << "  --include_polarity <0|1>      Include polarity in output (default 0)\n"
              << "  --help                        Show this message\n";
}

bool parse_bool_arg(const std::string &value, bool &out) {
    if (value == "1" || value == "true" || value == "True") {
        out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "False") {
        out = false;
        return true;
    }
    return false;
}

bool parse_args(int argc, char *argv[], Options &options) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help") {
            print_usage(argv[0]);
            return false;
        }
        if (arg == "--accum_us" && i + 1 < argc) {
            options.accum_us = static_cast<Metavision::timestamp>(std::stoll(argv[++i]));
            continue;
        }
        if (arg == "--out_dir" && i + 1 < argc) {
            options.out_dir = fs::path(argv[++i]);
            continue;
        }
        if (arg == "--mode" && i + 1 < argc) {
            options.mode = argv[++i];
            continue;
        }
        if (arg == "--max_events_per_window" && i + 1 < argc) {
            options.max_events = static_cast<std::size_t>(std::stoull(argv[++i]));
            continue;
        }
        if (arg == "--include_time" && i + 1 < argc) {
            if (!parse_bool_arg(argv[++i], options.include_time)) {
                std::cerr << "Invalid value for --include_time\n";
                return false;
            }
            continue;
        }
        if (arg == "--include_polarity" && i + 1 < argc) {
            if (!parse_bool_arg(argv[++i], options.include_polarity)) {
                std::cerr << "Invalid value for --include_polarity\n";
                return false;
            }
            continue;
        }
        std::cerr << "Unknown or incomplete argument: " << arg << "\n";
        print_usage(argv[0]);
        return false;
    }
    if (options.accum_us <= 0) {
        std::cerr << "--accum_us must be positive\n";
        return false;
    }
    if (options.mode != "append" && options.mode != "window_files") {
        std::cerr << "--mode must be 'append' or 'window_files'\n";
        return false;
    }
    return true;
}

class WindowQueue {
public:
    explicit WindowQueue(std::size_t max_size) : max_size_(max_size) {}

    bool push(WindowData &&data) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.size() >= max_size_) {
            return false;
        }
        queue_.push_back(std::move(data));
        cv_.notify_one();
        return true;
    }

    bool pop(WindowData &out) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) {
            return false;
        }
        out = std::move(queue_.front());
        queue_.pop_front();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        cv_.notify_all();
    }

    bool is_closed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
    }

private:
    std::size_t max_size_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<WindowData> queue_;
    bool closed_ = false;
};

void write_window_append(std::ofstream &out, const WindowData &data, const Options &options) {
    out << "# frame=" << data.frame_index << " t_start=" << data.t_start << " t_end=" << data.t_end
        << " count=" << data.total_events << " recorded=" << data.recorded_events
        << " dropped=" << data.dropped_events << "\n";
    for (const auto &ev : data.events) {
        out << ev.x << " " << ev.y;
        if (options.include_polarity) {
            out << " " << static_cast<int>(ev.p);
        }
        if (options.include_time) {
            out << " " << ev.t;
        }
        out << "\n";
    }
}

bool write_window_file(const fs::path &out_dir, const WindowData &data, const Options &options) {
    char filename[256];
    std::snprintf(filename, sizeof(filename), "frame_%06zu_t%lld.txt", data.frame_index,
                  static_cast<long long>(data.t_start));
    fs::path file_path = out_dir / filename;
    std::ofstream out(file_path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    for (const auto &ev : data.events) {
        out << ev.x << " " << ev.y;
        if (options.include_polarity) {
            out << " " << static_cast<int>(ev.p);
        }
        if (options.include_time) {
            out << " " << ev.t;
        }
        out << "\n";
    }
    return true;
}

int main(int argc, char *argv[]) {
    Options options;
    if (!parse_args(argc, argv, options)) {
        return 1;
    }

    std::signal(SIGINT, handle_sigint);

    try {
        fs::create_directories(options.out_dir);
    } catch (const std::exception &e) {
        std::cerr << "Failed to create output directory: " << e.what() << "\n";
        return 1;
    }

    Stats stats;
    WindowQueue queue(32);
    std::atomic<bool> writer_failed{false};

    std::thread writer([&] {
        std::ofstream append_out;
        if (options.mode == "append") {
            fs::path file_path = options.out_dir / ("events_" + std::to_string(options.accum_us) + "us.txt");
            append_out.open(file_path, std::ios::out | std::ios::trunc);
            if (!append_out.is_open()) {
                std::cerr << "Failed to open output file: " << file_path.string() << "\n";
                writer_failed = true;
                queue.close();
                return;
            }
        }

        WindowData data;
        while (queue.pop(data)) {
            if (options.mode == "append") {
                write_window_append(append_out, data, options);
            } else {
                if (!write_window_file(options.out_dir, data, options)) {
                    std::cerr << "Failed to write window file\n";
                    writer_failed = true;
                    queue.close();
                    break;
                }
            }
        }
    });

    try {
        Metavision::Camera camera = Metavision::Camera::from_first_available();
        Metavision::CameraStreamSlicer slicer(std::move(camera),
                                              Metavision::CameraStreamSlicer::SliceCondition::make_n_us(
                                                  options.accum_us),
                                              16);

        std::size_t frame_index = 0;
        for (auto it = slicer.begin(); it != slicer.end() && !g_stop_requested; ++it) {
            const auto &slice = *it;
            WindowData data;
            data.frame_index  = ++frame_index;
            data.total_events = slice.n_events;
            stats.total_events.fetch_add(slice.n_events);
            stats.total_frames.fetch_add(1);

            if (slice.events && !slice.events->empty()) {
                data.t_start = slice.events->front().t;
                data.t_end   = slice.events->back().t;
            } else {
                data.t_end   = slice.t;
                data.t_start = slice.t - options.accum_us;
            }

            std::size_t record_limit = options.max_events == 0 ? slice.n_events
                                                               : std::min(options.max_events, slice.n_events);
            data.recorded_events = record_limit;
            data.dropped_events  = slice.n_events - record_limit;

            if (slice.events && record_limit > 0) {
                data.events.reserve(record_limit);
                auto begin = slice.events->cbegin();
                for (std::size_t i = 0; i < record_limit && begin != slice.events->cend(); ++i, ++begin) {
                    data.events.push_back(*begin);
                }
            }

            if (!queue.push(std::move(data))) {
                stats.dropped_frames.fetch_add(1);
                stats.dropped_events.fetch_add(slice.n_events);
                std::cerr << "Writer queue full, dropping window " << frame_index << "\n";
            } else {
                stats.recorded_events.fetch_add(record_limit);
                stats.dropped_events.fetch_add(slice.n_events - record_limit);
            }
        }

        queue.close();
        if (writer.joinable()) {
            writer.join();
        }
    } catch (const std::exception &e) {
        std::cerr << "Camera initialization or streaming failed: " << e.what() << "\n";
        queue.close();
        if (writer.joinable()) {
            writer.join();
        }
        return 1;
    }

    std::cout << "Summary:\n";
    std::cout << "  Total windows: " << stats.total_frames.load() << "\n";
    std::cout << "  Total events: " << stats.total_events.load() << "\n";
    std::cout << "  Recorded events: " << stats.recorded_events.load() << "\n";
    std::cout << "  Dropped events: " << stats.dropped_events.load() << "\n";
    std::cout << "  Dropped windows (queue full): " << stats.dropped_frames.load() << "\n";

    if (writer_failed.load()) {
        return 1;
    }

    return 0;
}