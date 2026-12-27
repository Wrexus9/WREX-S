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
