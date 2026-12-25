// Retrom WebAssembly bridge for SystemNNN-Emberfall (GPL-2.0-only).
// Mirrors platform/android/player/player_jni.cpp without JNI or Android dependencies.

#include "emberfall/game_session.hpp"
#include "nnn/runtime_context.hpp"
#include "nnn/runtime_parameters.hpp"
#include "nnn/snapshot.hpp"

#include <emscripten.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using emberfall::scene::FrameState;
using emberfall::scene::GameSession;
using emberfall::scene::InputState;
using emberfall::scene::SessionOptions;
using emberfall::scene::Wait;

// Reusable single-threaded output buffers in WASM linear memory.
std::vector<std::uint8_t> g_buf;
std::string g_error;

void clear_error() {
    g_error.clear();
}

void set_error(const std::exception& e) {
    g_error = e.what() ? e.what() : "Exception";
}

void set_buf_string(const std::string& s) {
    g_buf.assign(s.begin(), s.end());
}

void set_buf_bytes(const std::uint8_t* ptr, std::size_t len) {
    g_buf.assign(ptr, ptr + len);
}

// Base64 encoding for lossless transport of CP932/GBK/tunnel byte strings in JSON.
std::string b64_encode(const std::uint8_t* data, std::size_t len) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    std::size_t i = 0;
    while (i + 2 < len) {
        const std::uint32_t v =
            (std::uint32_t(data[i]) << 16U) |
            (std::uint32_t(data[i + 1]) << 8U) |
            std::uint32_t(data[i + 2]);
        out.push_back(kTable[(v >> 18U) & 63U]);
        out.push_back(kTable[(v >> 12U) & 63U]);
        out.push_back(kTable[(v >> 6U) & 63U]);
        out.push_back(kTable[v & 63U]);
        i += 3;
    }
    if (i < len) {
        const std::uint32_t v =
            (std::uint32_t(data[i]) << 16U) |
            (i + 1 < len ? (std::uint32_t(data[i + 1]) << 8U) : 0U);
        out.push_back(kTable[(v >> 18U) & 63U]);
        out.push_back(kTable[(v >> 12U) & 63U]);
        out.push_back(i + 1 < len ? kTable[(v >> 6U) & 63U] : '=');
        out.push_back('=');
    }
    return out;
}

std::string b64_encode(std::string_view sv) {
    return b64_encode(reinterpret_cast<const std::uint8_t*>(sv.data()), sv.size());
}

// Optional JS UTF-8 -> CP932 filename encoder bridge for non-ASCII filenames in /game.
EM_JS(int, js_encode_cp932_filename, (const char* utf8_ptr, int utf8_len, uint8_t* out_ptr, int out_cap), {
    if (typeof globalThis.nnnEncodeFilenameCp932 !== 'function') return -1;
    const text = UTF8ToString(utf8_ptr, utf8_len);
    const bytes = globalThis.nnnEncodeFilenameCp932(text);
    if (!bytes || bytes.length > out_cap) return -1;
    HEAPU8.set(bytes, out_ptr);
    return bytes.length;
});

nnn::resource::FilenameEncoder make_filename_encoder() {
    return [](const std::string& utf8) -> std::optional<std::string> {
        std::array<std::uint8_t, 512> out{};
        const int n = js_encode_cp932_filename(
            utf8.data(),
            static_cast<int>(utf8.size()),
            out.data(),
            static_cast<int>(out.size())
        );
        if (n < 0) return std::nullopt;
        return std::string(reinterpret_cast<const char*>(out.data()), static_cast<std::size_t>(n));
    };
}

emberfall::scene::ScriptClockSample local_clock_now() {
    const std::time_t now = std::time(nullptr);
    std::tm tm_local{};
    localtime_r(&now, &tm_local);
    const int date = (tm_local.tm_year + 1900) * 10000 + (tm_local.tm_mon + 1) * 100 + tm_local.tm_mday;
    const int ms = ((tm_local.tm_hour * 60 + tm_local.tm_min) * 60 + tm_local.tm_sec) * 1000;
    return {date, ms};
}

struct Player {
    std::unique_ptr<GameSession> game;
    unsigned width = 0;
    unsigned height = 0;
    bool title = false;
    bool loop_title = false;
    std::string back_script;
    emberfall::render::Surface static_title;
    std::vector<std::uint8_t> rgba;
    std::vector<std::int16_t> pcm_scratch;
    std::uint32_t frame_seq = 0;
    bool repaint = true;
};

using RuntimeRef = GameSession::RuntimeRef;

Player& as_player(std::uintptr_t handle) {
    if (!handle) throw std::invalid_argument("Null player handle");
    return *reinterpret_cast<Player*>(handle);
}

void rgb_to_rgba(const emberfall::render::Surface& src, std::vector<std::uint8_t>& dst) {
    const std::size_t pixels = static_cast<std::size_t>(src.width) * src.height;
    dst.resize(pixels * 4U);
    const std::uint8_t* in = src.rgb.data();
    std::uint8_t* out = dst.data();
    for (std::size_t i = 0; i < pixels; ++i, in += 3, out += 4) {
        out[0] = in[0];
        out[1] = in[1];
        out[2] = in[2];
        out[3] = 255;
    }
}

void sync_surface(Player& p) {
    if (!p.repaint && !p.game->needs_redraw()) return;
    const auto& src = p.static_title.rgb.empty() ? p.game->surface() : p.static_title;
    if (src.width == 0 || src.height == 0 || src.rgb.empty()) return;
    p.width = src.width;
    p.height = src.height;
    rgb_to_rgba(src, p.rgba);
    p.repaint = false;
    ++p.frame_seq;
    if (p.static_title.rgb.empty()) {
        p.game->after_present();
    }
}

Wait step_title(Player& p, std::optional<unsigned> elapsed_ms = std::nullopt) {
    InputState input;
    input.mouse_x = -1;
    input.mouse_y = -1;
    const auto& st = elapsed_ms
        ? p.game->tick_ui_background(input, p.loop_title, *elapsed_ms)
        : p.game->step_ui_background(input, p.loop_title);
    if (st.wait == Wait::Error) throw std::runtime_error(st.error);
    return st.wait;
}

std::string dialogue_body(const std::string& text, const std::string& speaker) {
    if (speaker.empty() || text.compare(0, speaker.size(), speaker) != 0) return text;
    std::size_t start = speaker.size();
    if (start < text.size() && text[start] == '\r') ++start;
    if (start < text.size() && text[start] == '\n') ++start;
    return text.substr(start);
}

void fill_meta(Player& p, std::int32_t* meta) {
    const auto& f = p.game->state();
    meta[0] = static_cast<std::int32_t>(f.wait);
    meta[1] = static_cast<std::int32_t>(f.word);
    meta[2] = static_cast<std::int32_t>(f.dialogue.sequence);
    meta[3] = static_cast<std::int32_t>(p.width);
    meta[4] = static_cast<std::int32_t>(p.height);
    meta[5] = static_cast<std::int32_t>(p.game->frame_ms());
    meta[6] = static_cast<std::int32_t>(f.wait == Wait::Choice ? f.choice_remaining_ms : f.remaining_frames);
    meta[7] = static_cast<std::int32_t>(p.frame_seq);
    meta[8] = f.script_cursor;
    meta[9] = static_cast<std::int32_t>(p.game->draw_message());
    meta[10] = (!p.loop_title && !p.back_script.empty() && f.wait == Wait::Ended) ? 1 : 0;
    meta[11] = p.game->film_skip_available() ? 1 : 0;
    meta[12] = f.script_mouse;
    meta[13] = p.game->native_panel_mode();
    meta[14] = p.game->native_panel_can_save() ? 1 : 0;
    meta[15] = f.end_reason == emberfall::scene::EndReason::Exit ? 1 : 0;
    meta[16] = static_cast<std::int32_t>(f.movie);
    meta[17] = static_cast<std::int32_t>(p.game->place_mode());
    meta[18] = p.game->options_enabled() ? 1 : 0;
    meta[19] = f.config_mask;
}

std::uintptr_t open_session_impl(
    const char* root_utf8,
    int sample_rate,
    std::uintptr_t runtime_token,
    SessionOptions options
) {
    if (!root_utf8 || !root_utf8[0]) throw std::invalid_argument("Empty game root");
    options.audio.sample_rate = static_cast<unsigned>(std::max(8000, sample_rate));
    options.queue_audio_events = false;
    options.filename_encoder = make_filename_encoder();
    options.local_clock = local_clock_now;
    if (runtime_token) {
        const auto& ref = *reinterpret_cast<const RuntimeRef*>(runtime_token);
        options.runtime = ref.runtime;
        options.save_layout = ref.save_layout;
    }
    auto p = std::make_unique<Player>();
    p->game = std::make_unique<GameSession>(std::filesystem::u8path(root_utf8), std::move(options));
    const auto& surf = p->game->surface();
    p->width = surf.width;
    p->height = surf.height;
    p->repaint = true;
    sync_surface(*p);
    return reinterpret_cast<std::uintptr_t>(p.release());
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE const std::uint8_t* nnn_buf_ptr() {
    return g_buf.empty() ? nullptr : g_buf.data();
}

EMSCRIPTEN_KEEPALIVE std::int32_t nnn_buf_len() {
    return static_cast<std::int32_t>(g_buf.size());
}

EMSCRIPTEN_KEEPALIVE const char* nnn_last_error() {
    return g_error.c_str();
}

EMSCRIPTEN_KEEPALIVE std::uintptr_t nnn_open(
    const char* root_utf8,
    int sample_rate,
    std::uintptr_t runtime_token,
    int analyze_exe
) {
    clear_error();
    try {
        SessionOptions opts;
        opts.analyze_executable = analyze_exe != 0;
        return open_session_impl(root_utf8, sample_rate, runtime_token, std::move(opts));
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE std::uintptr_t nnn_open_replay(
    const char* root_utf8,
    int sample_rate,
    std::uintptr_t runtime_token,
    const char* script_name,
    const std::int32_t* films,
    int film_count,
    std::int32_t hidden_layers
) {
    clear_error();
    try {
        if (!runtime_token || !films || film_count <= 0 || film_count > 4096) {
            throw std::invalid_argument("Invalid replay arguments");
        }
        SessionOptions opts;
        opts.entry = script_name ? script_name : "";
        if (!nnn::resource::valid_component(opts.entry)) {
            throw std::invalid_argument("Invalid replay script name");
        }
        opts.replay_hidden_layers = static_cast<std::uint32_t>(hidden_layers);
        opts.replay_films.reserve(static_cast<std::size_t>(film_count));
        for (int i = 0; i < film_count; ++i) {
            if (films[i] < 0) throw std::invalid_argument("Invalid film index");
            opts.replay_films.push_back(static_cast<nnn::Word>(films[i]));
        }
        return open_session_impl(root_utf8, sample_rate, runtime_token, std::move(opts));
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_close(std::uintptr_t handle) {
    clear_error();
    delete reinterpret_cast<Player*>(handle);
}

EMSCRIPTEN_KEEPALIVE std::uintptr_t nnn_retain_context(std::uintptr_t handle) {
    clear_error();
    try {
        return reinterpret_cast<std::uintptr_t>(new RuntimeRef(as_player(handle).game->runtime_ref()));
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_release_context(std::uintptr_t token) {
    delete reinterpret_cast<RuntimeRef*>(token);
}

EMSCRIPTEN_KEEPALIVE int nnn_set_chart_storage(std::uintptr_t handle, const char* dir_utf8) {
    clear_error();
    try {
        if (!dir_utf8 || !dir_utf8[0]) return 0;
        as_player(handle).game->set_chart_storage(std::filesystem::u8path(dir_utf8));
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_legacy_chart(std::uintptr_t handle) {
    clear_error();
    try {
        return as_player(handle).game->legacy_chart() ? 1 : 0;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_configure_menu_background(
    std::uintptr_t handle,
    int mode,
    const char* script_bytes,
    int script_len,
    const char* bg_bytes,
    int bg_len,
    int repeat
) {
    clear_error();
    try {
        auto& p = as_player(handle);
        p.title = true;
        p.loop_title = repeat != 0;
        p.back_script = (script_bytes && script_len > 0)
            ? std::string(script_bytes, static_cast<std::size_t>(script_len))
            : std::string{};
        p.static_title = {};
        p.game->clear_message_plane();
        p.repaint = true;
        if (!p.back_script.empty()) {
            try {
                p.game->start_ui_background(p.back_script, mode);
                step_title(p);
            } catch (const std::exception&) {
                p.back_script.clear();
            }
        }
        if (p.back_script.empty()) {
            p.game->start_ui_background({}, mode);
        }
        const std::string bg = (bg_bytes && bg_len > 0)
            ? std::string(bg_bytes, static_cast<std::size_t>(bg_len))
            : std::string{};
        if (p.back_script.empty() && !bg.empty()) {
            try {
                auto tex = p.game->ui_texture(bg);
                p.static_title = {p.width, p.height, std::vector<emberfall::render::Byte>(std::size_t{p.width} * p.height * 3U)};
                emberfall::render::blit(
                    tex->pixels,
                    p.static_title,
                    {0, 0, tex->content.width, tex->content.height},
                    {tex->content.x, tex->content.y},
                    emberfall::render::BlendProfile::Source64Cpp
                );
            } catch (const std::exception&) {
                // Static background missing; keep black/cleared surface.
            }
        }
        sync_surface(p);
        return (!p.back_script.empty() || !p.static_title.rgb.empty()) ? 1 : 0;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restart_title(std::uintptr_t handle) {
    clear_error();
    try {
        auto& p = as_player(handle);
        p.game->clear_message_plane();
        if (!p.back_script.empty()) {
            p.game->start_ui_background(p.back_script, 4, true);
            step_title(p);
        }
        p.repaint = true;
        sync_surface(p);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_tick(
    std::uintptr_t handle,
    int ms,
    int x,
    int y,
    int advance,
    int choice,
    int held,
    std::int32_t* out_meta
) {
    clear_error();
    try {
        auto& p = as_player(handle);
        if (ms < 0) ms = 0;
        if (p.title) {
            if (ms > 0 && !p.back_script.empty()) {
                try {
                    step_title(p, static_cast<unsigned>(ms));
                } catch (const std::exception&) {
                    p.back_script.clear();
                }
            }
            sync_surface(p);
            if (out_meta) {
                std::memset(out_meta, 0, 20 * sizeof(std::int32_t));
                out_meta[0] = 6; // title sentinel
                out_meta[3] = static_cast<std::int32_t>(p.width);
                out_meta[4] = static_cast<std::int32_t>(p.height);
                out_meta[5] = static_cast<std::int32_t>(p.game->frame_ms());
                out_meta[7] = static_cast<std::int32_t>(p.frame_seq);
                out_meta[10] = (!p.loop_title && !p.back_script.empty() && p.game->state().wait == Wait::Ended) ? 1 : 0;
                out_meta[12] = p.game->state().script_mouse;
            }
            return 1;
        }
        InputState input;
        input.mouse_x = x;
        input.mouse_y = y;
        input.advance = advance != 0;
        input.held = held != 0;
        input.choice = choice > 0 ? static_cast<unsigned>(choice) : 0U;
        input.play_movies = true;
        input.expire_choices = true;
        const auto elapsed_ms = static_cast<std::uint32_t>(ms);
        const auto step_ms = elapsed_ms == 0 ? 0U : p.game->pace(elapsed_ms);
        const auto& f = p.game->step_frame({elapsed_ms, step_ms}, input);
        if (f.wait == Wait::Error) {
            throw std::runtime_error(f.script + " @" + std::to_string(f.word) + " " + f.error);
        }
        sync_surface(p);
        if (out_meta) fill_meta(p, out_meta);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_frame_info(std::uintptr_t handle, std::int32_t* out_meta) {
    clear_error();
    try {
        auto& p = as_player(handle);
        if (out_meta) fill_meta(p, out_meta);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE const std::uint8_t* nnn_surface_rgba_ptr(std::uintptr_t handle) {
    auto& p = as_player(handle);
    return p.rgba.empty() ? nullptr : p.rgba.data();
}

EMSCRIPTEN_KEEPALIVE std::int32_t nnn_surface_width(std::uintptr_t handle) {
    return static_cast<std::int32_t>(as_player(handle).width);
}

EMSCRIPTEN_KEEPALIVE std::int32_t nnn_surface_height(std::uintptr_t handle) {
    return static_cast<std::int32_t>(as_player(handle).height);
}

EMSCRIPTEN_KEEPALIVE std::uint32_t nnn_surface_seq(std::uintptr_t handle) {
    return as_player(handle).frame_seq;
}

EMSCRIPTEN_KEEPALIVE void nnn_reset_frame_pacing(std::uintptr_t handle) {
    try { as_player(handle).game->reset_frame_pacing(); } catch (...) {}
}

// Decode a UI sprite (DWQ/PNG/etc.) into RGBA inside g_buf; writes canvas w/h to out_wh[0..1].
EMSCRIPTEN_KEEPALIVE int nnn_ui_sprite(
    std::uintptr_t handle,
    const char* name_bytes,
    int name_len,
    int max_pixels,
    int use_color_key,
    std::int32_t* out_wh
) {
    clear_error();
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return 0;
        const std::string name(name_bytes, static_cast<std::size_t>(name_len));
        auto t = as_player(handle).game->ui_texture(name);
        const int w = t->canvas_width;
        const int h = t->canvas_height;
        if (w <= 0 || h <= 0 || static_cast<std::int64_t>(w) * h > max_pixels) return 0;
        g_buf.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U, 0);
        const bool keyed = (use_color_key != 0) && !t->has_mask;
        std::uint32_t key_rgb = 0;
        if (keyed && t->content.x == 0 && t->content.y == 0 && t->pixels.rgba.size() >= 3) {
            key_rgb = (std::uint32_t(t->pixels.rgba[0]) << 16U) |
                      (std::uint32_t(t->pixels.rgba[1]) << 8U) |
                      std::uint32_t(t->pixels.rgba[2]);
        }
        for (int y = 0; y < t->content.height; ++y) {
            const int dy = t->content.y + y;
            if (dy < 0 || dy >= h) continue;
            const std::uint8_t* src = t->pixels.rgba.data() + static_cast<std::size_t>(y) * t->pixels.width * 4U;
            std::uint8_t* dst = g_buf.data() + (static_cast<std::size_t>(dy) * w + t->content.x) * 4U;
            for (int x = 0; x < t->content.width; ++x, src += 4, dst += 4) {
                const int dx = t->content.x + x;
                if (dx < 0 || dx >= w) continue;
                const std::uint32_t rgb =
                    (std::uint32_t(src[0]) << 16U) | (std::uint32_t(src[1]) << 8U) | std::uint32_t(src[2]);
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                dst[3] = (keyed && rgb == key_rgb) ? 0 : src[3];
            }
        }
        if (out_wh) {
            out_wh[0] = w;
            out_wh[1] = h;
        }
        return static_cast<int>(g_buf.size());
    } catch (const std::exception&) {
        g_buf.clear();
        return 0;
    }
}

// Return rich frame state JSON (dialogue, choices, visuals, places, modal, chart, events).
EMSCRIPTEN_KEEPALIVE int nnn_frame_details_json(std::uintptr_t handle) {
    clear_error();
    try {
        auto& p = as_player(handle);
        auto& g = *p.game;
        const auto& f = g.state();
        const auto& line = f.dialogue;
        std::string j;
        j.reserve(4096);
        j += "{\"scriptB64\":\"";
        j += b64_encode(f.script);
        j += "\",\"speakerB64\":\"";
        j += b64_encode(line.speaker);
        j += "\",\"bodyB64\":\"";
        j += b64_encode(dialogue_body(line.display_bytes, line.speaker));
        j += "\",\"displayB64\":\"";
        j += b64_encode(line.display_bytes);
        j += "\",\"appendPrefixB64\":\"";
        j += b64_encode(g.append_prefix());
        j += "\",\"messageId\":";
        j += std::to_string(line.message_id);
        j += ",\"tableIndex\":";
        j += std::to_string(line.table_index);
        j += ",\"windowType\":";
        j += std::to_string(line.window_type);
        j += ",\"fontType\":";
        j += std::to_string(line.font_type);
        j += ",\"effectType\":";
        j += std::to_string(line.effect_type);
        j += ",\"windowVisible\":";
        j += (line.window_visible ? "true" : "false");
        j += ",\"command\":";
        j += std::to_string(line.command);
        j += ",\"layoutCommand\":";
        j += std::to_string(line.layout_command);
        j += ",\"drawMessage\":";
        j += std::to_string(static_cast<int>(g.draw_message()));
        j += ",\"optionsAllowed\":";
        j += (g.options_enabled() ? "true" : "false");
        j += ",\"alreadyRead\":";
        j += (g.runtime()->is_read(line.message_id) ? "true" : "false");
        j += ",\"visibleText\":";
        j += std::to_string(g.visible_text());
        j += ",\"textLength\":";
        j += std::to_string(g.text_length());
        j += ",\"textComplete\":";
        j += (g.text_complete() ? "true" : "false");
        j += ",\"textFraction\":";
        j += std::to_string(g.text_fraction());
        j += ",\"autoMode\":";
        j += (g.get_system_parameter(nnn::NNNPARAM_AUTOMODE) != 0 ? "true" : "false");
        j += ",\"skipActive\":";
        j += (g.skip_active() ? "true" : "false");
        j += ",\"skipEffective\":";
        j += (g.skip_effective() ? "true" : "false");
        j += ",\"movie\":";
        j += std::to_string(f.movie);
        j += ",\"systemSaveRequested\":";
        j += (g.take_system_save_request() ? "true" : "false");
        j += ",\"notice\":";
        j += std::to_string(g.take_notice());

        // Choices
        j += ",\"choices\":[";
        if (f.selection) {
            for (std::size_t i = 0; i < f.selection->options.size(); ++i) {
                if (i) j.push_back(',');
                j.push_back('"');
                j += b64_encode(f.selection->options[i]);
                j.push_back('"');
            }
        }
        j += "],\"choiceMessages\":[";
        if (f.selection) {
            for (std::size_t i = 0; i < f.selection->messages.size(); ++i) {
                if (i) j.push_back(',');
                j.push_back('"');
                j += b64_encode(f.selection->messages[i]);
                j.push_back('"');
            }
        }
        j += "]";
        if (f.selection) {
            j += ",\"choiceInfo\":[";
            j += std::to_string(f.choice_limit_ms) + "," +
                 std::to_string(f.selection->auto_select) + "," +
                 std::to_string(f.selection->special) + "," +
                 std::to_string(g.runtime()->selected_choices(f.selection->serial)) + "," +
                 std::to_string(f.choice_remaining_ms) + "]";
            j += ",\"choiceTimedOut\":";
            j += (f.choice_timed_out ? "true" : "false");
        } else {
            j += ",\"choiceInfo\":null,\"choiceTimedOut\":false";
        }

        // Places
        const auto places = g.places();
        const auto place_chars = g.place_characters();
        j += ",\"placeMode\":";
        j += std::to_string(static_cast<int>(g.place_mode()));
        j += ",\"places\":[";
        for (std::size_t i = 0; i < places.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(places[i]);
        }
        j += "],\"placeCharacters\":[";
        for (std::size_t i = 0; i < place_chars.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(place_chars[i]);
        }
        j += "]";

        // Dialogue visuals (portraits & cutin rows)
        const auto vis = g.dialogue_visuals();
        if (vis.cutin || !vis.portraits.empty()) {
            j += ",\"visuals\":{\"portraitDepth\":";
            j += std::to_string(vis.portrait_depth);
            j += ",\"cutin\":";
            j += (vis.cutin ? "true" : "false");
            j += ",\"portraits\":[";
            for (std::size_t i = 0; i < vis.portraits.size(); ++i) {
                const auto& s = vis.portraits[i];
                if (i) j.push_back(',');
                j += "{\"imageB64\":\"" + b64_encode(s.image) +
                     "\",\"x\":" + std::to_string(s.x) +
                     ",\"y\":" + std::to_string(s.y) +
                     ",\"w\":" + std::to_string(s.width) +
                     ",\"h\":" + std::to_string(s.height) +
                     ",\"type\":" + std::to_string(s.animation_type) +
                     ",\"frames\":" + std::to_string(s.frames) +
                     ",\"speed\":" + std::to_string(s.speed) +
                     ",\"waitMin\":" + std::to_string(s.wait_min) +
                     ",\"waitMax\":" + std::to_string(s.wait_max) + "}";
            }
            j += "],\"rows\":[";
            for (std::size_t i = 0; i < vis.rows.size(); ++i) {
                const auto& r = vis.rows[i];
                if (i) j.push_back(',');
                j += "{\"positioned\":";
                j += (r.positioned ? "true" : "false");
                j += ",\"x\":" + std::to_string(r.x) +
                     ",\"y\":" + std::to_string(r.y) +
                     ",\"fontDelta\":" + std::to_string(r.font_delta) +
                     ",\"windowType\":" + std::to_string(r.window_type) +
                     ",\"windowX\":" + std::to_string(r.window_x) +
                     ",\"windowY\":" + std::to_string(r.window_y) +
                     ",\"padX\":" + std::to_string(r.pad_x) +
                     ",\"padY\":" + std::to_string(r.pad_y) +
                     ",\"stepX\":" + std::to_string(r.step_x) +
                     ",\"stepY\":" + std::to_string(r.step_y) +
                     ",\"windowRows\":" + std::to_string(r.window_rows) +
                     ",\"windowColor\":" + std::to_string(r.window_color) +
                     ",\"windowImageB64\":\"" + b64_encode(r.window_image) + "\"}";
            }
            j += "]}";
        } else {
            j += ",\"visuals\":null";
        }

        // Script modal
        if (f.modal) {
            const auto& m = *f.modal;
            j += ",\"modal\":{\"request\":";
            j += std::to_string(m.request);
            j += ",\"mode\":";
            j += std::to_string(static_cast<int>(m.mode));
            j += ",\"returnMode\":";
            j += std::to_string(m.return_mode ? static_cast<int>(*m.return_mode) : 0);
            j += ",\"page\":";
            j += std::to_string(m.page);
            j += ",\"pages\":";
            j += std::to_string(m.pages);
            j += ",\"group\":";
            j += std::to_string(m.group);
            j += ",\"selection\":";
            j += std::to_string(m.selection);
            j += ",\"balance\":";
            j += std::to_string(m.balance);
            j += ",\"savable\":";
            j += (g.modal_savable() ? "true" : "false");
            j += ",\"args\":[";
            for (std::size_t i = 0; i < m.arguments.size(); ++i) {
                if (i) j.push_back(',');
                j += std::to_string(m.arguments[i]);
            }
            j += "],\"limits\":[";
            for (std::size_t i = 0; i < m.byte_limits.size(); ++i) {
                if (i) j.push_back(',');
                j += std::to_string(m.byte_limits[i]);
            }
            j += "],\"textB64\":[";
            for (std::size_t i = 0; i < m.text.size(); ++i) {
                if (i) j.push_back(',');
                j.push_back('"');
                j += b64_encode(m.text[i]);
                j.push_back('"');
            }
            j += "],\"rows\":[";
            for (std::size_t i = 0; i < m.rows.size(); ++i) {
                const auto& r = m.rows[i];
                if (i) j.push_back(',');
                j += "{\"id\":" + std::to_string(r.id) +
                     ",\"flags\":" + std::to_string(r.flags) +
                     ",\"labelB64\":\"" + b64_encode(r.label) +
                     "\",\"assetB64\":\"" + b64_encode(r.asset) +
                     "\",\"detailB64\":\"" + b64_encode(r.detail) + "\"}";
            }
            j += "]}";
        } else {
            j += ",\"modal\":null";
        }

        j += "}";
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_set_text_length(std::uintptr_t handle, int length, int visible) {
    try {
        const auto prefix = visible < 0 ? std::nullopt : std::optional<std::uint32_t>{static_cast<std::uint32_t>(visible)};
        as_player(handle).game->set_text_length(static_cast<std::uint32_t>(std::max(0, length)), prefix);
    } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE int nnn_text_characters(std::uintptr_t handle, int elapsed_ms) {
    try {
        return static_cast<int>(as_player(handle).game->text_characters(static_cast<std::uint32_t>(std::max(0, elapsed_ms))));
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_request_advance(std::uintptr_t handle) {
    try { return as_player(handle).game->request_advance() ? 1 : 0; }
    catch (...) { return 1; }
}

EMSCRIPTEN_KEEPALIVE int nnn_auto_ready(std::uintptr_t handle, int elapsed_ms, int complete) {
    try { return as_player(handle).game->auto_ready(static_cast<std::uint32_t>(std::max(0, elapsed_ms)), complete != 0) ? 1 : 0; }
    catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_request_film_skip(std::uintptr_t handle) {
    try { return as_player(handle).game->request_film_skip() ? 1 : 0; }
    catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE void nnn_set_skip(std::uintptr_t handle, int enabled) {
    try { as_player(handle).game->set_skip_active(enabled != 0); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_set_ctrl_skip(std::uintptr_t handle, int enabled) {
    try { as_player(handle).game->set_ctrl_skip(enabled != 0); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE int nnn_mark_read(std::uintptr_t handle, std::uint32_t id) {
    try { return as_player(handle).game->runtime()->mark_read(id) ? 1 : 0; }
    catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_shared_config(std::uintptr_t handle, std::int32_t* out28) {
    clear_error();
    try {
        const auto arr = as_player(handle).game->shared_config_snapshot().to_array();
        for (std::size_t i = 0; i < arr.size(); ++i) out28[i] = arr[i];
        return static_cast<int>(arr.size());
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_settings_text_rates(std::uintptr_t handle, std::int32_t* out10) {
    clear_error();
    try {
        const auto& g = *as_player(handle).game;
        for (int i = 0; i < 5; ++i) {
            out10[i] = static_cast<std::int32_t>(g.settings_text_rate(i, false));
            out10[i + 5] = static_cast<std::int32_t>(g.settings_text_rate(i, true));
        }
        return 10;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_display_parameters_json(std::uintptr_t handle) {
    clear_error();
    try {
        const auto& g = *as_player(handle).game;
        std::string j = "[";
        bool first = true;
        for (nnn::Word id = 0; id < nnn::NNNPARAM_CHARAVOICEVOLUME + nnn::runtime_character_volume_count; ++id) {
            if (!nnn::RuntimeParameters::contains(id)) continue;
            if (!first) j.push_back(',');
            first = false;
            const auto val = (id == nnn::NNNPARAM_AUTOSPEEDSLIDER) ? g.settings_auto_speed() : g.get_system_parameter(id);
            j += std::to_string(id) + "," + std::to_string(val);
        }
        j.push_back(']');
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_set_parameters(std::uintptr_t handle, const std::int32_t* pairs, int count) {
    clear_error();
    try {
        if (!pairs || count < 0 || (count & 1) != 0) return 0;
        std::vector<std::pair<nnn::Word, nnn::Value>> vals;
        vals.reserve(static_cast<std::size_t>(count / 2));
        for (int i = 0; i < count; i += 2) {
            if (pairs[i] < 0) continue;
            vals.emplace_back(static_cast<nnn::Word>(pairs[i]), pairs[i + 1]);
        }
        return as_player(handle).game->update_system_parameters(vals) ? 1 : 0;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_auxiliary_state(std::uintptr_t handle, std::int32_t* out36) {
    clear_error();
    try {
        const auto ctx = as_player(handle).game->runtime();
        out36[0] = ctx->system_voice_selection();
        out36[1] = ctx->message_window();
        const auto flags = ctx->voice_off();
        for (std::size_t i = 0; i < flags.size(); ++i) {
            out36[i + 2] = static_cast<std::int32_t>(flags[i]);
        }
        const auto cursors = ctx->cursor_variants();
        out36[34] = cursors[0];
        out36[35] = cursors[1];
        return 36;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_set_auxiliary_state(std::uintptr_t handle, const std::int32_t* pairs, int count) {
    clear_error();
    try {
        if (!pairs || count < 0 || (count & 1) != 0) return 0;
        auto& g = *as_player(handle).game;
        const auto ctx = g.runtime();
        auto theme = ctx->system_voice_selection();
        auto win = ctx->message_window();
        auto flags = ctx->voice_off();
        bool tc = false, wc = false, fc = false;
        for (int i = 0; i < count; i += 2) {
            const int idx = pairs[i];
            const int val = pairs[i + 1];
            if (idx == 0) {
                if (val >= 0 && static_cast<unsigned>(val) < g.audio().system_voice_selection_count()) {
                    theme = val;
                    tc = true;
                }
            } else if (idx == 1) {
                win = val;
                wc = true;
            } else if (idx >= 2 && idx < 34) {
                flags[static_cast<std::size_t>(idx - 2)] = static_cast<nnn::Word>(val);
                fc = true;
            }
        }
        if (tc) ctx->set_system_voice_selection(theme);
        if (wc) ctx->set_message_window(win);
        if (fc) ctx->set_voice_off(flags);
        g.apply_runtime_parameters();
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

// Backlog export as JSON.
EMSCRIPTEN_KEEPALIVE int nnn_backlog_json(std::uintptr_t handle) {
    clear_error();
    try {
        const auto& history = as_player(handle).game->backlog();
        std::string j = "[";
        for (std::size_t i = 0; i < history.size(); ++i) {
            const auto& row = history[i];
            if (i) j.push_back(',');
            j += "{\"speakerB64\":\"" + b64_encode(row.speaker) +
                 "\",\"bodyB64\":\"" + b64_encode(dialogue_body(row.text, row.speaker)) +
                 "\",\"color\":" + std::to_string(row.color) +
                 ",\"configText\":" + (row.configuration_text ? "true" : "false") +
                 ",\"jumpId\":" + std::to_string(row.jump_id) +
                 ",\"voices\":[";
            bool vfirst = true;
            for (const auto& v : row.voices) {
                if (v.empty()) continue;
                if (!vfirst) j.push_back(',');
                vfirst = false;
                j.push_back('"');
                j += b64_encode(v);
                j.push_back('"');
            }
            j += "]}";
        }
        j.push_back(']');
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_capture_backlog_jump(std::uintptr_t handle, int cursor) {
    try { as_player(handle).game->capture_backlog_jump(static_cast<unsigned>(std::max(0, cursor))); }
    catch (...) {}
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_backlog_jump(std::uintptr_t handle, std::uint32_t id_lo, std::uint32_t id_hi, std::int32_t* out_meta) {
    clear_error();
    try {
        auto& p = as_player(handle);
        const std::uint64_t id = (static_cast<std::uint64_t>(id_hi) << 32U) | id_lo;
        const auto plan = p.game->backlog_jump(id);
        if (!plan.journal_cursor) return 0;
        if (!p.game->restore_backlog_jump(id, plan.journal_cursor)) return 0;
        p.repaint = true;
        sync_surface(p);
        if (out_meta) fill_meta(p, out_meta);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_replay_backlog_voice(std::uintptr_t handle, const char* name_bytes, int name_len) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return;
        as_player(handle).game->audio().replay_backlog_voice(std::string(name_bytes, static_cast<std::size_t>(name_len)));
    } catch (...) {}
}

// Modals & native panels
EMSCRIPTEN_KEEPALIVE int nnn_open_modal(std::uintptr_t handle, int mode, int caller) {
    clear_error();
    try {
        auto& p = as_player(handle);
        if (!p.title && !p.game->menu_extension_enabled(static_cast<nnn::RuntimeMode>(mode))) return 0;
        return p.game->open_modal(static_cast<nnn::RuntimeMode>(mode), static_cast<nnn::RuntimeMode>(caller), p.title) ? 1 : 0;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_act_modal(std::uintptr_t handle, int request, int action, int value) {
    clear_error();
    try {
        auto& p = as_player(handle);
        const int res = p.game->act_modal(request, action, value);
        if (res == 5 && p.title) {
            p.title = false;
            p.back_script.clear();
            p.static_title = {};
            p.repaint = true;
        }
        return res;
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_complete_modal(
    std::uintptr_t handle,
    int request,
    int accepted,
    int elapsed,
    const char* field0,
    int len0,
    const char* field1,
    int len1,
    int field_count
) {
    clear_error();
    try {
        std::vector<std::string> vals;
        if (field_count >= 1) {
            vals.emplace_back(field0 && len0 > 0 ? field0 : "", static_cast<std::size_t>(std::max(0, len0)));
        }
        if (field_count >= 2) {
            vals.emplace_back(field1 && len1 > 0 ? field1 : "", static_cast<std::size_t>(std::max(0, len1)));
        }
        return as_player(handle).game->complete_modal(request, accepted != 0, static_cast<unsigned>(std::max(0, elapsed)), vals) ? 1 : 0;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_abort_modal(std::uintptr_t handle, int request, const char* reason) {
    clear_error();
    try {
        return as_player(handle).game->abort_modal(request, reason ? reason : "cancelled");
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_advance_modal(std::uintptr_t handle, int request, int frames) {
    try {
        if (request > 0 && frames > 0) {
            as_player(handle).game->advance_modal(request, static_cast<unsigned>(std::min(frames, 64)));
        }
    } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_native_panel_input(std::uintptr_t handle, int x, int y, int click, int cancel) {
    try { as_player(handle).game->native_panel_input(x, y, click != 0, cancel != 0); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE int nnn_take_native_panel_menu(std::uintptr_t handle) {
    try { return as_player(handle).game->take_native_panel_menu(); } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_resume_native_panel(std::uintptr_t handle) {
    try {
        auto& p = as_player(handle);
        if (!p.game->resume_native_panel()) return 0;
        p.repaint = true;
        return 1;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_complete_minigame(std::uintptr_t handle, int number) {
    try {
        return (number >= 0 && number < 64 && as_player(handle).game->complete_minigame(static_cast<unsigned>(number))) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_menu_extension_enabled(std::uintptr_t handle, int mode) {
    try {
        if (mode < 1 || mode > 49) return 0;
        return as_player(handle).game->menu_extension_enabled(static_cast<nnn::RuntimeMode>(mode)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

// Variables & audio feedback
EMSCRIPTEN_KEEPALIVE int nnn_menu_variable(std::uintptr_t handle, const char* name_bytes, int name_len) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return 0;
        auto& p = as_player(handle);
        return p.game->named_variable(std::string(name_bytes, static_cast<std::size_t>(name_len)), p.title);
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_gallery_variable(std::uintptr_t handle, const char* name_bytes, int name_len) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return 0;
        return as_player(handle).game->named_variable(std::string(name_bytes, static_cast<std::size_t>(name_len)));
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_set_story_variable(std::uintptr_t handle, const char* name_bytes, int name_len, int value) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return 0;
        return as_player(handle).game->set_story_variable(std::string(name_bytes, static_cast<std::size_t>(name_len)), value) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_voice_role_heard(std::uintptr_t handle, int character) {
    try { return as_player(handle).game->runtime()->voice_role_heard(character) ? 1 : 0; }
    catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_music_number(std::uintptr_t handle, const char* name_bytes, int name_len) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return 0;
        return as_player(handle).game->audio().music_number(std::string(name_bytes, static_cast<std::size_t>(name_len)));
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE void nnn_play_system_se(std::uintptr_t handle, int id) {
    try { if (id >= 0) as_player(handle).game->audio().play_system_se(static_cast<unsigned>(id)); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_play_button_voice(std::uintptr_t handle, int id) {
    try { if (id >= 0) as_player(handle).game->audio().play_button_voice(static_cast<unsigned>(id)); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_play_config_feedback(std::uintptr_t handle, int slider, int pos, int steps) {
    try { if (slider >= 0) as_player(handle).game->audio().play_config_feedback(static_cast<unsigned>(slider), pos, steps); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_menu_music(std::uintptr_t handle, int number, int plays, int volume, int fade, int restart) {
    try { as_player(handle).game->audio().play_menu_music(number, plays, volume, fade, restart != 0); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_play_gallery_music(std::uintptr_t handle, const char* name_bytes, int name_len, int plays, int volume) {
    try {
        if (!name_bytes || name_len <= 0 || name_len > 255) return;
        as_player(handle).game->audio().play_music_preview(std::string(name_bytes, static_cast<std::size_t>(name_len)), plays, volume);
    } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_stop_gallery_music(std::uintptr_t handle) {
    try { as_player(handle).game->audio().stop_music_preview(); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_pause_gallery_music(std::uintptr_t handle, int paused) {
    try { as_player(handle).game->audio().pause_music_preview(paused != 0); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_set_listen_bgm_param(std::uintptr_t handle, int mode, int number) {
    try { as_player(handle).game->set_listen_bgm_param(mode, number); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_gallery_music_volume(std::uintptr_t handle, int volume) {
    try { as_player(handle).game->audio().set_music_preview_volume(volume); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_suspend_script_audio(std::uintptr_t handle) {
    try { as_player(handle).game->audio().suspend_script_audio(); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_restart_loop_script_audio(std::uintptr_t handle) {
    try { as_player(handle).game->audio().restart_loop_script_audio(); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_stop_script_audio(std::uintptr_t handle) {
    try { as_player(handle).game->audio().stop_script_audio(); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE void nnn_inherit_menu_music(std::uintptr_t target_handle, std::uintptr_t prev_handle) {
    try { as_player(target_handle).game->audio().inherit_music(as_player(prev_handle).game->audio()); } catch (...) {}
}

EMSCRIPTEN_KEEPALIVE int nnn_legacy_volume_defaults(std::uintptr_t handle) {
    try { return as_player(handle).game->runtime()->legacy_volume_defaults() ? 1 : 0; } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_uses_xaudio2(std::uintptr_t handle) {
    try { return as_player(handle).game->runtime()->routing().use_xaudio2 ? 1 : 0; } catch (...) { return 0; }
}

// Audio pull: interleaved stereo float32 PCM for AudioWorklet.
EMSCRIPTEN_KEEPALIVE int nnn_pull_audio_f32(std::uintptr_t handle, float* out_stereo, int frames) {
    if (!handle || !out_stereo || frames <= 0) return 0;
    try {
        auto& p = as_player(handle);
        const std::size_t samples = static_cast<std::size_t>(frames) * 2U;
        if (p.pcm_scratch.size() < samples) p.pcm_scratch.resize(samples);
        p.game->audio().pull(p.pcm_scratch.data(), static_cast<std::size_t>(frames));
        constexpr float kScale = 1.0f / 32768.0f;
        for (std::size_t i = 0; i < samples; ++i) {
            out_stereo[i] = static_cast<float>(p.pcm_scratch[i]) * kScale;
        }
        return frames;
    } catch (...) {
        std::memset(out_stereo, 0, static_cast<std::size_t>(frames) * 2U * sizeof(float));
        return frames;
    }
}

// PC Story Save export / restore / inspect + Emberfall progress serialization.
EMSCRIPTEN_KEEPALIVE int nnn_export_pc_save(std::uintptr_t handle, const std::uint32_t* argb_pixels, int w, int h) {
    clear_error();
    try {
        auto& p = as_player(handle);
        std::vector<nnn::Byte> data;
        if (argb_pixels && w > 0 && h > 0 && w <= 512 && h <= 512) {
            std::vector<std::uint32_t> px(argb_pixels, argb_pixels + static_cast<std::size_t>(w) * h);
            data = p.game->export_pc_save(px, w, h);
        } else {
            data = p.game->export_presented_pc_save();
        }
        set_buf_bytes(data.data(), data.size());
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_pc_save(
    std::uintptr_t handle,
    const std::uint8_t* bytes,
    int len,
    std::uintptr_t previous_handle,
    std::int32_t* out_meta
) {
    clear_error();
    try {
        if (!bytes || len <= 0 || len > 16 * 1024 * 1024) throw std::invalid_argument("Invalid PC save length");
        auto& p = as_player(handle);
        std::vector<nnn::Byte> data(bytes, bytes + len);
        p.game->load_pc_save_candidate(data, previous_handle ? as_player(previous_handle).game.get() : nullptr);
        p.title = false;
        p.back_script.clear();
        p.static_title = {};
        p.repaint = true;
        sync_surface(p);
        if (out_meta) fill_meta(p, out_meta);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_inspect_pc_save_json(const std::uint8_t* bytes, int len, int picture_budget) {
    clear_error();
    try {
        if (!bytes || len <= 0 || len > 16 * 1024 * 1024) throw std::invalid_argument("Invalid PC save length");
        std::vector<nnn::Byte> data(bytes, bytes + len);
        auto preview = GameSession::inspect_pc_save(data, static_cast<std::size_t>(std::max(0, picture_budget)));
        std::string j = "{\"time\":[";
        for (std::size_t i = 0; i < preview.time.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(preview.time[i]);
        }
        j += "],\"artwork\":" + std::to_string(preview.artwork) +
             ",\"width\":" + std::to_string(preview.width) +
             ",\"height\":" + std::to_string(preview.height) +
             ",\"summaryB64\":\"" + b64_encode(preview.summary) + "\"";
        if (!preview.pixels.empty() && preview.width > 0 && preview.height > 0) {
            // Convert ARGB uint32 -> RGBA bytes for canvas ImageData.
            std::vector<std::uint8_t> rgba(preview.pixels.size() * 4U);
            for (std::size_t i = 0; i < preview.pixels.size(); ++i) {
                const std::uint32_t c = preview.pixels[i];
                rgba[i * 4 + 0] = static_cast<std::uint8_t>((c >> 16U) & 255U);
                rgba[i * 4 + 1] = static_cast<std::uint8_t>((c >> 8U) & 255U);
                rgba[i * 4 + 2] = static_cast<std::uint8_t>(c & 255U);
                rgba[i * 4 + 3] = 255U;
            }
            j += ",\"rgbaB64\":\"" + b64_encode(rgba.data(), rgba.size()) + "\"";
        } else {
            j += ",\"rgbaB64\":null";
        }
        j += "}";
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_save_slot_art(std::uintptr_t handle) {
    try { return as_player(handle).game->save_slot_art(); } catch (...) { return 0; }
}

// Global progress export / import (read lines, gallery, system vars, script progress, runtime text, optional progress, chart progress).
EMSCRIPTEN_KEEPALIVE int nnn_export_progress_json(std::uintptr_t handle) {
    clear_error();
    try {
        const auto ctx = as_player(handle).game->runtime();
        std::string j = "{\"galleryRev\":";
        j += std::to_string(ctx->gallery_revision());

        const auto read_ids = ctx->snapshot_read();
        j += ",\"read\":[";
        for (std::size_t i = 0; i < read_ids.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(read_ids[i]);
        }

        const auto gallery_ids = ctx->snapshot_gallery();
        j += "],\"gallery\":[";
        for (std::size_t i = 0; i < gallery_ids.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(gallery_ids[i]);
        }

        const auto sysvars = ctx->system_variables();
        j += "],\"sysvars\":[";
        for (std::size_t i = 0; i < sysvars.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(sysvars[i]);
        }

        const auto sprog = ctx->script_progress();
        j += "],\"scriptProgress\":[";
        for (std::size_t i = 0; i < sprog.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(sprog[i]);
        }

        const auto rtext = ctx->runtime_text();
        j += "],\"runtimeText\":[\"" + b64_encode(rtext.surname) + "\",\"" + b64_encode(rtext.given_name) + "\"";
        for (const auto& rep : rtext.system_replacements) {
            j += ",\"" + b64_encode(rep) + "\"";
        }

        const auto opt = ctx->optional_progress_view();
        j += "],\"optTerms\":[";
        for (std::size_t i = 0; i < opt->terms.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(opt->terms[i]);
        }
        j += "],\"optVoice\":[";
        for (std::size_t i = 0; i < opt->voice_words.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(opt->voice_words[i]);
        }
        j += "],\"optVoiceRole\":[";
        for (std::size_t i = 0; i < opt->voice_role_words.size(); ++i) {
            if (i) j.push_back(',');
            j += std::to_string(opt->voice_role_words[i]);
        }
        j += "]}";
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_read_state(std::uintptr_t handle, const std::uint32_t* ids, int count) {
    try {
        if (!ids || count < 0) return 0;
        std::vector<nnn::Word> v(ids, ids + count);
        return as_player(handle).game->runtime()->restore_read(v) ? 1 : 0;
    } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_merge_gallery(std::uintptr_t handle, const std::uint32_t* keys, int count) {
    try {
        if (!keys || count < 0) return 0;
        std::vector<nnn::Word> v(keys, keys + count);
        return as_player(handle).game->runtime()->merge_gallery(v) ? 1 : 0;
    } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_set_system_variables(std::uintptr_t handle, const std::int32_t* vals, int count) {
    try {
        nnn::SystemVariables sv{};
        if (!vals || count != static_cast<int>(sv.size())) return 0;
        std::copy_n(vals, sv.size(), sv.begin());
        as_player(handle).game->runtime()->set_system_variables(sv);
        return 1;
    } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_set_script_progress(std::uintptr_t handle, const std::int32_t* vals, int count) {
    try {
        nnn::ScriptProgress sp{};
        if (!vals || count != static_cast<int>(sp.size())) return 0;
        std::copy_n(vals, sp.size(), sp.begin());
        as_player(handle).game->runtime()->set_script_progress(sp);
        return 1;
    } catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE std::uint32_t nnn_gallery_revision(std::uintptr_t handle) {
    try { return static_cast<std::uint32_t>(as_player(handle).game->runtime()->gallery_revision()); }
    catch (...) { return 0; }
}

EMSCRIPTEN_KEEPALIVE int nnn_music_wave(std::uintptr_t handle, float* out_samples, int count) {
    try {
        if (!out_samples || count < 64 || count > 1024) return 0;
        return as_player(handle).game->audio().music_wave(out_samples, static_cast<std::size_t>(count)) ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_snapshot(std::uintptr_t handle) {
    clear_error();
    try {
        auto& p = as_player(handle);
        const auto data = p.game->snapshot();
        set_buf_bytes(data.data(), data.size());
        return static_cast<int>(g_buf.size());
    } catch (const std::exception& e) {
        set_error(e);
        return -1;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_snapshot(std::uintptr_t handle, const std::uint8_t* bytes, int len, std::int32_t* out_meta) {
    clear_error();
    try {
        if (!bytes || len <= 0 || static_cast<std::size_t>(len) > nnn::snapshot::max_bytes) {
            throw std::invalid_argument("Invalid snapshot length");
        }
        auto& p = as_player(handle);
        nnn::snapshot::Bytes data(bytes, bytes + len);
        p.game->restore_snapshot(data, {}, false, false, false);
        p.title = false;
        p.back_script.clear();
        p.static_title = {};
        p.repaint = true;
        sync_surface(p);
        if (out_meta) fill_meta(p, out_meta);
        return 1;
    } catch (const std::exception& e) {
        set_error(e);
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_optional_progress(
    std::uintptr_t handle,
    const std::uint32_t* terms,
    int term_count,
    const std::uint32_t* voice_words,
    int voice_count,
    const std::uint32_t* role_words,
    int role_count
) {
    try {
        nnn::RuntimeOptionalProgress state;
        const auto runtime = as_player(handle).game->runtime();
        if (terms && term_count == static_cast<int>(state.terms.size())) {
            std::copy_n(terms, state.terms.size(), state.terms.begin());
        }
        if (voice_words && voice_count == static_cast<int>(state.voice_words.size())) {
            std::copy_n(voice_words, state.voice_words.size(), state.voice_words.begin());
        }
        state.voice_role_words = runtime->optional_progress_view()->voice_role_words;
        if (role_words && role_count == static_cast<int>(state.voice_role_words.size())) {
            for (std::size_t i = 0; i < state.voice_role_words.size(); ++i) {
                state.voice_role_words[i] |= role_words[i];
            }
        }
        runtime->restore_optional_progress(state);
        return 1;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_restore_runtime_text_field(
    std::uintptr_t handle,
    int index,
    const char* bytes,
    int len
) {
    try {
        auto& g = *as_player(handle).game;
        auto text = g.runtime()->runtime_text();
        std::string val = (bytes && len > 0) ? std::string(bytes, static_cast<std::size_t>(len)) : std::string{};
        if (index == 0) text.surname = std::move(val);
        else if (index == 1) text.given_name = std::move(val);
        else if (index >= 2 && static_cast<std::size_t>(index - 2) < text.system_replacements.size()) {
            text.system_replacements[static_cast<std::size_t>(index - 2)] = std::move(val);
        } else {
            return 0;
        }
        if (!g.runtime()->restore_runtime_text(std::move(text), true)) return 0;
        g.sync_runtime_names();
        return 1;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_pc_save_date_variables(const char* root_utf8, std::int32_t* out2) {
    try {
        if (!root_utf8 || !root_utf8[0] || !out2) return 0;
        const auto vars = GameSession::pc_save_date_variables(std::filesystem::u8path(root_utf8));
        out2[0] = vars[0];
        out2[1] = vars[1];
        return 1;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_current_pc_system_save_format(std::uintptr_t handle, std::int32_t* out2) {
    try {
        if (!out2) return 0;
        const auto fmt = as_player(handle).game->pc_system_save_format();
        out2[0] = fmt[0];
        out2[1] = fmt[1];
        return 1;
    } catch (...) {
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE int nnn_session_stats_json(std::uintptr_t handle) {
    try {
        const auto s = as_player(handle).game->stats();
        const auto a = as_player(handle).game->audio().stats();
        std::string j = "{\"cacheHits\":" + std::to_string(s.cache_hits) +
                        ",\"decodes\":" + std::to_string(s.decodes) +
                        ",\"packedReads\":" + std::to_string(s.packed_reads) +
                        ",\"looseReads\":" + std::to_string(s.loose_reads) +
                        ",\"draws\":" + std::to_string(s.draws) +
                        ",\"audioDecoded\":" + std::to_string(a.decoded) + "}";
        set_buf_string(j);
        return static_cast<int>(g_buf.size());
    } catch (...) {
        return -1;
    }
}

} // extern "C"
