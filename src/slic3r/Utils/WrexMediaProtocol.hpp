#pragma once

// Source-only native camera decoder. WRC1 is a binary pull response on a
// dedicated media pipe, not a command, job identity or control authorization.
// The caller must enforce one outstanding pull and a separate I/O deadline.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::WrexMedia {
inline constexpr std::size_t header_size = 49;
inline constexpr std::size_t max_jpeg = 384 * 1024;
inline constexpr auto pull_deadline = std::chrono::seconds(5);
inline constexpr auto frame_max_age = std::chrono::seconds(20);
using Clock = std::chrono::steady_clock;
using Id = std::array<std::uint8_t, 16>;
enum class State : std::uint8_t { Connecting, Preview, Unavailable, Stale, Stopping, Stopped, Disabled };

inline void require(bool value)
{
    if (!value) throw std::runtime_error("Invalid WREX media packet");
}

inline Id id_from_hex(const std::string& text)
{
    require(text.size() == 32);
    auto digit = [](char c) {
        require((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
        return c <= '9' ? c - '0' : c - 'a' + 10;
    };
    Id result{};
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = std::uint8_t((digit(text[2*i]) << 4) | digit(text[2*i+1]));
    return result;
}

struct Header {
    Id profile, instance;
    std::uint64_t sequence;
    State state;
    std::uint32_t length;
};

inline Header parse_header(const std::array<std::uint8_t, header_size>& bytes,
                           const Id& profile, const Id& instance)
{
    require(bytes[0]=='W' && bytes[1]=='R' && bytes[2]=='C' && bytes[3]=='1');
    Header h{};
    std::copy_n(bytes.begin()+4, 16, h.profile.begin());
    std::copy_n(bytes.begin()+20, 16, h.instance.begin());
    require(h.profile == profile && h.instance == instance);
    for (std::size_t i=36; i<44; ++i)
        h.sequence = (h.sequence << 8) | bytes[i];
    require(bytes[44] <= std::uint8_t(State::Disabled));
    h.state = State(bytes[44]);
    for (std::size_t i=45; i<49; ++i)
        h.length = (h.length << 8) | bytes[i];
    require(h.length <= max_jpeg);
    require((h.state == State::Preview) == (h.length != 0));
    require(h.state != State::Preview || h.sequence != 0);
    return h;
}

struct Dimensions { std::uint16_t width, height; };

// Bound the actual JPEG SOF before allocating decoder output. A structurally
// plausible SOF is NOT proof of a valid image; the GUI must still decode with
// JPEG-only selection and must reject unsuccessful/inconsistent decode.
inline std::optional<Dimensions> dimensions(const std::vector<std::uint8_t>& b)
{
    const auto n = b.size();
    if (n < 20 || n > max_jpeg || b[0]!=255 || b[1]!=216 || b[n-2]!=255 || b[n-1]!=217)
        return std::nullopt;
    auto word = [&](std::size_t i) { return std::uint16_t((std::uint16_t(b[i]) << 8) | b[i+1]); };
    for (std::size_t i=2; i+3<n;) {
        if (b[i]!=255) return std::nullopt;
        while (i<n && b[i]==255) ++i;
        if (i>=n) return std::nullopt;
        const auto marker=b[i++];
        if (marker==217 || marker==218 || i+1>=n) return std::nullopt;
        const auto count=word(i);
        if (count<2 || count>n-i) return std::nullopt;
        if (marker==192 || marker==193 || marker==194) {
            if (count<8) return std::nullopt;
            const auto h=word(i+3), w=word(i+5);
            if (!w || !h || w>2560 || h>1440) return std::nullopt;
            return Dimensions{w,h};
        }
        i+=count;
    }
    return std::nullopt;
}

struct Frame {
    State state = State::Connecting;
    std::vector<std::uint8_t> jpeg;
    std::optional<Dimensions> size;
};

// A single generation belongs to the selected ephemeral session (not the
// stable saved record). Call on the media worker; deliver a copy tagged with
// the same generation. A duplicate must never extend frame freshness.
class Receiver {
public:
    Receiver(Id profile, Id instance) : m_profile(profile), m_instance(instance) {}

    bool accept(const Header& h, std::vector<std::uint8_t> jpeg,
                Clock::time_point requested, Clock::time_point now)
    {
        if (m_closed || h.profile!=m_profile || h.instance!=m_instance ||
            requested>now || now-requested>pull_deadline ||
            (m_sequence && h.sequence<*m_sequence))
            return false;
        require(h.length==jpeg.size() && h.length<=max_jpeg);
        if (h.state==State::Preview) {
            require(h.sequence!=0);
            if (m_sequence && h.sequence==*m_sequence) return false;
            const auto size=dimensions(jpeg);
            require(size.has_value());
            m_frame={h.state,std::move(jpeg),size};
            m_observed=now;
        } else {
            require(jpeg.empty());
            m_frame={h.state,{},std::nullopt};
            m_observed.reset();
        }
        m_sequence=h.sequence;
        return true;
    }

    const Frame& snapshot(Clock::time_point now)
    {
        if (m_observed && now-*m_observed>frame_max_age) {
            m_frame={State::Stale,{},std::nullopt};
            m_observed.reset();
        }
        return m_frame;
    }

    void close()
    {
        m_closed=true;
        m_frame={State::Stopped,{},std::nullopt};
        m_observed.reset();
    }

private:
    Id m_profile, m_instance;
    std::optional<std::uint64_t> m_sequence;
    std::optional<Clock::time_point> m_observed;
    Frame m_frame;
    bool m_closed=false;
};
} // namespace Slic3r::WrexMedia
