#pragma once
#include "video.hpp"
#include "utils/joining_thread.hpp"
#include <ace_mobile/protocol.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>

namespace acecode::daemon {
// The smaller versions made so far, kept for the next time up to a size. One is
// made at a time, and only while a phone keeps asking for it.
class VideoShelf {
public:
    explicit VideoShelf(std::vector<VideoMaker> makers = video_makers()) : makers_(std::move(makers)) {}
    ~VideoShelf();
    VideoShelf(const VideoShelf&) = delete;
    VideoShelf& operator=(const VideoShelf&) = delete;

    // {size, seconds, width, height, levels: [{id, rate}]}, rates in bytes per
    // second. Levels are those worth having next to the file as it is, or every
    // one it is large enough for when the phone cannot play it (foreign).
    // {error} when nothing here can make any. Reads the file, so it takes a while.
    ace::mobile::Json info(const std::string& path, bool foreign);
    // Never waits: {state: working, done}, {state: ready, path} or {error}.
    ace::mobile::Json level(const std::string& path, const std::string& id);
private:
    struct Found { VideoFacts facts; size_t maker = 0; };
    struct Job {
        std::string key;
        VideoWork work;
        std::atomic<bool> over{false};
        std::string error;      // Read once over.
        JoiningThread thread;
    };
    static std::optional<Found> probe(const std::vector<VideoMaker>& makers, const std::string& path);
    std::optional<Found> look(const std::string& path, const std::string& key);
    static void make(Job& job, const std::vector<VideoMaker>& makers, const std::string& from,
                     const std::filesystem::path& to, const std::string& id);
    std::vector<VideoMaker> makers_;
    std::mutex mutex_;
    std::map<std::string,std::optional<Found>> known_;
    std::unique_ptr<Job> job_;
};
} // namespace acecode::daemon
