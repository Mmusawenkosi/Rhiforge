// SPDX-License-Identifier: Apache-2.0
// RhiForge - logging.
//
// The library never talks to a logging framework directly. Everything it reports goes through RHI_LOG_* to ONE
// replaceable sink; by default that is stdout (trace / info) and stderr (warn / error). An application installs
// its own sink once, at startup, to route the messages into spdlog, a file, an in-game console, ...:
//
//     rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) { /* forward */ });
//
// Messages use std::format syntax ("{}", "{:08X}", "{:.1f}"). Toolchains without <format> get a small built-in
// formatter that understands the same common specs, so call sites do not change.
#pragma once

#include "RHI/Export.hpp"

#include <cstdint>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#if !defined(RHI_LOG_FORCE_FALLBACK) && defined(__has_include)
    #if __has_include(<format>)
        #include <format>
    #endif
#endif
#if defined(__cpp_lib_format) && !defined(RHI_LOG_FORCE_FALLBACK)
    #define RHI_LOG_HAS_STD_FORMAT 1
#else
    #define RHI_LOG_HAS_STD_FORMAT 0
#endif

namespace rhi {
    enum class LogLevel : uint8_t { Trace, Info, Warn, Error };

    using LogSink = std::function<void(LogLevel, std::string_view)>;

    // Installs the sink every RHI message goes to. An empty function restores the default stdout / stderr sink.
    // Thread-safe; messages can arrive from any thread that uses the library.
    RHI_API void SetLogSink(LogSink sink);

    // Messages below this level are dropped before formatting reaches the sink. Default: everything (Trace).
    RHI_API void SetLogLevel(LogLevel minimum);
    [[nodiscard]] RHI_API LogLevel GetLogLevel();

    [[nodiscard]] RHI_API const char* LogLevelName(LogLevel level);

    // Delivers an already formatted message (what RHI_LOG_* ends up calling).
    RHI_API void Log(LogLevel level, std::string_view message);

    namespace detail {
        template <class T> struct IsCString : std::bool_constant<std::is_same_v<std::decay_t<T>, const char*> ||
                                                                  std::is_same_v<std::decay_t<T>, char*>> {};

        // Call sites were written against spdlog/fmt, which printed enums as their integer value and raw pointers as
        // addresses. std::format accepts neither, so both are normalised here and every existing message keeps working.
        template <class T>
        decltype(auto) Normalize(const T& v) {
            using D = std::remove_cv_t<T>;
            if constexpr (std::is_enum_v<D>) return static_cast<std::underlying_type_t<D>>(v);
            else if constexpr (std::is_pointer_v<D> && !IsCString<D>::value) return static_cast<const void*>(v);
            else return (v);
        }

#if !RHI_LOG_HAS_STD_FORMAT
        // Minimal std::format look-alike: "{}", "{:spec}", "{{" "}}"; spec = [<|>|^][#][0][width][.precision][x|X|d|f|s].
        // Enough for every message the library emits; unknown specs fall back to plain streaming.
        struct Spec { bool alt = false, zero = false; int width = 0, precision = -1; char type = 0, align = 0; };

        inline Spec ParseSpec(std::string_view s) {
            Spec sp; size_t i = 0;
            if (i < s.size() && (s[i] == '<' || s[i] == '>' || s[i] == '^')) sp.align = s[i++];
            if (i < s.size() && s[i] == '#') { sp.alt = true; ++i; }
            if (i < s.size() && s[i] == '0') { sp.zero = true; ++i; }
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') sp.width = sp.width * 10 + (s[i++] - '0');
            if (i < s.size() && s[i] == '.') { ++i; sp.precision = 0; while (i < s.size() && s[i] >= '0' && s[i] <= '9') sp.precision = sp.precision * 10 + (s[i++] - '0'); }
            if (i < s.size()) sp.type = s[i];
            return sp;
        }

        template <class T>
        void WriteArg(std::ostringstream& os, const Spec& sp, const T& v) {
            using D = std::remove_cv_t<std::remove_reference_t<T>>;
            std::ostringstream tmp;
            if constexpr (std::is_same_v<D, bool>) { tmp << (v ? "true" : "false"); }
            else if constexpr (std::is_integral_v<D> && !std::is_same_v<D, char>) {
                if (sp.type == 'x' || sp.type == 'X') {
                    if (sp.alt) tmp << (sp.type == 'X' ? "0X" : "0x");
                    tmp << std::hex; if (sp.type == 'X') tmp << std::uppercase;
                    using U = std::make_unsigned_t<D>;
                    if constexpr (std::is_signed_v<D>) { if (v < 0) tmp << '-'; tmp << static_cast<unsigned long long>(v < 0 ? U(0) - static_cast<U>(v) : static_cast<U>(v)); }
                    else tmp << static_cast<unsigned long long>(v);
                } else tmp << +v;
            } else if constexpr (std::is_floating_point_v<D>) {
                if (sp.precision >= 0) {
                    tmp << std::fixed;
                    tmp.precision(sp.precision);
                }
                tmp << v;
            } else if constexpr (std::is_same_v<D, const void*> || std::is_same_v<D, void*>) {
                tmp << "0x" << std::hex << reinterpret_cast<uintptr_t>(v);
            } else tmp << v;
            std::string text = tmp.str();
            if (static_cast<int>(text.size()) < sp.width) {
                const size_t pad = static_cast<size_t>(sp.width) - text.size();
                if (sp.zero && std::is_arithmetic_v<D>) {
                    size_t at = (!text.empty() && text[0] == '-') ? 1 : 0;
                    if (sp.alt && text.size() > at + 1 && text[at] == '0' && (text[at + 1] == 'x' || text[at + 1] == 'X')) at += 2;
                    text.insert(at, pad, '0');
                } else {
                    const bool right = sp.align == '>' || (sp.align == 0 && std::is_arithmetic_v<D>);
                    if (sp.align == '^') { text.insert(0, pad / 2, ' '); text.append(pad - pad / 2, ' '); }
                    else if (right) text.insert(0, pad, ' ');
                    else text.append(pad, ' ');
                }
            }
            os << text;
        }

        template <class... Args>
        std::string FormatFallback(std::string_view fmt, const Args&... args) {
            std::ostringstream os;
            using Writer = void (*)(std::ostringstream&, const Spec&, const void*);
            const Writer writers[] = {
                +[](std::ostringstream& o, const Spec& s, const void* p) { WriteArg(o, s, *static_cast<const Args*>(p)); }..., nullptr};
            const void* ptrs[] = {static_cast<const void*>(&args)..., nullptr};
            size_t next = 0;
            for (size_t i = 0; i < fmt.size(); ++i) {
                const char c = fmt[i];
                if (c == '{' && i + 1 < fmt.size() && fmt[i + 1] == '{') { os << '{'; ++i; }
                else if (c == '}' && i + 1 < fmt.size() && fmt[i + 1] == '}') { os << '}'; ++i; }
                else if (c == '{') {
                    const size_t close = fmt.find('}', i);
                    if (close == std::string_view::npos) { os << fmt.substr(i); break; }
                    std::string_view inner = fmt.substr(i + 1, close - i - 1);
                    Spec sp; if (!inner.empty() && inner[0] == ':') sp = ParseSpec(inner.substr(1));
                    if (next < sizeof...(Args)) { writers[next](os, sp, ptrs[next]); ++next; } else os << "{?}";
                    i = close;
                } else os << c;
            }
            return os.str();
        }
#endif
    } // namespace detail

    // Formats and delivers. With <format> the format string is checked at compile time, exactly as before.
#if RHI_LOG_HAS_STD_FORMAT
    template <class... Args>
    void LogF(LogLevel level, std::format_string<decltype(detail::Normalize(std::declval<const Args&>()))...> fmt, const Args&... args) {
        if (level < GetLogLevel()) return;
        Log(level, std::format(fmt, detail::Normalize(args)...));
    }
#else
    template <class... Args>
    void LogF(LogLevel level, std::string_view fmt, const Args&... args) {
        if (level < GetLogLevel()) return;
        Log(level, detail::FormatFallback(fmt, detail::Normalize(args)...));
    }
#endif
} // namespace rhi

#define RHI_LOG_TRACE(...) ::rhi::LogF(::rhi::LogLevel::Trace, __VA_ARGS__)
#define RHI_LOG_INFO(...)  ::rhi::LogF(::rhi::LogLevel::Info, __VA_ARGS__)
#define RHI_LOG_WARN(...)  ::rhi::LogF(::rhi::LogLevel::Warn, __VA_ARGS__)
#define RHI_LOG_ERROR(...) ::rhi::LogF(::rhi::LogLevel::Error, __VA_ARGS__)
