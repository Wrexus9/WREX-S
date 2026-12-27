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
