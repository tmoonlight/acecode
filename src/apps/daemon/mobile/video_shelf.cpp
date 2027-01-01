#include "video_shelf.hpp"
#include "media_shelf.hpp"
#include "utils/logger.hpp"
#include "utils/utf8_path.hpp"
#include <algorithm>

namespace acecode::daemon {
namespace fs = std::filesystem;
using namespace ace::mobile;
namespace {
struct Level {
    const char* id;
    int side; // The shorter one, so a film held upright is no smaller.
    int video_bits, audio_bits;
    double rate() const { return (video_bits + audio_bits) / 8.0; }
};
constexpr Level all_levels[] = {{"720",720,1250000,96000},{"540",540,650000,96000},{"360",360,300000,64000}};

VideoShape shape(const VideoFacts& facts, const Level& level) {
    const double scale = std::min(1.0,level.side / static_cast<double>(std::min(facts.width,facts.height)));
    const auto even = [scale](int side) { return std::max(2,static_cast<int>(side * scale / 2 + 0.5) * 2); };
    return {even(facts.width),even(facts.height),level.video_bits,level.audio_bits};
}
} // namespace

VideoShelf::~VideoShelf() {
    if (job_) job_->work.stop();
}

std::optional<VideoShelf::Found> VideoShelf::probe(const std::vector<VideoMaker>& makers, const std::string& path) {
    for (size_t i = 0; i < makers.size(); ++i)
        if (const auto facts = makers[i].probe(path)) return Found{*facts,i};
    return std::nullopt;
}

std::optional<VideoShelf::Found> VideoShelf::look(const std::string& path, const std::string& key) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto it = known_.find(key); it != known_.end()) return it->second;
    }
    const auto found = probe(makers_,path);
    std::lock_guard<std::mutex> lock(mutex_);
    if (known_.size() > 256) known_.clear();
    return known_[key] = found;
}

Json VideoShelf::info(const std::string& path, bool foreign) {
    const auto key = media_shelf::identity(path);
    if (key.empty()) return {{"error","missing"}};
    const auto found = look(path,key);
    if (!found) return {{"error","unavailable"}};
    std::error_code ec;
    const auto& facts = found->facts;
    const auto size = fs::file_size(path_from_utf8(path),ec);
    const auto side = std::min(facts.width,facts.height);
    auto levels = Json::array();
    for (const auto& level : all_levels) {
        // A small one always has its own size left to offer.
        const bool fits = side >= level.side || (&level == std::end(all_levels) - 1 && levels.empty());
        if (fits && (foreign || level.rate() * 1.25 < static_cast<double>(size) / facts.seconds))
            levels.push_back({{"id",level.id},{"rate",level.rate()}});
    }
    return {{"size",size},{"seconds",facts.seconds},{"width",facts.width},{"height",facts.height},{"levels",std::move(levels)}};
}

Json VideoShelf::level(const std::string& path, const std::string& id) {
    const auto base = media_shelf::identity(path);
    if (base.empty()) return {{"error","missing"}};
    if (std::none_of(std::begin(all_levels),std::end(all_levels),[&id](const Level& level) { return id == level.id; }))
        return {{"error","bad_request"}};
    const auto key = base + "-" + id;
    const auto file = media_shelf::folder() / (key + ".mp4");
    std::error_code ec;
    std::lock_guard<std::mutex> lock(mutex_);
    if (job_ && job_->key == key && !job_->over) {
        job_->work.ask();
        return {{"state","working"},{"done",job_->work.done.load()}};
    }
    if (fs::is_regular_file(file,ec)) {
        media_shelf::touch(file);
        return {{"state","ready"},{"path",path_to_utf8(file)}};
    }
    if (job_ && job_->key == key && !job_->error.empty()) {
        job_.reset(); // The next question tries again.
        return {{"error","unavailable"}};
    }
    if (job_ && !job_->over) {
        // Another one is being made. It ends by itself once nobody asks for it.
        if (job_->work.wanted()) return {{"state","working"},{"done",0.0}};
        job_->work.stop();
        return {{"state","working"},{"done",0.0}};
    }
    job_ = std::make_unique<Job>();
    job_->key = key;
    job_->thread = JoiningThread([job = job_.get(), makers = makers_, path, file, id] {
        make(*job,makers,path,file,id);
        job->over = true;
    });
    return {{"state","working"},{"done",0.0}};
}

void VideoShelf::make(Job& job, const std::vector<VideoMaker>& makers, const std::string& from,
                      const fs::path& to, const std::string& id) {
    try {
        const auto found = probe(makers,from);
        if (!found) throw std::runtime_error("nothing here reads it");
        fs::create_directories(to.parent_path());
        media_shelf::tidy();
        const auto& level = *std::find_if(std::begin(all_levels),std::end(all_levels),[&id](const Level& item) { return id == item.id; });
        auto part = to;
        part.replace_extension(".part");
        std::string error;
        const auto begun = std::chrono::steady_clock::now();
        bool made = false;
        for (size_t i = found->maker; i < makers.size() && !made && job.work.wanted(); ++i) {
            made = makers[i].shrink(from,path_to_utf8(part),shape(found->facts,level),job.work,error);
            if (!made && !error.empty()) LOG_WARN("[mobile] video " + id + " by " + makers[i].name + ": " + error);
        }
        std::error_code ec;
        if (made) fs::rename(part,to);
        else fs::remove(part,ec);
        if (made) {
            const std::chrono::duration<double> took = std::chrono::steady_clock::now() - begun;
            LOG_INFO("[mobile] video " + id + " made in " + std::to_string(static_cast<int>(took.count() * 1000)) + " ms, " +
                     std::to_string(fs::file_size(to,ec) / 1024) + " KB");
        } else if (job.work.wanted()) job.error = error.empty() ? "failed" : error;
    } catch (const std::exception& failure) {
        job.error = failure.what();
        LOG_WARN(std::string("[mobile] video ") + id + ": " + failure.what());
    }
}
} // namespace acecode::daemon
