#pragma once

// The v1 WREX-C stdio observation contract. No transport, credentials or
// application state live here; the same parser is exercised by unit tests.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace Slic3r::WrexLocal {
using Json = nlohmann::json;
inline constexpr std::size_t max_frame = 64 * 1024;

inline void require(bool condition)
{
    if (!condition)
        throw std::runtime_error("Invalid WREX-C protocol reply");
}

inline bool exact_keys(const Json& value, std::initializer_list<const char*> names)
{
    if (!value.is_object() || value.size() != names.size()) return false;
    for (const auto* name : names)
        if (!value.contains(name)) return false;
    return true;
}

inline bool integer_is(const Json& value, std::uint32_t expected)
{
    return value.is_number_integer() && value == expected;
}

inline Json reply(const std::string& frame, std::uint32_t id)
{
    require(!frame.empty() && frame.size() <= max_frame && frame.back() == '\n' &&
            frame.find('\n') == frame.size() - 1);
    std::vector<std::set<std::string>> objects;
    auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 16);
        if (event == Json::parse_event_t::object_start) objects.emplace_back();
        if (event == Json::parse_event_t::key)
            require(!objects.empty() && objects.back().insert(value.get<std::string>()).second);
        if (event == Json::parse_event_t::object_end) objects.pop_back();
        return true;
    };
    const auto envelope = Json::parse(frame, callback);
    require(exact_keys(envelope, {"version", "id", "ok", "result"}) &&
            integer_is(envelope.at("version"), 1) && integer_is(envelope.at("id"), id) &&
            envelope.at("ok").is_boolean() && envelope.at("ok") == true &&
            envelope.at("result").is_object());
    return envelope.at("result");
}

inline void hello(const Json& value)
{
    require(exact_keys(value, {"protocol", "mode", "providers", "operations", "requiresOperatorHandoff"}) &&
            integer_is(value.at("protocol"), 1) && value.at("mode") == "read_only" &&
            value.at("requiresOperatorHandoff").is_boolean() && value.at("requiresOperatorHandoff") == true &&
            value.at("providers") == Json::array({"moonraker", "flashforge"}) &&
            value.at("operations") == Json::array({"hello", "open", "poll", "close", "shutdown"}));
}

inline std::string opened(const Json& value, const std::string& provider)
{
    require(exact_keys(value, {"sessionId", "mode", "provider"}) &&
            value.at("mode") == "read_only" && value.at("provider") == provider &&
            value.at("sessionId").is_string());
    const auto session = value.at("sessionId").get<std::string>();
    require(session.size() == 32 && std::all_of(session.begin(), session.end(), [](char c) {
        return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
    }));
    return session;
}

inline bool bounded_number(const Json& value, double low, double high)
{
    if (value.is_null()) return true;
    if (!value.is_number()) return false;
    const double n = value.get<double>();
    return n >= low && n <= high;
}

inline bool bounded_text(const Json& value, std::size_t max)
{
    if (value.is_null()) return true;
    if (!value.is_string()) return false;
    const auto& s = value.get_ref<const std::string&>();
    return s.size() <= max && std::all_of(s.begin(), s.end(), [](unsigned char c) {
        return c >= 32 && c != 127;
    });
}

// Return only verified, read-only display fields; reject uncorrelated or
// malformed snapshots instead of preserving a reading from an older poll.
inline Json snapshot(const Json& value, const std::string& provider, const std::string& session, std::uint32_t sequence)
{
    require(exact_keys(value, {"version", "profileId", "provider", "mode", "sequence",
                               "jobIdentity", "reachable", "detailAvailable", "telemetry", "observedAt"}) &&
            integer_is(value.at("version"), 1) && integer_is(value.at("sequence"), sequence) &&
            value.at("profileId") == session && value.at("provider") == provider &&
            value.at("mode") == "read_only" && value.at("jobIdentity") == "unverified" &&
            value.at("reachable").is_boolean() && value.at("detailAvailable").is_boolean() &&
            value.at("observedAt").is_string() && bounded_text(value.at("observedAt"), 64) &&
            value.at("telemetry").is_object());
    const auto& t = value.at("telemetry");
    if (value.at("reachable") == false) {
        require(value.at("detailAvailable") == false && exact_keys(t, {"state"}) && t.at("state") == "offline");
        return nullptr;
    }
    static const std::set<std::string> states{"standby", "printing", "paused", "complete", "cancelled", "error", "unknown"};
    require(t.contains("state") && t.at("state").is_string() &&
            states.count(t.at("state").get<std::string>()) == 1);
    for (const auto* key : {"filename", "progress", "printSeconds", "currentLayer", "totalLayers",
                             "nozzleC", "targetNozzleC", "bedC", "bedTargetC", "speedPct", "coolingPct",
                             "chamberFanPct", "filamentMm"})
        require(t.contains(key));
    require(bounded_text(t.at("filename"), 2000) && bounded_number(t.at("progress"), 0, 1) &&
            bounded_number(t.at("printSeconds"), 0, 60e6) &&
            bounded_number(t.at("currentLayer"), 0, 1e9) && bounded_number(t.at("totalLayers"), 1, 1e9) &&
            bounded_number(t.at("bedC"), -100, 200) && bounded_number(t.at("bedTargetC"), 0, 200) &&
            bounded_number(t.at("speedPct"), 0, 500) && bounded_number(t.at("coolingPct"), 0, 100) &&
            bounded_number(t.at("chamberFanPct"), 0, 100) && bounded_number(t.at("filamentMm"), 0, 1e9));
    for (const auto* key : {"nozzleC", "targetNozzleC"}) {
        const auto& list = t.at(key);
        require(list.is_array() && list.size() <= 16);
        for (const auto& temp : list) require(bounded_number(temp, -100, 550));
    }
    Json display = {{"state", t.at("state")}, {"progress", t.at("progress")},
                    {"printSeconds", t.at("printSeconds")}, {"nozzleC", t.at("nozzleC")},
                    {"targetNozzleC", t.at("targetNozzleC")}, {"bedC", t.at("bedC")},
                    {"bedTargetC", t.at("bedTargetC")}, {"detailAvailable", value.at("detailAvailable")}};
    if (provider == "flashforge") {
        require(t.contains("slots") && t.at("slots").is_array() && t.at("slots").size() <= 16);
        std::set<int> seen;
        for (const auto& slot : t.at("slots")) {
            require(exact_keys(slot, {"id", "material", "color", "present"}) &&
                    slot.at("id").is_number_integer() && !slot.at("id").is_null() &&
                    bounded_number(slot.at("id"), 1, 16) &&
                    seen.insert(slot.at("id").get<int>()).second &&
                    bounded_text(slot.at("material"), 240) && bounded_text(slot.at("color"), 7) &&
                    (slot.at("present").is_null() || slot.at("present").is_boolean()));
            if (!slot.at("color").is_null()) {
                const auto color = slot.at("color").get<std::string>();
                require(color.size() == 7 && color[0] == '#' &&
                        color.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos);
            }
        }
        display["slots"] = t.at("slots");
    }
    return display;
}
} // namespace Slic3r::WrexLocal
