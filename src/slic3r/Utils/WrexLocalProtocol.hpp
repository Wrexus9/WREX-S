#pragma once

// WREX-C stdio: v1–v6 manual pilots, v7 saved observation, v8 saved control, v9 saved recovery, v10 saved local camera, v11 combined saved C5P pilot.
// No transport, credentials or application state live here.
#include <algorithm>
#include <cmath>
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

// Only fixed, explicitly recognized error codes may leave the decoder.
class ControlRejected : public std::runtime_error {
public:
    explicit ControlRejected(const std::string& code) : std::runtime_error(code) {}
};
inline Json reply(const std::string& frame, std::uint32_t id, std::uint32_t version = 1)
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
    if (version == 10 && exact_keys(envelope, {"version", "id", "ok", "error"}) &&
        integer_is(envelope.at("version"), version) && integer_is(envelope.at("id"), id) &&
        envelope.at("ok").is_boolean() && envelope.at("ok") == false) {
        // Only the explicit rejection is recoverable; bridge failure or
        // unknown envelope error ends this read-only session.
        if (envelope.at("error") == "camera_request_rejected")
            throw ControlRejected("camera_request_rejected");
        throw std::runtime_error("Camera bridge failure");
    }
    if ((version == 6 || version == 9) && exact_keys(envelope, {"version", "id", "ok", "error"}) &&
        integer_is(envelope.at("version"), version) && integer_is(envelope.at("id"), id) &&
        envelope.at("ok").is_boolean() && envelope.at("ok") == false) {
        static const std::set<std::string> errors{"invalid_request", "connection_rejected",
            "review_or_operation_rejected", "bridge_failure"};
        if (envelope.at("error").is_string() && errors.count(envelope.at("error").get<std::string>()))
            throw ControlRejected(envelope.at("error").get<std::string>());
        throw ControlRejected("bridge_failure");
    }
    if ((version == 2 || version == 3 || version == 4 || version == 5 || version == 8 || version == 11) && exact_keys(envelope, {"version", "id", "ok", "error"}) &&
        integer_is(envelope.at("version"), version) && integer_is(envelope.at("id"), id) &&
        envelope.at("ok").is_boolean() && envelope.at("ok") == false) {
        static const std::set<std::string> errors{"review_pending", "review_artifact", "review_unreachable",
            "review_not_ready", "review_firmware", "review_fault_unknown", "review_fault", "review_klipper",
            "review_catalog", "connection_rejected", "review_or_operation_rejected", "transfer_unconfirmed"};
        if (envelope.at("error").is_string()) {
            const auto code = envelope.at("error").get<std::string>();
            // v11 camera-specific errors cannot occur in older control modes.
            // The caller may ignore these only in a camera-scoped request.
            if (version == 11 && (code == "camera_request_rejected" || code == "camera_unavailable" ||
                                  code == "media_exit_unverified"))
                throw ControlRejected(code);
            bool slot_error = false;
            for (int slot = 1; slot <= 4; ++slot)
                for (const auto* suffix : {"absent", "material", "color", "changed"})
                    slot_error |= code == "review_slot_" + std::to_string(slot) + "_" + suffix;
            if (errors.count(code) || slot_error) throw ControlRejected(code);
        }
        throw ControlRejected("bridge_failure");
    }
    require(exact_keys(envelope, {"version", "id", "ok", "result"}) &&
            integer_is(envelope.at("version"), version) && integer_is(envelope.at("id"), id) &&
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

// E4.4a is deliberately a separate read-only saved-profile protocol.
inline void profile_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "operations", "providers"}) &&
        integer_is(v.at("protocol"), 7) && v.at("mode") == "saved_lan_observation" &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("operations") == Json::array({"hello", "list", "save", "forget", "open", "poll", "close", "shutdown"}));
}

inline Json profile_records(const Json& v, const std::string& action)
{
    const char* key = action == "save" ? "savedProfileId" :
        action == "forget" ? "forgottenProfileId" : nullptr;
    require((action == "list" && exact_keys(v, {"records"})) ||
        (key && exact_keys(v, {"records", key})));
    const auto& rows = v.at("records");
    require(rows.is_array() && rows.size() <= 256);
    auto valid_id = [](const Json& id) {
        if (!id.is_string()) return false;
        const auto& text = id.get_ref<const std::string&>();
        return text.size() == 32 && std::all_of(text.begin(), text.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    };
    std::set<std::string> ids;
    for (const auto& row : rows) {
        require(exact_keys(row, {"profileId", "provider", "model", "address", "state"}) &&
            valid_id(row.at("profileId")) && ids.insert(row.at("profileId").get<std::string>()).second);
        if (row.at("state") == "unavailable") {
            require(row.at("provider").is_null() && row.at("model").is_null() && row.at("address").is_null());
        } else {
            require(row.at("state") == "saved" &&
                ((row.at("provider") == "moonraker" && row.at("model") == "K1 Max") ||
                 (row.at("provider") == "flashforge" && row.at("model") == "Creator 5 Pro")) &&
                row.at("address").is_string() && bounded_text(row.at("address"), 64));
            const auto& addr = row.at("address").get_ref<const std::string&>();
            require(addr.size() > 7 && addr.compare(0, 7, "http://") == 0 &&
                std::all_of(addr.begin() + 7, addr.end(), [](char c) {
                    return (c >= '0' && c <= '9') || c == '.' || c == ':';
                }));
        }
    }
    if (key) {
        require(valid_id(v.at(key)));
        const bool present = ids.count(v.at(key).get<std::string>()) != 0;
        require(present == (action == "save"));
        if (action == "save")
            require(std::any_of(rows.begin(), rows.end(), [&](const Json& row) {
                return row.at("profileId") == v.at(key) && row.at("state") == "saved";
            }));
    }
    return rows;
}

// Saved selection carries only the reviewed display target, never credentials.
// Revalidate the complete catalog row before creating a new open envelope.
inline Json saved_open_args(const Json& row)
{
    profile_records(Json{{"records", Json::array({row})}}, "list");
    require(row.at("state") == "saved");
    return Json{{"profileId", row.at("profileId")}, {"provider", row.at("provider")},
                {"address", row.at("address")}, {"operatorHandoffConfirmed", true}};
}

// E4.2 is a separate capability handshake; v1 remains read-only.
inline bool hex_id(const Json& value, std::size_t length)
{
    if (!value.is_string()) return false;
    const auto& s = value.get_ref<const std::string&>();
    return s.size() == length && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

inline void transfer_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "transferEnabled", "providers", "actions"}) &&
        integer_is(v.at("protocol"), 2) && v.at("mode") == "transfer_only" &&
        v.at("transferEnabled").is_boolean() && v.at("transferEnabled") == true &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("actions") == Json::array({"transfer"}));
}

// Distinct handshake: a transfer-only bridge cannot authorize physical start.
inline void start_pilot_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "transferEnabled", "providers", "actions"}) &&
        integer_is(v.at("protocol"), 3) && v.at("mode") == "transfer_start_pilot" &&
        v.at("transferEnabled").is_boolean() && v.at("transferEnabled") == true &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("actions") == Json::array({"transfer", "start"}));
}

inline void active_pilot_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "transferEnabled", "providers", "actions"}) &&
        integer_is(v.at("protocol"), 4) && v.at("mode") == "active_control_pilot" &&
        v.at("transferEnabled").is_boolean() && v.at("transferEnabled") == true &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("actions") == Json::array({"transfer", "start", "pause", "resume", "cancel"}));
}

// The separate v5 capability cannot be inferred from a v4 greeting.
inline void outcome_pilot_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "transferEnabled", "providers", "actions"}) &&
        integer_is(v.at("protocol"), 5) && v.at("mode") == "outcome_review_pilot" &&
        v.at("transferEnabled").is_boolean() && v.at("transferEnabled") == true &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("actions") == Json::array({"transfer", "start", "pause", "resume", "cancel"}));
}

// v8 negotiates the exact saved control mode; normalize only after checking
// its distinct wire/mode identity, then reuse the existing action validator.
inline void saved_control_hello(Json v, bool start, bool active, bool outcome)
{
    require((!active || start) && (!outcome || active) &&
        exact_keys(v, {"protocol", "mode", "transferEnabled", "providers", "actions"}) &&
        integer_is(v.at("protocol"), 8));
    const std::string mode = outcome ? "outcome_review_pilot" : active ? "active_control_pilot" :
        start ? "transfer_start_pilot" : "transfer_only";
    require(v.at("mode") == "saved_" + mode);
    v["mode"] = mode;
    v["protocol"] = outcome ? 5 : active ? 4 : start ? 3 : 2;
    if (outcome) outcome_pilot_hello(v);
    else if (active) active_pilot_hello(v);
    else if (start) start_pilot_hello(v);
    else transfer_hello(v);
}

inline void saved_live_session(const std::string& session, const Json& row, bool observation)
{
    const auto args = saved_open_args(row);
    require(hex_id(session, 32) &&
        (observation ? args.at("profileId") == session : args.at("profileId") != session));
}

inline std::string transfer_filename(const std::string& id, const std::string& provider)
{
    require(hex_id(id, 32));
    return "wrex-0-" + id.substr(0, 8) + "-" + id.substr(8, 4) + "-" +
        id.substr(12, 4) + "-" + id.substr(16, 4) + "-" + id.substr(20) +
        (provider == "moonraker" ? ".gcode" : ".3mf");
}

// v6 is an independent recovery-only process. Never use its responses
// as transfer, command, print-completion or material-accounting evidence.
inline void recovery_hello(const Json& v)
{
    require(exact_keys(v, {"protocol", "mode", "recoveryEnabled", "providers", "operations"}) &&
        integer_is(v.at("protocol"), 6) && v.at("mode") == "operation_recovery" &&
        v.at("recoveryEnabled").is_boolean() && v.at("recoveryEnabled") == true &&
        v.at("providers") == Json::array({"moonraker", "flashforge"}) &&
        v.at("operations") == Json::array({"hello", "open", "list", "prepare", "confirm", "decline", "close", "shutdown"}));
}

inline void saved_recovery_hello(Json v)
{
    require(exact_keys(v, {"protocol", "mode", "recoveryEnabled", "providers", "operations"}) &&
        integer_is(v.at("protocol"), 9) && v.at("mode") == "saved_operation_recovery");
    v["protocol"] = 6;
    v["mode"] = "operation_recovery";
    recovery_hello(v);
}

inline void recovery_record(const Json& v, const std::string& provider)
{
    require(provider == "moonraker" || provider == "flashforge");
    require(exact_keys(v, {"operationId", "action", "state", "exactTarget", "filename", "recordedAt"}) &&
        hex_id(v.at("operationId"), 32) && v.at("exactTarget").is_boolean() &&
        (v.at("action") == "transfer" || v.at("action") == "start" || v.at("action") == "pause" ||
         v.at("action") == "resume" || v.at("action") == "cancel") &&
        (v.at("state") == "pending" || v.at("state") == "uncertain") && v.at("recordedAt").is_null());
    // Only transfer records derive a meaningful name, and never for a partial match.
    if (v.at("exactTarget") == true && v.at("action") == "transfer")
        require(v.at("filename") == transfer_filename(v.at("operationId").get<std::string>(), provider));
    else
        require(v.at("filename").is_null());
}

inline void recovery_records(const Json& v, const std::string& provider)
{
    require(v.is_array() && v.size() <= 64);
    std::set<std::string> seen;
    for (const auto& record : v) {
        recovery_record(record, provider);
        require(seen.insert(record.at("operationId").get<std::string>()).second);
    }
}

inline std::string recovery_opened(const Json& v, const std::string& provider)
{
    require(exact_keys(v, {"sessionId", "provider", "records"}) &&
        hex_id(v.at("sessionId"), 32) && v.at("provider") == provider);
    recovery_records(v.at("records"), provider);
    return v.at("sessionId").get<std::string>();
}

inline void recovery_list(const Json& v, const std::string& provider)
{
    require(exact_keys(v, {"records"}));
    recovery_records(v.at("records"), provider);
}

inline bool recovery_observed_at(const Json& v)
{
    if (!v.is_string()) return false;
    const auto& s = v.get_ref<const std::string&>();
    // Existing LocalMonitor UTC millisecond ISO representation. This validates
    // format alone; freshness uses local monotonic deadlines and bridge reads.
    if (s.size() != 29 || s.substr(23) != "+00:00") return false;
    for (std::size_t i = 0; i < 23; ++i) {
        const char expected = i == 4 || i == 7 ? '-' : i == 10 ? 'T' :
            i == 13 || i == 16 ? ':' : i == 19 ? '.' : '\0';
        if (expected ? s[i] != expected : s[i] < '0' || s[i] > '9') return false;
    }
    const auto part = [&](std::size_t at, std::size_t count) {
        int n = 0;
        for (std::size_t i = at; i < at + count; ++i) n = n * 10 + s[i] - '0';
        return n;
    };
    const int year = part(0, 4), month = part(5, 2), day = part(8, 2);
    if (year == 0 || month < 1 || month > 12) return false;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int days[] = {31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return day >= 1 && day <= days[month - 1] && part(11, 2) < 24 &&
        part(14, 2) < 60 && part(17, 2) < 60;
}

inline bool recovery_filename(const Json& v, const std::string& provider)
{
    if (v.is_null()) return true;
    if (!v.is_string() || !bounded_text(v, 2000)) return false;
    const auto& s = v.get_ref<const std::string&>();
    if (s.empty() || s.front() == ' ' || s.back() == ' ' || s.front() == '/' ||
        s.find('\\') != std::string::npos || s.find(':') != std::string::npos) return false;
    if (std::count_if(s.begin(), s.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; }) > 500) return false;
    for (std::size_t begin = 0, end = 0; ; begin = end + 1) {
        end = s.find('/', begin);
        auto segment = s.substr(begin, end == std::string::npos ? end : end - begin);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (end == std::string::npos) break;
    }
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? char(c + ('a' - 'A')) : char(c);
    });
    const auto suffix = [&](const std::string& ext) {
        return lower.size() >= ext.size() && lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0;
    };
    return suffix(".gcode") || (provider == "flashforge" && (suffix(".3mf") || suffix(".gx")));
}

inline void recovery_review(const Json& v, const Json& expected, const std::string& provider)
{
    recovery_record(expected, provider);
    require(expected.at("exactTarget") == true &&
        exact_keys(v, {"reviewId", "record", "observation", "expiresSeconds"}) &&
        hex_id(v.at("reviewId"), 32) && v.at("record") == expected &&
        integer_is(v.at("expiresSeconds"), 60));
    const auto& observation = v.at("observation");
    require(exact_keys(observation, {"reachable", "state", "filename", "observedAt"}) &&
        observation.at("reachable").is_boolean() && observation.at("reachable") == true &&
        recovery_observed_at(observation.at("observedAt")) &&
        recovery_filename(observation.at("filename"), provider));
    const auto& state = observation.at("state");
    require(state == "standby" || state == "printing" || state == "paused" || state == "complete" ||
            state == "cancelled" || state == "error");
}

inline void recovery_confirmed(const Json& v, const Json& reviewed, const std::string& provider)
{
    require(exact_keys(v, {"resolved", "records"}) && v.at("resolved").is_boolean() && v.at("resolved") == true);
    recovery_records(v.at("records"), provider);
    recovery_record(reviewed, provider);
    require(reviewed.at("exactTarget") == true);
    for (const auto& record : v.at("records"))
        require(record.at("operationId") != reviewed.at("operationId"));
}

inline std::string transfer_opened(const Json& v, const std::string& provider)
{
    require(exact_keys(v, {"sessionId", "provider", "blocked"}) &&
        hex_id(v.at("sessionId"), 32) && v.at("provider") == provider &&
        v.at("blocked").is_array());
    if (!v.at("blocked").empty()) throw ControlRejected("review_pending");
    return v.at("sessionId").get<std::string>();
}

inline void stage_ticket(const Json& v, const std::string& provider, unsigned size)
{
    require(exact_keys(v, {"artifactId", "provider", "byteSize", "sha256"}) &&
        hex_id(v.at("artifactId"), 32) && v.at("provider") == provider &&
        integer_is(v.at("byteSize"), size) && hex_id(v.at("sha256"), 64));
}

inline bool rgb(const Json& v)
{
    if (!v.is_string()) return false;
    const auto& s = v.get_ref<const std::string&>();
    return s.size() == 7 && s[0] == '#' && std::all_of(s.begin()+1, s.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}

inline void transfer_review(const Json& v, const Json& ticket, const std::string& provider)
{
    require(exact_keys(v, {"reviewId", "operationId", "filename", "printer", "slice", "byteSize",
                           "sha256", "expiresSeconds", "requiresPhysicalColorConfirmation"}) &&
        hex_id(v.at("reviewId"), 32) && v.at("operationId") == ticket.at("artifactId") &&
        v.at("filename") == transfer_filename(ticket.at("artifactId").get<std::string>(), provider) &&
        v.at("byteSize") == ticket.at("byteSize") && v.at("sha256") == ticket.at("sha256") &&
        integer_is(v.at("expiresSeconds"), 180) && v.at("requiresPhysicalColorConfirmation").is_boolean());
    const auto& p = v.at("printer");
    require(exact_keys(p, {"firmware", "state"}) && p.at("state") == "standby" &&
        p.at("firmware").is_string() && bounded_text(p.at("firmware"), 120));
    const auto& s = v.at("slice");
    require(exact_keys(s, {"model", "nozzle", "material", "tools", "warnings", "total"}) &&
        s.at("model").is_string() && bounded_text(s.at("model"), 80) &&
        s.at("tools").is_array() && s.at("tools").size() <= 4 &&
        s.at("warnings").is_array() && s.at("warnings").size() <= 64);
    for (const auto& warning : s.at("warnings"))
        require(warning.is_string() && bounded_text(warning, 200));
    if (provider == "moonraker") {
        require(s.at("tools").empty() && s.at("material").is_string() && bounded_text(s.at("material"), 60) &&
            s.at("nozzle").is_string() && bounded_text(s.at("nozzle"), 32) && s.at("total").is_null() &&
            v.at("requiresPhysicalColorConfirmation") == false);
    } else {
        require(!s.at("tools").empty() && s.at("total").is_number() && bounded_number(s.at("total"), 0, 100000) &&
            s.at("nozzle").is_null() && s.at("material").is_null());
        std::set<int> slots;
        for (const auto& t : s.at("tools")) {
            require(exact_keys(t, {"slot", "material", "sliceColor", "physicalColor", "grams"}) &&
                t.at("slot").is_number_integer() && bounded_number(t.at("slot"), 1, 4) &&
                slots.insert(t.at("slot").get<int>()).second && t.at("material").is_string() &&
                bounded_text(t.at("material"), 60) && rgb(t.at("sliceColor")) && rgb(t.at("physicalColor")) &&
                t.at("grams").is_number() && bounded_number(t.at("grams"), 0, 100000));
        }
    }
}

inline void transfer_result(const Json& v, const Json& review, const std::string& provider)
{
    require(exact_keys(v, {"outcome", "filename", "proof"}) && v.at("filename") == review.at("filename"));
    if (v.at("outcome") == "acknowledged")
        require(v.at("proof") == (provider == "moonraker" ? "exact_byte_readback" : "unique_catalog_metadata"));
    else
        require((v.at("outcome") == "uncertain" || v.at("outcome") == "not_sent") && v.at("proof").is_null());
}

// Receipt authority belongs to the same live bridge session. It is not
// persisted in the slicer and cannot be manually entered or fabricated.
inline void start_pilot_transfer_result(const Json& v, const Json& review, const std::string& provider)
{
    require(exact_keys(v, {"outcome", "filename", "proof", "transferReceiptId"}));
    auto transfer = v;
    transfer.erase("transferReceiptId");
    transfer_result(transfer, review, provider);
    if (v.at("outcome") == "acknowledged")
        require(hex_id(v.at("transferReceiptId"), 32));
    else
        require(v.at("transferReceiptId").is_null());
}

inline bool start_options(const Json& v, const std::string& provider)
{
    if (provider == "moonraker") return v.is_null();
    return provider == "flashforge" && exact_keys(v, {"bedLeveling", "flowCalibration"}) &&
        v.at("bedLeveling").is_boolean() && v.at("flowCalibration").is_boolean();
}

inline void start_review(const Json& v, const Json& transfer, const Json& previous_review,
                         const std::string& operation, const Json& options, const std::string& provider)
{
    start_pilot_transfer_result(transfer, previous_review, provider);
    require(transfer.at("outcome") == "acknowledged" &&
        hex_id(operation, 32) && operation != previous_review.at("operationId") &&
        start_options(options, provider) &&
        exact_keys(v, {"reviewId", "operationId", "filename", "printer",
                       "startOptions", "expiresSeconds", "transferReceiptId"}) &&
        hex_id(v.at("reviewId"), 32) && v.at("reviewId") != previous_review.at("reviewId") &&
        v.at("operationId") == operation && v.at("filename") == transfer.at("filename") &&
        v.at("printer") == previous_review.at("printer") &&
        v.at("startOptions") == options && start_options(v.at("startOptions"), provider) &&
        integer_is(v.at("expiresSeconds"), 60) &&
        v.at("transferReceiptId") == transfer.at("transferReceiptId"));
}

inline void start_result(const Json& v, const Json& review)
{
    require(exact_keys(v, {"outcome", "filename", "proof"}) && v.at("filename") == review.at("filename"));
    if (v.at("outcome") == "acknowledged")
        require(v.at("proof") == "matching_printing_state");
    else
        require((v.at("outcome") == "uncertain" || v.at("outcome") == "not_sent") &&
                v.at("proof").is_null());
}

// The native controls are linked to the exact freshly started job. The
// bridge cannot grant additional commands or change the observed job identity.
inline Json active_actions(const Json& state)
{
    if (state == "printing") return Json::array({"pause", "cancel"});
    if (state == "paused") return Json::array({"resume", "cancel"});
    require(state == "complete" || state == "cancelled" || state == "unavailable");
    return Json::array();
}

inline bool active_action_allowed(const Json& observation, const std::string& action)
{
    const auto actions = active_actions(observation.at("state"));
    return std::find(actions.begin(), actions.end(), Json(action)) != actions.end();
}

inline void active_poll_result(const Json& v, const Json& started_review, std::uint32_t sequence,
                               const std::string& expected_state)
{
    require(exact_keys(v, {"transferReceiptId", "filename", "firmware", "state", "sequence", "actions"}) &&
        v.at("transferReceiptId") == started_review.at("transferReceiptId") &&
        v.at("filename") == started_review.at("filename") &&
        v.at("firmware") == started_review.at("printer").at("firmware") &&
        sequence > 0 && integer_is(v.at("sequence"), sequence) &&
        (expected_state == "printing" || expected_state == "paused") &&
        (v.at("state") == expected_state || v.at("state") == "complete" ||
         v.at("state") == "cancelled" || v.at("state") == "unavailable") &&
        v.at("actions") == active_actions(v.at("state")));
}

inline void active_control_review(const Json& v, const Json& observation, const std::string& operation,
                                  const std::string& action)
{
    require(active_action_allowed(observation, action) &&
        exact_keys(v, {"reviewId", "operationId", "filename", "printer", "action",
                       "expiresSeconds", "transferReceiptId"}) &&
        hex_id(operation, 32) && v.at("operationId") == operation &&
        hex_id(v.at("reviewId"), 32) && v.at("reviewId") != v.at("operationId") &&
        v.at("filename") == observation.at("filename") &&
        v.at("transferReceiptId") == observation.at("transferReceiptId") &&
        v.at("printer") == Json{{"firmware", observation.at("firmware")}, {"state", observation.at("state")}} &&
        v.at("action") == action && integer_is(v.at("expiresSeconds"), 60));
}

inline std::string active_result_state(const std::string& action)
{
    if (action == "pause") return "paused";
    if (action == "resume") return "printing";
    require(action == "cancel");
    return "cancelled";
}

inline void active_control_result(const Json& v, const Json& review)
{
    require(exact_keys(v, {"outcome", "filename", "proof"}) && v.at("filename") == review.at("filename"));
    const auto expected = active_result_state(review.at("action").get<std::string>());
    if (v.at("outcome") == "acknowledged")
        require(v.at("proof") == "matching_" + expected + "_state");
    else
        require((v.at("outcome") == "uncertain" || v.at("outcome") == "not_sent") &&
                v.at("proof").is_null());
}

inline bool outcome_positive_number(const Json& value, double maximum)
{
    return value.is_number() && bounded_number(value, 0, maximum) && value.get<double>() > 0;
}

inline double outcome_round(double value)
{
    // Match the companion's nonnegative half-up semantics exactly, without
    // a value + 0.5 rounding twice just below a half-integer boundary.
    const auto whole = std::floor(value);
    return whole + (value - whole >= 0.5 ? 1. : 0.);
}

inline bool outcome_job_key(const Json& key)
{
    if (!key.is_string() || !bounded_text(key, 120)) return false;
    const auto& value = key.get_ref<const std::string&>();
    const auto colon = value.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 80 || colon + 1 == value.size())
        return false;
    if (!std::all_of(value.begin(), value.begin() + colon, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-';
    })) return false;
    // Job identity contains one positive numeric start timestamp and no
    // additional fields, paths, command text, or account identifiers.
    bool dot = false, nonzero = false;
    for (std::size_t i = colon + 1; i < value.size(); ++i) {
        const char c = value[i];
        if (c == '.') {
            if (dot || i == colon + 1 || i == value.size() - 1) return false;
            dot = true;
        } else {
            if (c < '0' || c > '9') return false;
            nonzero |= c != '0';
        }
    }
    return nonzero;
}

inline bool outcome_reason(const Json& reason, bool observing)
{
    static const std::set<std::string> waiting{"waiting_for_terminal", "waiting_for_history",
        "waiting_for_live_layer", "confirming_completion"};
    static const std::set<std::string> review{"interrupted", "cancelled", "fault",
        "history_invalid", "metadata_invalid", "mapping_changed", "unverified_start",
        "invalid_evidence", "uncertain_control", "terminal_unverified"};
    return reason.is_string() &&
        (observing ? waiting : review).count(reason.get<std::string>()) == 1;
}

// Outcome evidence is NOT an inventory transaction or a print-completion
// authorization. The caller must have separately validated the preceding
// transfer/start reviews and an acknowledged start. Only after a correlated
// active-poll "complete" may the native client accept an inspection candidate.
inline void outcome_poll_result(const Json& v, const Json& transferred_review, const Json& started_review,
                                std::uint32_t sequence, const std::string& provider, bool allow_inspection)
{
    require(provider == "moonraker" || provider == "flashforge");
    require(exact_keys(v, {"transferReceiptId", "filename", "firmware", "startOperationId", "sha256",
        "sequence", "inventoryApplied", "state", "method", "minutes", "centigrams", "material",
        "slots", "jobKey", "reason", "evidence"}) &&
        hex_id(v.at("transferReceiptId"), 32) && v.at("transferReceiptId") == started_review.at("transferReceiptId") &&
        v.at("filename") == started_review.at("filename") && v.at("filename") == transferred_review.at("filename") &&
        v.at("firmware") == started_review.at("printer").at("firmware") &&
        v.at("firmware") == transferred_review.at("printer").at("firmware") &&
        hex_id(v.at("startOperationId"), 32) && v.at("startOperationId") == started_review.at("operationId") &&
        hex_id(v.at("sha256"), 64) && v.at("sha256") == transferred_review.at("sha256") &&
        sequence > 0 && integer_is(v.at("sequence"), sequence) &&
        v.at("inventoryApplied").is_boolean() && v.at("inventoryApplied") == false &&
        v.at("slots").is_array());
    if (v.at("state") == "observing" || v.at("state") == "manual_review") {
        require(outcome_reason(v.at("reason"), v.at("state") == "observing") &&
            v.at("method").is_null() && v.at("minutes").is_null() && v.at("centigrams").is_null() &&
            v.at("material").is_null() && v.at("slots").empty() && v.at("jobKey").is_null() &&
            v.at("evidence").is_null());
        return;
    }
    require(allow_inspection && v.at("state") == "inspection_required" && v.at("reason").is_null() &&
        v.at("minutes").is_number_integer() && bounded_number(v.at("minutes"), 0, 1000000) &&
        v.at("centigrams").is_number_integer() && outcome_positive_number(v.at("centigrams"), 10000000));
    const auto& plan = transferred_review.at("slice");
    const auto& evidence = v.at("evidence");
    if (provider == "moonraker") {
        require(v.at("method") == "reported_length_ratio" &&
            v.at("material").is_string() && !v.at("material").get_ref<const std::string&>().empty() &&
            v.at("material") == plan.at("material") && v.at("slots").empty() &&
            outcome_job_key(v.at("jobKey")) &&
            exact_keys(evidence, {"reportedLengthMm", "slicedLengthMm", "slicedGrams"}) &&
            outcome_positive_number(evidence.at("reportedLengthMm"), 1e9) &&
            evidence.at("slicedLengthMm").is_number() && bounded_number(evidence.at("slicedLengthMm"), .01, 1e9) &&
            evidence.at("slicedGrams").is_number() && bounded_number(evidence.at("slicedGrams"), .01, 100000));
        const double estimate = evidence.at("slicedGrams").get<double>() * evidence.at("reportedLengthMm").get<double>() /
            evidence.at("slicedLengthMm").get<double>() * 100.;
        require(std::isfinite(estimate) && outcome_round(estimate) == v.at("centigrams").get<double>());
    } else {
        require(v.at("method") == "sliced_estimate" && v.at("material").is_null() && v.at("jobKey").is_null() &&
            v.at("slots").size() == plan.at("tools").size() && !v.at("slots").empty() &&
            v.at("slots").size() <= 4 &&
            exact_keys(evidence, {"liveLayerObserved", "terminalSamples", "totalLayers"}) &&
            evidence.at("liveLayerObserved").is_boolean() && evidence.at("liveLayerObserved") == true &&
            integer_is(evidence.at("terminalSamples"), 2) &&
            evidence.at("totalLayers").is_number_integer() &&
            bounded_number(evidence.at("totalLayers"), 1, 1e6));
        std::set<int> seen;
        std::uint32_t total = 0;
        for (const auto& slot : v.at("slots")) {
            require(exact_keys(slot, {"slot", "material", "physicalColor", "centigrams"}) &&
                slot.at("slot").is_number_integer() && bounded_number(slot.at("slot"), 1, 4) &&
                seen.insert(slot.at("slot").get<int>()).second &&
                slot.at("material").is_string() && !slot.at("material").get_ref<const std::string&>().empty() &&
                rgb(slot.at("physicalColor")) && slot.at("centigrams").is_number_integer() &&
                outcome_positive_number(slot.at("centigrams"), 10000000));
            const auto& tools = plan.at("tools");
            const auto original = std::find_if(tools.begin(), tools.end(), [&](const Json& tool) {
                return tool.at("slot") == slot.at("slot");
            });
            require(original != tools.end() && original->at("material") == slot.at("material") &&
                original->at("physicalColor") == slot.at("physicalColor") &&
                outcome_round(original->at("grams").get<double>() * 100.) == slot.at("centigrams").get<double>());
            total += slot.at("centigrams").get<std::uint32_t>();
        }
        require(integer_is(v.at("centigrams"), total));
    }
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
