#pragma once
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

namespace sandloader {
struct SpinnerText {
    std::string text;
    bool localized;
    bool file_changed = false;
};

// The worker publishes text; only a game render callback consumes it.
class LoadingProgress {
public:
    void update(std::string_view text) noexcept {
        try {
            auto value = display_text(text);
            std::lock_guard lock(mutex_);
            if (active_ && value != text_) {
                text_ = std::move(value);
                dirty_ = true;
            }
        } catch (...) {}
    }
    void observe(unsigned slot, const char* text, bool localized, std::uint64_t context) noexcept {
        bool other_loading =
            localized && text &&
            (std::string_view(text) == "LOADING_MPLAYER_L" || std::string_view(text) == "HUD_JOINING" ||
             std::string_view(text) == "LOADING_SPLAYER_INVITED");
        if (slot != 0 && !other_loading) return;
        const char* accepted = nullptr;
        if (text && localized)
            for (auto label : {"LOADING_SPLAYER_L", "LOADING_SOCIAL_CLUB", "LOADING_MAINMENU_L"})
                if (std::string_view(text) == label) accepted = label;
        try {
            std::lock_guard lock(mutex_);
            if (!accepted && !observed_context_ && !other_loading) return;
            if ((observed_context_ && context != context_) || !accepted) clear_files();
            owned_ = false;
            eligible_ = slot == 0 && accepted;
            allow_files_ = eligible_;
            if (eligible_) {
                stock_label_ = accepted;
                observed_context_ = true;
            }
            context_ = context;
            dirty_ = eligible_;
        } catch (...) {}
    }
    void finish() noexcept {
        try {
            std::lock_guard lock(mutex_);
            active_ = false;
        } catch (...) {}
    }
    void patch_read(std::string_view source) noexcept {
        try {
            std::lock_guard lock(mutex_);
            if (active_ || !allow_files_ || source.empty()) return;
            auto [it, inserted] = seen_files_.emplace(source);
            if (inserted) {
                try {
                    files_.push_back(*it);
                } catch (...) {
                    seen_files_.erase(it);
                    throw;
                }
            }
        } catch (...) {}
    }
    std::optional<SpinnerText> next(std::uint64_t context, bool ready, std::uint64_t now = 0) noexcept {
        try {
            std::unique_lock lock(mutex_, std::try_to_lock);
            if (!lock.owns_lock()) return {};
            if (context != context_) {
                if (observed_context_) {
                    clear_files();
                    allow_files_ = false;
                }
                eligible_ = false;
                owned_ = false;
                return {};
            }
            if (!ready) return {};
            if (!eligible_) return {};
            bool advanced = false;
            if (!active_ && (!showing_file_ || now >= next_file_at_)) {
                if (!files_.empty()) {
                    const auto& source = files_.front();
                    auto slash = source.find_last_of("/\\");
                    auto name = slash == std::string::npos ? std::string_view(source)
                                                           : std::string_view(source).substr(slash + 1);
                    text_ = display_text(std::string("Patching ") + std::string(name));
                    files_.pop_front();
                    showing_file_ = true;
                    dirty_ = true;
                    advanced = true;
                    next_file_at_ = now + 250;
                } else if (showing_file_) {
                    // The next native setter owns the text; do not synthesize a loading label.
                    showing_file_ = false;
                    owned_ = false;
                    dirty_ = false;
                }
            }
            bool showing = active_ || showing_file_;
            if (showing && dirty_) {
                SpinnerText result{text_, false, advanced};
                dirty_ = false;
                owned_ = true;
                return result;
            }
            if (!showing && owned_) {
                SpinnerText result{stock_label_, true};
                owned_ = false;
                return result;
            }
        } catch (...) {}
        return {};
    }

private:
    void clear_files() {
        files_.clear();
        seen_files_.clear();
        showing_file_ = false;
        next_file_at_ = 0;
    }
    static std::string display_text(std::string_view text) {
        std::string value = "SandLoader: ";
        value += text;
        for (auto& c : value)
            if (static_cast<unsigned char>(c) < 32 || c == '~' || c == '<' || c == '>') c = ' ';
        if (value.size() > 220) {
            std::size_t end = 217;
            while (end && (static_cast<unsigned char>(value[end]) & 0xc0) == 0x80) --end;
            value.resize(end);
            value += "...";
        }
        return value;
    }
    std::mutex mutex_;
    std::string text_ = "SandLoader: Preparing patches";
    const char* stock_label_ = "LOADING_SPLAYER_L";
    std::uint64_t context_ = 0;
    std::deque<std::string> files_;
    std::unordered_set<std::string> seen_files_;
    std::uint64_t next_file_at_ = 0;
    bool showing_file_ = false, observed_context_ = false, allow_files_ = true;
    bool active_ = true, eligible_ = false, owned_ = false, dirty_ = true;
};
}  // namespace sandloader
