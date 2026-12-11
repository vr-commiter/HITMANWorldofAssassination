#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

class HapticPlayback {
public:
    ~HapticPlayback();
    void Start(const std::filesystem::path& resources) noexcept;
    void Post(std::string_view name, std::string_view detail, std::string_view prefix,
        std::string_view secondPrefix = {}) noexcept;
    void Clear();

private:
    using Clock = std::chrono::steady_clock;
    struct Cue {
        std::string name;
        std::string secondName;
        int damageSector;
        Clock::time_point time;
    };

    void Run(std::stop_token stop, const std::filesystem::path& resources);

    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::deque<Cue> pending_;
    std::atomic<bool> accepting_{false};
    std::jthread worker_;
};
