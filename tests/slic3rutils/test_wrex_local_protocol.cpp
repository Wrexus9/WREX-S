#include <catch2/catch_test_macros.hpp>
#include "slic3r/Utils/WrexLocalProtocol.hpp"

using namespace Slic3r::WrexLocal;

TEST_CASE("WREX-C replies require exact framing and request correlation", "[WrexLocalProtocol]")
{
    CHECK(reply("{\"version\":1,\"id\":1,\"ok\":true,\"result\":{}}\n", 1).is_object());
    CHECK_THROWS(reply("{\"version\":1,\"id\":2,\"ok\":true,\"result\":{}}\n", 1));
    CHECK_THROWS(reply("{\"version\":1,\"id\":1,\"id\":1,\"ok\":true,\"result\":{}}\n", 1));
    CHECK_THROWS(reply("{\"version\":1,\"id\":1,\"ok\":true,\"result\":{}}", 1));
    CHECK_THROWS(reply("{\"version\":1,\"id\":1,\"ok\":true,\"result\":{}}\n\n", 1));
    CHECK_THROWS(reply("{\"version\":1,\"id\":1,\"ok\":false,\"error\":\"invalid_connection\"}\n", 1));
    CHECK_THROWS(reply(std::string(max_frame, ' ') + "\n", 1));
    CHECK_THROWS(reply("{\"version\":1.0,\"id\":1,\"ok\":true,\"result\":{}}\n", 1));
    CHECK_THROWS(reply("{\"version\":1,\"id\":true,\"ok\":true,\"result\":{}}\n", 1));
}

TEST_CASE("WREX-C only accepts the read-only v1 handshake and session", "[WrexLocalProtocol]")
{
    Json h = {{"protocol", 1}, {"mode", "read_only"}, {"providers", {"moonraker", "flashforge"}},
              {"operations", {"hello", "open", "poll", "close", "shutdown"}}, {"requiresOperatorHandoff", true}};
    CHECK_NOTHROW(hello(h));
    h["operations"].push_back("start");
    CHECK_THROWS(hello(h));
    const std::string sid(32, 'a');
    Json o = {{"sessionId", sid}, {"mode", "read_only"}, {"provider", "moonraker"}};
    CHECK(opened(o, "moonraker") == sid);
    CHECK_THROWS(opened(o, "flashforge"));
    o["sessionId"] = "bad";
    CHECK_THROWS(opened(o, "moonraker"));
}

TEST_CASE("WREX-C stale and malformed observations are rejected and offline clears readings", "[WrexLocalProtocol]")
{
    const std::string sid(32, 'a');
    Json t = {{"state", "printing"}, {"filename", "coin.3mf"}, {"progress", .5}, {"printSeconds", 30},
              {"currentLayer", 2}, {"totalLayers", 10}, {"nozzleC", {270, 260, 260}},
              {"targetNozzleC", {270, 260, 260}}, {"bedC", 70}, {"bedTargetC", 70},
              {"speedPct", 100}, {"coolingPct", 50}, {"chamberFanPct", nullptr}, {"filamentMm", nullptr},
              {"slots", {{{"id", 1}, {"material", "PETG"}, {"color", "#000000"}, {"present", true}}}}};
    Json value = {{"version", 1}, {"profileId", sid}, {"provider", "flashforge"}, {"mode", "read_only"},
                  {"sequence", 1}, {"jobIdentity", "unverified"}, {"reachable", true}, {"detailAvailable", true},
                  {"telemetry", t}, {"observedAt", "2026-12-26T00:00:00.000+00:00"}};
    auto reading = snapshot(value, "flashforge", sid, 1);
    CHECK(reading.at("state") == "printing");
    CHECK(reading.at("slots").size() == 1);
    CHECK_FALSE(reading.contains("filename"));
    CHECK_THROWS(snapshot(value, "flashforge", sid, 2));
    CHECK_THROWS(snapshot(value, "moonraker", sid, 1));
    CHECK_THROWS(snapshot(value, "flashforge", std::string(32, 'b'), 1));
    value["telemetry"]["bedC"] = 999;
    CHECK_THROWS(snapshot(value, "flashforge", sid, 1));
    value["telemetry"] = t;
    value["telemetry"]["slots"].push_back(t["slots"][0]);
    CHECK_THROWS(snapshot(value, "flashforge", sid, 1));
    value["reachable"] = false;
    value["detailAvailable"] = false;
    value["telemetry"] = {{"state", "offline"}};
    CHECK(snapshot(value, "flashforge", sid, 1).is_null());
    value["telemetry"]["progress"] = .5;
    CHECK_THROWS(snapshot(value, "flashforge", sid, 1));
}

TEST_CASE("WREX transfer capability and review bind exact file and provider", "[WrexLocalProtocol]")
{
    Json h = {{"protocol", 2}, {"mode", "transfer_only"}, {"transferEnabled", true},
              {"providers", {"moonraker", "flashforge"}}, {"actions", {"transfer"}}};
    CHECK_NOTHROW(transfer_hello(h));
    h["transferEnabled"] = false;
    CHECK_THROWS(transfer_hello(h));
    h["transferEnabled"] = true;
    h["actions"].push_back("start");
    CHECK_THROWS(transfer_hello(h));
    CHECK_THROWS(reply("{\"version\":1,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 2));
    CHECK_THROWS(reply("{\"version\":2,\"id\":1,\"ok\":false,\"error\":\"review_pending\"}\n", 1, 2));
    const std::string id(32, 'a'), hash(64, 'b');
    Json open = {{"sessionId", id}, {"provider", "flashforge"}, {"blocked", Json::array()}};
    CHECK(transfer_opened(open, "flashforge") == id);
    open["blocked"].push_back(Json::object());
    CHECK_THROWS(transfer_opened(open, "flashforge"));
    Json ticket = {{"artifactId", id}, {"provider", "flashforge"}, {"byteSize", 123}, {"sha256", hash}};
    CHECK_NOTHROW(stage_ticket(ticket, "flashforge", 123));
    CHECK_THROWS(stage_ticket(ticket, "moonraker", 123));
    CHECK_THROWS(stage_ticket(ticket, "flashforge", 124));
    Json review = {{"reviewId", std::string(32, 'c')}, {"operationId", id},
        {"filename", transfer_filename(id, "flashforge")}, {"byteSize", 123}, {"sha256", hash},
        {"expiresSeconds", 180}, {"requiresPhysicalColorConfirmation", true},
        {"printer", {{"firmware", "2.0.0"}, {"state", "standby"}}},
        {"slice", {{"model", "Flashforge Creator 5 Pro"}, {"material", nullptr}, {"nozzle", nullptr},
            {"tools", {{{"slot", 1}, {"material", "PETG"}, {"sliceColor", "#000000"},
                          {"physicalColor", "#1B1B1B"}, {"grams", 2.44}}}},
            {"warnings", {"bed_temperature_too_high_than_filament"}}, {"total", 2.44}}}};
    CHECK_NOTHROW(transfer_review(review, ticket, "flashforge"));
    auto bad = review;
    bad["sha256"] = std::string(64, 'd');
    CHECK_THROWS(transfer_review(bad, ticket, "flashforge"));
    bad = review; bad["slice"]["tools"][0]["slot"] = 5;
    CHECK_THROWS(transfer_review(bad, ticket, "flashforge"));
    bad = review; bad["filename"] = "different.3mf";
    CHECK_THROWS(transfer_review(bad, ticket, "flashforge"));
    Json result = {{"outcome", "acknowledged"}, {"filename", review["filename"]}, {"proof", "unique_catalog_metadata"}};
    CHECK_NOTHROW(transfer_result(result, review, "flashforge"));
    result["proof"] = "exact_byte_readback";
    CHECK_THROWS(transfer_result(result, review, "flashforge"));
    result["outcome"] = "uncertain"; result["proof"] = nullptr;
    CHECK_NOTHROW(transfer_result(result, review, "flashforge"));
}

TEST_CASE("WREX supervised start requires its own v3 capability handshake", "[WrexLocalProtocol]")
{
    Json h = {{"protocol", 3}, {"mode", "transfer_start_pilot"}, {"transferEnabled", true},
              {"providers", {"moonraker", "flashforge"}}, {"actions", {"transfer", "start"}}};
    CHECK_NOTHROW(start_pilot_hello(h));
    CHECK_THROWS(transfer_hello(h));
    CHECK_THROWS(hello(h));
    CHECK(reply("{\"version\":3,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 3).is_object());
    CHECK_THROWS(reply("{\"version\":3,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 2));
    CHECK_THROWS(reply("{\"version\":2,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 3));
    CHECK_THROWS(reply("{\"version\":3,\"id\":1,\"ok\":false,\"error\":\"review_pending\"}\n", 1, 3));
    auto bad = h; bad["transferEnabled"] = false;
    CHECK_THROWS(start_pilot_hello(bad));
    bad = h; bad["actions"] = {"transfer", "start", "cancel"};
    CHECK_THROWS(start_pilot_hello(bad));
    bad = h; bad["mode"] = "transfer_only";
    CHECK_THROWS(start_pilot_hello(bad));
    bad = h; bad["protocol"] = 2;
    CHECK_THROWS(start_pilot_hello(bad));
    bad = h; bad["providers"] = {"moonraker"};
    CHECK_THROWS(start_pilot_hello(bad));
}

TEST_CASE("WREX supervised start binds receipt, immutable transfer and explicit options", "[WrexLocalProtocol]")
{
    const std::string transfer_id(32, 'a'), receipt_id(32, 'b'), review_id(32, 'c'),
                      start_id(32, 'd'), start_review_id(32, 'e');
    const Json flash_options = {{"bedLeveling", true}, {"flowCalibration", false}};
    CHECK(start_options(flash_options, "flashforge"));
    CHECK(start_options(nullptr, "moonraker"));
    CHECK_FALSE(start_options(nullptr, "flashforge"));
    CHECK_FALSE(start_options(flash_options, "moonraker"));
    CHECK_FALSE(start_options(nullptr, "unknown"));
    CHECK_FALSE(start_options(Json{{"bedLeveling", 1}, {"flowCalibration", false}}, "flashforge"));
    CHECK_FALSE(start_options(Json{{"bedLeveling", true}}, "flashforge"));
    CHECK_FALSE(start_options(Json{{"bedLeveling", true}, {"flowCalibration", false},
                                   {"arbitraryCommand", "stop"}}, "flashforge"));
    for (const std::string provider : {"flashforge", "moonraker"}) {
        const Json options = provider == "flashforge" ? flash_options : Json(nullptr);
        const Json transfer = {{"operationId", transfer_id}, {"reviewId", review_id},
            {"filename", transfer_filename(transfer_id, provider)},
            {"printer", {{"firmware", "known-firmware"}, {"state", "standby"}}}};
        Json result = {{"outcome", "acknowledged"}, {"filename", transfer.at("filename")},
            {"proof", provider == "flashforge" ? "unique_catalog_metadata" : "exact_byte_readback"},
            {"transferReceiptId", receipt_id}};
        CHECK_NOTHROW(start_pilot_transfer_result(result, transfer, provider));
        CHECK_THROWS(transfer_result(result, transfer, provider));
        auto bad_result = result; bad_result["transferReceiptId"] = nullptr;
        CHECK_THROWS(start_pilot_transfer_result(bad_result, transfer, provider));
        bad_result["transferReceiptId"] = std::string(32, 'B');
        CHECK_THROWS(start_pilot_transfer_result(bad_result, transfer, provider));
        bad_result = result; bad_result.erase("transferReceiptId");
        CHECK_THROWS(start_pilot_transfer_result(bad_result, transfer, provider));
        bad_result = result; bad_result["outcome"] = "uncertain"; bad_result["proof"] = nullptr;
        CHECK_THROWS(start_pilot_transfer_result(bad_result, transfer, provider));
        bad_result["transferReceiptId"] = nullptr;
        CHECK_NOTHROW(start_pilot_transfer_result(bad_result, transfer, provider));
        const Json review = {{"reviewId", start_review_id}, {"operationId", start_id},
            {"filename", transfer.at("filename")}, {"printer", transfer.at("printer")},
            {"startOptions", options}, {"expiresSeconds", 60}, {"transferReceiptId", receipt_id}};
        CHECK_NOTHROW(start_review(review, result, transfer, start_id, options, provider));
        CHECK_THROWS(start_review(review, bad_result, transfer, start_id, options, provider));
        auto bad = review; bad["transferReceiptId"] = std::string(32, 'f');
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["operationId"] = transfer_id;
        CHECK_THROWS(start_review(bad, result, transfer, transfer_id, options, provider));
        bad = review; bad["reviewId"] = review_id;
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["filename"] = "old.gcode";
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["printer"]["firmware"] = "changed";
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["printer"]["state"] = "printing";
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["startOptions"] = provider == "flashforge" ?
            Json{{"bedLeveling", false}, {"flowCalibration", false}} : flash_options;
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["expiresSeconds"] = 180;
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        bad = review; bad["command"] = "start";
        CHECK_THROWS(start_review(bad, result, transfer, start_id, options, provider));
        Json started = {{"outcome", "acknowledged"}, {"filename", review.at("filename")},
            {"proof", "matching_printing_state"}};
        CHECK_NOTHROW(start_result(started, review));
        auto bad_started = started; bad_started["proof"] = "unique_catalog_metadata";
        CHECK_THROWS(start_result(bad_started, review));
        bad_started = started; bad_started["filename"] = "old.gcode";
        CHECK_THROWS(start_result(bad_started, review));
        bad_started = started; bad_started["outcome"] = "uncertain";
        CHECK_THROWS(start_result(bad_started, review));
        bad_started["proof"] = nullptr;
        CHECK_NOTHROW(start_result(bad_started, review));
        bad_started["outcome"] = "not_sent";
        CHECK_NOTHROW(start_result(bad_started, review));
        bad_started["outcome"] = "complete";
        CHECK_THROWS(start_result(bad_started, review));
    }
}

TEST_CASE("WREX v4 active controls require a separate opt-in handshake", "[WrexLocalProtocol]")
{
    const Json h = {{"protocol", 4}, {"mode", "active_control_pilot"}, {"transferEnabled", true},
                    {"providers", {"moonraker", "flashforge"}},
                    {"actions", {"transfer", "start", "pause", "resume", "cancel"}}};
    CHECK_NOTHROW(active_pilot_hello(h));
    CHECK_THROWS(hello(h));
    CHECK_THROWS(transfer_hello(h));
    CHECK_THROWS(start_pilot_hello(h));
    auto bad = h; bad["transferEnabled"] = false;
    CHECK_THROWS(active_pilot_hello(bad));
    bad = h; bad["actions"].push_back("manual_motion");
    CHECK_THROWS(active_pilot_hello(bad));
    bad = h; bad["actions"] = {"transfer", "start", "pause", "resume"};
    CHECK_THROWS(active_pilot_hello(bad));
    bad = h; bad["protocol"] = 3;
    CHECK_THROWS(active_pilot_hello(bad));
    bad = h; bad["mode"] = "transfer_start_pilot";
    CHECK_THROWS(active_pilot_hello(bad));
    CHECK(reply("{\"version\":4,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 4).is_object());
    CHECK_THROWS(reply("{\"version\":4,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 3));
    CHECK_THROWS(reply("{\"version\":3,\"id\":1,\"ok\":true,\"result\":{}}\n", 1, 4));
    CHECK_THROWS(reply("{\"version\":4,\"id\":1,\"ok\":false,\"error\":\"review_pending\"}\n", 1, 4));
}

TEST_CASE("WREX active state evidence is correlated to the original start and monotonic polls", "[WrexLocalProtocol]")
{
    const std::string receipt(32, 'a'), artifact(32, 'b');
    for (const std::string provider : {"moonraker", "flashforge"}) {
        const Json started = {{"transferReceiptId", receipt}, {"filename", transfer_filename(artifact, provider)},
                              {"printer", {{"firmware", "known-firmware"}, {"state", "standby"}}}};
        const Json poll = {{"transferReceiptId", receipt}, {"filename", started.at("filename")},
                           {"firmware", "known-firmware"}, {"sequence", 1}, {"state", "printing"},
                           {"actions", {"pause", "cancel"}}};
        CHECK_NOTHROW(active_poll_result(poll, started, 1, "printing"));
        CHECK(active_action_allowed(poll, "pause"));
        CHECK(active_action_allowed(poll, "cancel"));
        CHECK_FALSE(active_action_allowed(poll, "resume"));
        CHECK_FALSE(active_action_allowed(poll, "start"));
        CHECK_THROWS(active_poll_result(poll, started, 2, "printing"));
        CHECK_THROWS(active_poll_result(poll, started, 0, "printing"));
        CHECK_THROWS(active_poll_result(poll, started, 1, "paused"));
        auto bad = poll; bad["sequence"] = 1.0;
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["sequence"] = true;
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["transferReceiptId"] = std::string(32, 'c');
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["filename"] = "external.gcode";
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["firmware"] = "changed";
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["actions"].push_back("resume");
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["actions"] = {"cancel", "pause"};
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["reconnect"] = true;
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        bad = poll; bad["state"] = "standby";
        CHECK_THROWS(active_poll_result(bad, started, 1, "printing"));
        auto paused = poll; paused["state"] = "paused"; paused["sequence"] = 2;
        paused["actions"] = {"resume", "cancel"};
        CHECK_NOTHROW(active_poll_result(paused, started, 2, "paused"));
        CHECK_THROWS(active_poll_result(paused, started, 2, "printing"));
        CHECK(active_action_allowed(paused, "resume"));
        CHECK(active_action_allowed(paused, "cancel"));
        CHECK_FALSE(active_action_allowed(paused, "pause"));
        for (const std::string state : {"unavailable", "complete", "cancelled"}) {
            auto terminal = paused; terminal["state"] = state; terminal["actions"] = Json::array();
            CHECK_NOTHROW(active_poll_result(terminal, started, 2, "paused"));
            CHECK_FALSE(active_action_allowed(terminal, "cancel"));
            CHECK_FALSE(active_action_allowed(terminal, "resume"));
            terminal["actions"] = {"resume"};
            CHECK_THROWS(active_poll_result(terminal, started, 2, "paused"));
        }
    }
}

TEST_CASE("WREX pause resume and cancel require exact individual review and corresponding observed outcome", "[WrexLocalProtocol]")
{
    const std::string receipt(32, 'a'), artifact(32, 'b'), operation(32, 'c'), review_id(32, 'd');
    for (const std::string action : {"pause", "resume", "cancel"}) {
        const std::string state = action == "resume" ? "paused" : "printing";
        const Json observed = {{"transferReceiptId", receipt}, {"filename", transfer_filename(artifact, "moonraker")},
                               {"firmware", "known-firmware"}, {"sequence", 1}, {"state", state},
                               {"actions", active_actions(state)}};
        const Json review = {{"reviewId", review_id}, {"operationId", operation}, {"filename", observed.at("filename")},
                             {"printer", {{"firmware", "known-firmware"}, {"state", state}}},
                             {"action", action}, {"expiresSeconds", 60}, {"transferReceiptId", receipt}};
        CHECK_NOTHROW(active_control_review(review, observed, operation, action));
        auto bad = review; bad["reviewId"] = operation;
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["operationId"] = artifact;
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["action"] = action == "pause" ? "resume" : "pause";
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["filename"] = "external.gcode";
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["transferReceiptId"] = artifact;
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["printer"]["firmware"] = "changed";
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["printer"]["state"] = state == "printing" ? "paused" : "printing";
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["expiresSeconds"] = 180;
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        bad = review; bad["command"] = "raw";
        CHECK_THROWS(active_control_review(bad, observed, operation, action));
        auto terminal = observed; terminal["state"] = "complete"; terminal["actions"] = Json::array();
        CHECK_THROWS(active_control_review(review, terminal, operation, action));
        const Json result = {{"outcome", "acknowledged"}, {"filename", observed.at("filename")},
                             {"proof", "matching_" + active_result_state(action) + "_state"}};
        CHECK_NOTHROW(active_control_result(result, review));
        bad = result; bad["filename"] = "other.gcode";
        CHECK_THROWS(active_control_result(bad, review));
        bad = result; bad["proof"] = action == "resume" ? "matching_paused_state" : "matching_printing_state";
        CHECK_THROWS(active_control_result(bad, review));
        bad = result; bad["outcome"] = "uncertain";
        CHECK_THROWS(active_control_result(bad, review));
        bad["proof"] = nullptr;
        CHECK_NOTHROW(active_control_result(bad, review));
        bad["outcome"] = "not_sent";
        CHECK_NOTHROW(active_control_result(bad, review));
        bad["outcome"] = "complete";
        CHECK_THROWS(active_control_result(bad, review));
    }
}

TEST_CASE("WREX outcome review uses an explicit v5 handshake without new printer commands", "[WrexLocalProtocol]")
{
    const Json greeting = {{"protocol", 5}, {"mode", "outcome_review_pilot"}, {"transferEnabled", true},
        {"providers", {"moonraker", "flashforge"}}, {"actions", {"transfer", "start", "pause", "resume", "cancel"}}};
    CHECK_NOTHROW(outcome_pilot_hello(greeting));
    CHECK_THROWS(hello(greeting));
    CHECK_THROWS(transfer_hello(greeting));
    CHECK_THROWS(start_pilot_hello(greeting));
    CHECK_THROWS(active_pilot_hello(greeting));
    auto bad = greeting; bad["protocol"] = 4; bad["mode"] = "active_control_pilot";
    CHECK_NOTHROW(active_pilot_hello(bad));
    CHECK_THROWS(outcome_pilot_hello(bad));
    bad = greeting; bad["transferEnabled"] = false;
    CHECK_THROWS(outcome_pilot_hello(bad));
    bad = greeting; bad["actions"].push_back("reconcile");
    CHECK_THROWS(outcome_pilot_hello(bad));
    bad = greeting; bad["stockWriteAllowed"] = false;
    CHECK_THROWS(outcome_pilot_hello(bad));
    const auto frame = Json{{"version", 5}, {"id", 77}, {"ok", true}, {"result", greeting}}.dump() + "\n";
    CHECK_NOTHROW(outcome_pilot_hello(reply(frame, 77, 5)));
    CHECK_THROWS(reply(frame, 78, 5));
    CHECK_THROWS(reply(frame, 77, 4));
}

TEST_CASE("WREX outcome evidence binds reviews and accepts only read-only correlated estimates", "[WrexLocalProtocol]")
{
    const std::string artifact(32, 'a'), receipt(32, 'b'), operation(32, 'c'), hash(64, 'd');
    for (const std::string provider : {"moonraker", "flashforge"}) {
        const bool flash = provider == "flashforge";
        const Json printer = {{"firmware", "known-firmware"}, {"state", "standby"}};
        const Json tools = flash ? Json::array({
            {{"slot", 1}, {"material", "PETG"}, {"sliceColor", "#000000"}, {"physicalColor", "#1B1b1B"}, {"grams", 2.44}},
            {{"slot", 3}, {"material", "PETG"}, {"sliceColor", "#FF0000"}, {"physicalColor", "#F82D29"}, {"grams", .14}}}) : Json::array();
        const Json transfer = {{"filename", transfer_filename(artifact, provider)}, {"sha256", hash},
            {"printer", printer}, {"slice", {{"material", flash ? Json(nullptr) : Json("PETG")}, {"tools", tools}}}};
        const Json start = {{"filename", transfer.at("filename")}, {"operationId", operation},
            {"transferReceiptId", receipt}, {"printer", printer}};
        const Json pending = {{"transferReceiptId", receipt}, {"filename", transfer.at("filename")},
            {"firmware", printer.at("firmware")}, {"startOperationId", operation}, {"sha256", hash},
            {"sequence", 1}, {"inventoryApplied", false}, {"state", "observing"}, {"method", nullptr},
            {"minutes", nullptr}, {"centigrams", nullptr}, {"material", nullptr}, {"slots", Json::array()},
            {"jobKey", nullptr}, {"reason", "waiting_for_terminal"}, {"evidence", nullptr}};
        CHECK_NOTHROW(outcome_poll_result(pending, transfer, start, 1, provider, true));
        CHECK_NOTHROW(outcome_poll_result(pending, transfer, start, 1, provider, false));
        CHECK_THROWS(outcome_poll_result(pending, transfer, start, 2, provider, true));
        CHECK_THROWS(outcome_poll_result(pending, transfer, start, 0, provider, true));
        CHECK_THROWS(outcome_poll_result(pending, transfer, start, 1, "other", true));
        auto bad = pending; bad["inventoryApplied"] = true;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, true));
        bad = pending; bad["inventoryApplied"] = 0;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, true));
        bad = pending; bad["spoolId"] = "spool";
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, true));
        bad = pending; bad["reason"] = "cancelled";
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, true));
        bad["state"] = "manual_review";
        CHECK_NOTHROW(outcome_poll_result(bad, transfer, start, 1, provider, true));
        CHECK_NOTHROW(outcome_poll_result(bad, transfer, start, 1, provider, false));
        bad["centigrams"] = 10;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, false));

        for (const auto* key : {"transferReceiptId", "filename", "firmware", "startOperationId", "sha256"}) {
            bad = pending; bad[key] = "other";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 1, provider, true));
        }
        auto outcome = pending;
        outcome["state"] = "inspection_required";
        outcome["reason"] = nullptr;
        outcome["minutes"] = 8;
        outcome["sequence"] = 2;
        outcome["centigrams"] = flash ? 258 : 500;
        if (flash) {
            outcome["method"] = "sliced_estimate";
            outcome["slots"] = Json::array({
                {{"slot", 1}, {"material", "PETG"}, {"physicalColor", "#1B1b1B"}, {"centigrams", 244}},
                {{"slot", 3}, {"material", "PETG"}, {"physicalColor", "#F82D29"}, {"centigrams", 14}}});
            outcome["evidence"] = {{"liveLayerObserved", true}, {"terminalSamples", 2}, {"totalLayers", 16}};
        } else {
            outcome["method"] = "reported_length_ratio";
            outcome["material"] = "PETG";
            outcome["jobKey"] = "job_01:1760000000.5";
            outcome["evidence"] = {{"reportedLengthMm", 250}, {"slicedLengthMm", 500}, {"slicedGrams", 10}};
        }
        CHECK_NOTHROW(outcome_poll_result(outcome, transfer, start, 2, provider, true));
        CHECK_THROWS(outcome_poll_result(outcome, transfer, start, 2, provider, false));
        CHECK_THROWS(outcome_poll_result(outcome, transfer, start, 1, provider, true));
        CHECK_THROWS(outcome_poll_result(outcome, transfer, start, 2, flash ? "moonraker" : "flashforge", true));
        bad = outcome; bad["reason"] = "cancelled";
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        bad = outcome; bad["state"] = "complete";
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        bad = outcome; bad["centigrams"] = 0;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        bad = outcome; bad["centigrams"] = 100;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        bad = outcome; bad["minutes"] = 1.5;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        bad = outcome; bad["evidence"]["stockId"] = 1;
        CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        if (flash) {
            bad = outcome; bad["evidence"]["terminalSamples"] = 1;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["evidence"]["liveLayerObserved"] = false;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["evidence"]["totalLayers"] = 0;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"][0]["physicalColor"] = "#000000";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"][0]["material"] = "PLA";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"][0]["slot"] = 3;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"][0]["centigrams"] = 243; bad["slots"][1]["centigrams"] = 15;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"][0]["spoolId"] = "spool";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["slots"].erase(1);
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        } else {
            bad = outcome; bad["evidence"]["slicedLengthMm"] = 0;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["evidence"]["slicedGrams"] = -10;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["evidence"]["reportedLengthMm"] = 249;
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["material"] = "PLA";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
            bad = outcome; bad["jobKey"] = "some/path:1";
            CHECK_THROWS(outcome_poll_result(bad, transfer, start, 2, provider, true));
        }
    }
}

TEST_CASE("WREX recovery-only v6 capability and reply correlation", "[WrexLocalProtocol]")
{
    Json h = {{"protocol", 6}, {"mode", "operation_recovery"}, {"recoveryEnabled", true},
              {"providers", {"moonraker", "flashforge"}},
              {"operations", {"hello", "open", "list", "prepare", "confirm", "decline", "close", "shutdown"}}};
    CHECK_NOTHROW(recovery_hello(h));
    CHECK_THROWS(outcome_pilot_hello(h));
    CHECK_THROWS(active_pilot_hello(h));
    CHECK_THROWS(transfer_hello(h));
    CHECK_THROWS(hello(h));
    auto frame = Json{{"version", 6}, {"id", 22}, {"ok", true}, {"result", h}}.dump() + '\n';
    CHECK_NOTHROW(recovery_hello(reply(frame, 22, 6)));
    CHECK_THROWS(reply(frame, 21, 6));
    CHECK_THROWS(reply(frame, 22, 5));
    CHECK_THROWS(reply("{\"version\":5,\"id\":22,\"ok\":true,\"result\":{}}\n", 22, 6));
    CHECK_THROWS(reply("{\"version\":6,\"id\":22,\"ok\":false,\"error\":\"review_or_operation_rejected\"}\n", 22, 6));
    h["recoveryEnabled"] = false;
    CHECK_THROWS(recovery_hello(h));
    h["recoveryEnabled"] = 1;
    CHECK_THROWS(recovery_hello(h));
    h["recoveryEnabled"] = true;
    h["operations"].push_back("start");
    CHECK_THROWS(recovery_hello(h));
}

TEST_CASE("WREX recovery records demand exact scoped evidence", "[WrexLocalProtocol]")
{
    const std::string id(32, 'a'), other(32, 'b'), session(32, 'c');
    for (const auto* provider : {"moonraker", "flashforge"}) {
        Json record = {{"operationId", id}, {"action", "transfer"}, {"state", "pending"},
            {"exactTarget", true}, {"filename", transfer_filename(id, provider)}, {"recordedAt", nullptr}};
        Json partial = {{"operationId", other}, {"action", "cancel"}, {"state", "uncertain"},
            {"exactTarget", false}, {"filename", nullptr}, {"recordedAt", nullptr}};
        Json list = Json::array({record, partial});
        Json opened = {{"sessionId", session}, {"provider", provider}, {"records", list}};
        CHECK(recovery_opened(opened, provider) == session);
        CHECK_THROWS(recovery_opened(opened, std::string(provider) == "moonraker" ? "flashforge" : "moonraker"));
        CHECK_NOTHROW(recovery_list(Json{{"records", list}}, provider));
        list.push_back(record);
        CHECK_THROWS(recovery_records(list, provider));
        list = Json::array();
        for (int i = 0; i < 65; ++i) list.push_back(record);
        CHECK_THROWS(recovery_records(list, provider));
        auto bad = record;
        bad["filename"] = "wrong.3mf";
        CHECK_THROWS(recovery_record(bad, provider));
        bad = record; bad["exactTarget"] = false;
        CHECK_THROWS(recovery_record(bad, provider));
        bad["filename"] = nullptr;
        CHECK_NOTHROW(recovery_record(bad, provider));
        bad = record; bad["recordedAt"] = "2026-12-01";
        CHECK_THROWS(recovery_record(bad, provider));
        bad = record; bad["state"] = "acknowledged";
        CHECK_THROWS(recovery_record(bad, provider));
        bad = record; bad["exactTarget"] = 1;
        CHECK_THROWS(recovery_record(bad, provider));
        for (const auto* action : {"start", "pause", "resume", "cancel"}) {
            bad = record; bad["action"] = action;
            CHECK_THROWS(recovery_record(bad, provider));
            bad["filename"] = nullptr;
            CHECK_NOTHROW(recovery_record(bad, provider));
        }
    }
}

TEST_CASE("WREX recovery review binds selected exact record and fresh read-only evidence", "[WrexLocalProtocol]")
{
    const std::string id(32, 'a'), other(32, 'b');
    Json record = {{"operationId", id}, {"action", "start"}, {"state", "uncertain"},
        {"exactTarget", true}, {"filename", nullptr}, {"recordedAt", nullptr}};
    Json v = {{"reviewId", std::string(32, 'd')}, {"record", record}, {"expiresSeconds", 60},
        {"observation", {{"reachable", true}, {"state", "printing"}, {"filename", "live.3mf"},
            {"observedAt", "2026-12-28T02:01:23.456+00:00"}}}};
    CHECK_NOTHROW(recovery_review(v, record, "flashforge"));
    auto bad = v;
    bad["record"]["operationId"] = other;
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["record"]["state"] = "pending";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["reachable"] = false;
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["state"] = "unknown";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["observedAt"] = "yesterday";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["observedAt"] = "2026-02-29T02:01:23.456+00:00";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["filename"] = "../other.3mf";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["filename"] = "C:\\other.3mf";
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["filename"] = "other.3mf";
    CHECK_THROWS(recovery_review(bad, record, "moonraker"));
    bad = v; bad["observation"]["filename"] = nullptr;
    CHECK_NOTHROW(recovery_review(bad, record, "flashforge"));
    bad = v; bad["observation"]["filename"] = "folder/print.GCODE";
    CHECK_NOTHROW(recovery_review(bad, record, "moonraker"));

    bad = v; bad["expiresSeconds"] = 600;
    CHECK_THROWS(recovery_review(bad, record, "flashforge"));
    auto partial = record; partial["exactTarget"] = false;
    bad = v; bad["record"] = partial;
    CHECK_THROWS(recovery_review(bad, partial, "flashforge"));
    auto remains = record; remains["operationId"] = other;
    Json confirm = {{"resolved", true}, {"records", Json::array({remains})}};
    CHECK_NOTHROW(recovery_confirmed(confirm, record, "flashforge"));
    CHECK_THROWS(recovery_confirmed(confirm, partial, "flashforge"));
    confirm["records"].push_back(record);
    CHECK_THROWS(recovery_confirmed(confirm, record, "flashforge"));
    confirm["records"] = Json::array(); confirm["resolved"] = 1;
    CHECK_THROWS(recovery_confirmed(confirm, record, "flashforge"));
    confirm["resolved"] = true; confirm["inventoryApplied"] = false;
    CHECK_THROWS(recovery_confirmed(confirm, record, "flashforge"));
}

TEST_CASE("Saved LAN protocol is isolated and never exposes credentials", "[WrexLocalProtocol]")
{
    Json h = {{"protocol",7},{"mode","saved_lan_observation"},{"providers",{"moonraker","flashforge"}},
        {"operations",{"hello","list","save","forget","open","poll","close","shutdown"}}};
    CHECK_NOTHROW(profile_hello(h));
    h["operations"].push_back("execute");
    CHECK_THROWS(profile_hello(h));
    const std::string id(32,'a');
    Json row = {{"profileId",id},{"provider","flashforge"},{"model","Creator 5 Pro"},
        {"address","http://192.168.1.20:8898"},{"state","saved"}};
    Json rows = Json::array({row});
    CHECK(profile_records(Json{{"records",rows}},"list") == rows);
    CHECK(profile_records(Json{{"records",rows},{"savedProfileId",id}},"save") == rows);
    CHECK_THROWS(profile_records(Json{{"records",rows},{"forgottenProfileId",id}},"forget"));
    CHECK_THROWS(profile_records(Json{{"records",Json::array({row,row})}},"list"));
    row["checkCode"] = "synthetic";
    CHECK_THROWS(profile_records(Json{{"records",Json::array({row})}},"list"));
    row.erase("checkCode");
    row["address"] = "https://external.invalid";
    CHECK_THROWS(profile_records(Json{{"records",Json::array({row})}},"list"));
    row = Json{{"profileId",id},{"provider",nullptr},{"model",nullptr},{"address",nullptr},{"state","unavailable"}};
    CHECK(profile_records(Json{{"records",Json::array({row})}},"list").size() == 1);
}

TEST_CASE("Saved control and recovery negotiate distinct exact capabilities", "[WrexLocalProtocol]")
{
    const std::string id(32,'a'), session(32,'b');
    Json row = {{"profileId",id},{"provider","flashforge"},{"model","Creator 5 Pro"},
        {"address","http://192.168.1.20:8898"},{"state","saved"}};
    CHECK(saved_open_args(row) == Json({{"profileId",id},{"provider","flashforge"},
        {"address","http://192.168.1.20:8898"},{"operatorHandoffConfirmed",true}}));
    CHECK_NOTHROW(saved_live_session(id,row,true));
    CHECK_NOTHROW(saved_live_session(session,row,false));
    CHECK_THROWS(saved_live_session(id,row,false));
    CHECK_THROWS(saved_live_session(session,row,true));
    CHECK_THROWS(saved_live_session("bad",row,false));
    auto bad = row; bad["checkCode"] = "synthetic";
    CHECK_THROWS(saved_open_args(bad));
    bad = {{"profileId",id},{"provider",nullptr},{"model",nullptr},{"address",nullptr},{"state","unavailable"}};
    CHECK_THROWS(saved_open_args(bad));
    const std::vector<std::string> modes{"transfer_only","transfer_start_pilot","active_control_pilot","outcome_review_pilot"};
    for (int i=0;i<4;++i) {
        Json actions = Json::array({"transfer"});
        if (i>=1) actions.push_back("start");
        if (i>=2) for (const auto* action : {"pause","resume","cancel"}) actions.push_back(action);
        Json h = {{"protocol",8},{"mode","saved_"+modes[i]},{"transferEnabled",true},
            {"providers",{"moonraker","flashforge"}},{"actions",actions}};
        CHECK_NOTHROW(saved_control_hello(h,i>=1,i>=2,i>=3));
        bad=h; bad["protocol"]=i+2;
        CHECK_THROWS(saved_control_hello(bad,i>=1,i>=2,i>=3));
        bad=h; bad["mode"]=modes[i];
        CHECK_THROWS(saved_control_hello(bad,i>=1,i>=2,i>=3));
        bad=h; bad["transferEnabled"]=false;
        CHECK_THROWS(saved_control_hello(bad,i>=1,i>=2,i>=3));
        bad=h; bad["actions"].push_back("emergency_stop");
        CHECK_THROWS(saved_control_hello(bad,i>=1,i>=2,i>=3));
        CHECK_THROWS(saved_control_hello(h,false,true,false));
        CHECK_THROWS(saved_control_hello(h,false,false,true));
    }
    Json recovery = {{"protocol",9},{"mode","saved_operation_recovery"},{"recoveryEnabled",true},
        {"providers",{"moonraker","flashforge"}},
        {"operations",{"hello","open","list","prepare","confirm","decline","close","shutdown"}}};
    CHECK_NOTHROW(saved_recovery_hello(recovery));
    bad=recovery; bad["protocol"]=6;
    CHECK_THROWS(saved_recovery_hello(bad));
    bad=recovery; bad["mode"]="operation_recovery";
    CHECK_THROWS(saved_recovery_hello(bad));
    bad=recovery; bad["operations"].push_back("transfer");
    CHECK_THROWS(saved_recovery_hello(bad));
    bad=recovery; bad["recoveryEnabled"]=false;
    CHECK_THROWS(saved_recovery_hello(bad));
}
