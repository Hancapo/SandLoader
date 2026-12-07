#include "loading_ui.hpp"
#include "loading_progress.hpp"
#include "sandloader/rpf.hpp"
#include <MinHook.h>
#include "core/native_ui.hpp"
#include <array>
#include <atomic>

namespace sandloader::loading_ui {
namespace {
LoadingProgress progress;
Trace trace;
std::atomic<bool> enabled{false};
std::atomic<bool> finished{false};
std::atomic<std::uint64_t> render_calls{0}, artwork_calls{0}, observed_labels{0}, submissions{0};
std::atomic<bool> read_observed{false};
using Render = void (*)();
using ArtworkRender = std::intptr_t (*)();
using Spinner = std::intptr_t (*)(unsigned, const char*, bool);
using Button = std::intptr_t (*)(unsigned, unsigned, const char*);
using MovieActive = bool (*)(const unsigned*);
Render render_original = nullptr;
ArtworkRender artwork_original = nullptr;
Spinner spinner_original = nullptr;
Button button_original = nullptr;
MovieActive movie_active = nullptr;
std::uint8_t* image = nullptr;

template <class T>
const T& at(std::size_t rva) {
    return *reinterpret_cast<const T*>(image + rva);
}
std::uint64_t context_key() { return (std::uint64_t(at<unsigned>(0x3de22d4)) << 32) | at<unsigned>(0x3de2288); }
bool movie_ready() {
    auto movie = at<unsigned>(0x3de22dc);
    return (movie == 1 || movie == 3) && movie_active(&at<unsigned>(0x3de2288));
}
bool ready() {
    auto context = at<unsigned>(0x3de22d4);
    return context != 0 && context != 1 && context != 11 && !at<bool>(0x3de2268) && !at<bool>(0x3de2328) &&
           movie_ready();
}
void apply_progress(bool can_render) {
    if (auto text = progress.next(context_key(), can_render, GetTickCount64())) {
        spinner_original(0, text->text.c_str(), text->localized);
        auto count = submissions.fetch_add(1, std::memory_order_relaxed);
        if (!count || text->localized || text->file_changed)
            trace("UI native text submitted restored={} text={}", text->localized, text->text);
    }
}
void render_hook() {
    if (enabled.load(std::memory_order_acquire)) {
        if (!render_calls.fetch_add(1, std::memory_order_relaxed))
            trace("UI first render path=classic patching={} context={} movie={}", !finished.load(),
                  at<unsigned>(0x3de22d4), at<unsigned>(0x3de2288));
        apply_progress(ready());
    }
    render_original();
}
std::intptr_t artwork_hook() {
    if (enabled.load(std::memory_order_acquire)) {
        if (!artwork_calls.fetch_add(1, std::memory_order_relaxed))
            trace("UI first render path=artwork patching={} context={} movie={}", !finished.load(),
                  at<unsigned>(0x3de22d4), at<unsigned>(0x3de2288));
        // The feed explicitly renders this movie while the classic screen can be suspended.
        apply_progress(movie_ready());
    }
    return artwork_original();
}
void observe_label(unsigned slot, const char* text, bool localized) {
    if (observed_labels.fetch_add(1, std::memory_order_relaxed) < 12)
        trace("UI observed label slot={} localized={} patching={} context={} movie={} text={}", slot, localized,
              !finished.load(), at<unsigned>(0x3de22d4), at<unsigned>(0x3de2288),
              text ? std::string_view(text).substr(0, 128) : "<replaced>");
    progress.observe(slot, movie_ready() ? text : nullptr, localized, context_key());
}
std::intptr_t spinner_hook(unsigned slot, const char* text, bool localized) {
    auto result = spinner_original(slot, text, localized);
    if (enabled.load(std::memory_order_acquire)) observe_label(slot, text, localized);
    return result;
}
std::intptr_t button_hook(unsigned slot, unsigned icon, const char* text) {
    auto result = button_original(slot, icon, text);
    if (enabled.load(std::memory_order_acquire) && slot == 0 && movie_ready())
        observe_label(0, icon == 44 ? text : nullptr, icon == 44);
    return result;
}
}  // namespace

bool start(const fs::path& executable, bool requested, const Trace& sink) noexcept {
    try {
        trace = sink;
        if (!requested) {
            trace("UI native progress disabled by [Experimental] LoadingScreenProgress");
            return false;
        }
        image = native_ui::supported_image(executable);
        if (!image) {
            trace("UI native progress skipped: unsupported executable identity");
            return false;
        }
        // Exact .16 runtime capture; these checked functions contain no DIR64 relocations.
        if (!native_ui::function_matches(image, 0x530de0, 5044,
                                         "b1d670b86269fdabc57c83cab871f6f73dd159bd935988fef2fc4b5c08cdf1f3") ||
            !native_ui::function_matches(image, 0x52fb80, 140,
                                         "e63ae2e7d87c8f598d504e1e0ac20b04576f86af3fa1adbf8ce065ed0b76aeb7") ||
            !native_ui::function_matches(image, 0x5b7a60, 50,
                                         "3c4c893040dc52addfa1689f94f720f140a383f23441c57e5155e3e521deb38a") ||
            !native_ui::function_matches(image, 0x52fda0, 134,
                                         "fe5a1cf3c588c4c3cf597690d29c0d8d61380df16bd04ea7f4912f8fd3b43ea2") ||
            !native_ui::function_matches(image, 0x532fa0, 106,
                                         "a112723e6f401de6678ee61c48064bf8ec48eb2aea8458c89b6dc37c928561da")) {
            trace("UI native progress skipped: runtime functions differ or are not ready");
            return false;
        }
        movie_active = reinterpret_cast<MovieActive>(image + 0x5b7a60);
        auto render = image + 0x530de0, spinner = image + 0x52fb80, button = image + 0x52fda0,
             artwork = image + 0x532fa0;
        auto status = MH_Initialize();
        if (status == MH_ERROR_ALREADY_INITIALIZED) status = MH_OK;
        if (status == MH_OK)
            status = MH_CreateHook(render, reinterpret_cast<void*>(&render_hook),
                                   reinterpret_cast<void**>(&render_original));
        if (status == MH_OK)
            status = MH_CreateHook(spinner, reinterpret_cast<void*>(&spinner_hook),
                                   reinterpret_cast<void**>(&spinner_original));
        if (status == MH_OK)
            status = MH_CreateHook(button, reinterpret_cast<void*>(&button_hook),
                                   reinterpret_cast<void**>(&button_original));
        if (status == MH_OK)
            status = MH_CreateHook(artwork, reinterpret_cast<void*>(&artwork_hook),
                                   reinterpret_cast<void**>(&artwork_original));
        if (status == MH_OK) status = MH_QueueEnableHook(render);
        if (status == MH_OK) status = MH_QueueEnableHook(spinner);
        if (status == MH_OK) status = MH_QueueEnableHook(button);
        if (status == MH_OK) status = MH_QueueEnableHook(artwork);
        if (status == MH_OK) {
            enabled.store(true, std::memory_order_release);
            status = MH_ApplyQueued();
        }
        if (status != MH_OK) {
            enabled.store(false, std::memory_order_release);
            // Keep trampolines alive even if a partially enabled hook cannot be disabled.
            MH_DisableHook(render);
            MH_DisableHook(spinner);
            MH_DisableHook(button);
            MH_DisableHook(artwork);
            trace("UI native progress skipped: hook setup status={}", static_cast<int>(status));
            return false;
        }
        trace("UI native progress enabled profile=Enhanced-1158.16 render_rva=0x530de0 artwork_rva=0x532fa0 "
              "spinner_rva=0x52fb80");
        return true;
    } catch (const std::exception& error) { trace("UI native progress unavailable: {}", error.what()); } catch (...) {
        trace("UI native progress unavailable");
    }
    return false;
}
void update(std::string_view message) noexcept {
    if (enabled.load(std::memory_order_acquire)) progress.update(message);
}
void patch_read(std::string_view source) noexcept {
    if (enabled.load(std::memory_order_acquire) && finished.load()) {
        sandloader::trace_detail::LastError preserve;
        progress.patch_read(source);
        if (!read_observed.exchange(true)) trace("UI first patched file read source={}", source);
    }
}
void finish() noexcept {
    progress.finish();
    finished.store(true);
    if (enabled.load(std::memory_order_acquire))
        trace("UI patch building finished render_callbacks={} artwork_callbacks={} observed_labels={} "
              "text_submissions={} patch_read_progress=armed",
              render_calls.load(), artwork_calls.load(), observed_labels.load(), submissions.load());
}
}  // namespace sandloader::loading_ui
