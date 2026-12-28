#include "slic3r/Utils/WrexCombinedCameraSession.hpp"
#include <catch2/catch_test_macros.hpp>

using namespace Slic3r::WrexMedia;

TEST_CASE("Combined camera control is separately negotiated and requires accepted gate", "[WrexCombinedCameraProtocol]")
{
    using Slic3r::WrexLocal::Json;
    const Json hello={{"protocol",11},{"mode","saved_camera_control_pilot"},
        {"transferEnabled",true},{"providers",Json::array({"flashforge"})},
        {"actions",Json::array({"transfer","start","pause","resume","cancel"})},
        {"media","WRC1"},{"maxFrameBytes",384*1024},
        {"cameraOperations",Json::array({"camera_enable","camera_disable","camera_status"})}};
    CHECK_NOTHROW(validate_combined_hello(hello));
    for (auto field: {"protocol","mode","transferEnabled","providers","actions",
                     "media","maxFrameBytes","cameraOperations"}) {
        auto bad=hello;bad[field]=nullptr;
        CHECK_THROWS(validate_combined_hello(bad));
    }
    auto bad=hello;bad["transferEnabled"]=false;
    CHECK_THROWS(validate_combined_hello(bad));
    bad=hello;bad["providers"].push_back("moonraker");
    CHECK_THROWS(validate_combined_hello(bad));
    bad=hello;bad["actions"].push_back("emergency_stop");
    CHECK_THROWS(validate_combined_hello(bad));
    bad=hello;bad["cameraOperations"].push_back("record");
    CHECK_THROWS(validate_combined_hello(bad));
    CHECK(slot_state(Json{{"cameraState","stopping"}})==SlotState::Stopping);
    CHECK(slot_state(Json{{"cameraState","disabled"}})==SlotState::Disabled);
    CHECK_THROWS(slot_state(Json{{"cameraState","enabled"},{"url","unexpected"}}));
    CHECK_THROWS(slot_state(Json{{"cameraState","ready"}}));
}

TEST_CASE("Combined media generation quiesces and drains without losing its control owner", "[WrexCombinedCameraProtocol]")
{
    const Id sid=id_from_hex(std::string(32,'a')), first=id_from_hex(std::string(32,'b')),
             second=id_from_hex(std::string(32,'c'));
    using Phase=CombinedPreviewLifecycle::Phase;
    CombinedPreviewLifecycle lane(sid);
    CHECK(lane.phase()==Phase::Disabled);
    CHECK_FALSE(lane.begin_pull().has_value());
    CHECK(lane.begin_enable());
    CHECK_THROWS(lane.enabled(sid));
    lane.enabled(first);
    CHECK(lane.begin_pull()==first);
    CHECK_FALSE(lane.begin_pull().has_value());
    lane.request_disable();
    CHECK(lane.phase()==Phase::Quiescing);
    CHECK_THROWS(lane.begin_disable());
    CHECK_FALSE(lane.begin_pull().has_value());
    CHECK_FALSE(lane.complete_pull(sid,first)); // drained, do not display
    CHECK_FALSE(lane.pending_pull());
    CHECK(lane.phase()==Phase::DisableReady);
    lane.begin_disable();
    lane.observe_stopped(SlotState::Stopping);
    CHECK(lane.phase()==Phase::WaitingStopped);
    CHECK_THROWS(lane.begin_enable());
    lane.observe_stopped(SlotState::Disabled);
    CHECK(lane.phase()==Phase::Disabled);
    CHECK(lane.begin_enable());
    CHECK_THROWS(lane.enabled(first)); // old generation never reusable
    lane.enabled(second);
    CHECK(lane.begin_pull()==second);
    CHECK(lane.complete_pull(sid,second));
    CHECK_FALSE(lane.pending_pull());
    lane.request_disable();
    CHECK(lane.phase()==Phase::DisableReady);
    lane.begin_disable();
    lane.observe_stopped(SlotState::Disabled);
    CHECK(lane.phase()==Phase::Disabled);
    CHECK_FALSE(lane.begin_pull().has_value());
}

TEST_CASE("Wrong generation or pipe fault is sticky only in the media lane", "[WrexCombinedCameraProtocol]")
{
    const Id sid=id_from_hex(std::string(32,'a')), first=id_from_hex(std::string(32,'b')),
             other=id_from_hex(std::string(32,'c'));
    using Phase=CombinedPreviewLifecycle::Phase;
    CombinedPreviewLifecycle lane(sid);
    CHECK(lane.begin_enable());
    lane.enabled(first);
    CHECK(lane.begin_pull()==first);
    CHECK_FALSE(lane.complete_pull(other,first));
    CHECK(lane.phase()==Phase::Faulted);
    CHECK_FALSE(lane.pending_pull());
    CHECK_FALSE(lane.begin_pull().has_value());
    CHECK_THROWS(lane.begin_enable());
    CombinedPreviewLifecycle another(sid);
    CHECK(another.begin_enable());
    another.enabled(first);
    another.request_disable();
    another.begin_disable();
    another.observe_stopped(SlotState::Unavailable);
    CHECK(another.phase()==Phase::Faulted);
}

TEST_CASE("Generation limit disables the media lane without authorizing another enable", "[WrexCombinedCameraProtocol]")
{
    const Id sid=id_from_hex(std::string(32,'a'));
    CombinedPreviewLifecycle lane(sid);
    using Phase=CombinedPreviewLifecycle::Phase;
    for (unsigned n=0; n<64; ++n) {
        Id generation{};
        generation[0]=static_cast<unsigned char>(n);
        CHECK(lane.begin_enable());
        lane.enabled(generation);
        lane.request_disable();
        lane.begin_disable();
        lane.observe_stopped(SlotState::Disabled);
    }
    CHECK_FALSE(lane.begin_enable());
    CHECK(lane.phase()==Phase::Faulted);
    CHECK_FALSE(lane.begin_pull().has_value());
}

TEST_CASE("Combined command replies preserve control errors and camera scope", "[WrexCombinedCameraProtocol]")
{
    using Slic3r::WrexLocal::Json;
    using Slic3r::WrexLocal::reply;
    using Slic3r::WrexLocal::ControlRejected;
    auto code=[&](unsigned version,const char* error) {
        try {
            reply(Json{{"version",version},{"id",1},{"ok",false},{"error",error}}.dump()+'\n',1,version);
        } catch (const ControlRejected& e) {
            return std::string(e.what());
        }
        return std::string{};
    };
    CHECK(code(11,"review_slot_1_changed")=="review_slot_1_changed");
    CHECK(code(11,"review_pending")=="review_pending");
    CHECK(code(11,"camera_request_rejected")=="camera_request_rejected");
    CHECK(code(11,"camera_unavailable")=="camera_unavailable");
    CHECK(code(11,"media_exit_unverified")=="media_exit_unverified");
    CHECK(code(8,"camera_unavailable")=="bridge_failure");
    CHECK(code(11,"arbitrary vendor details")=="bridge_failure");
    CHECK_THROWS(reply("{\"version\":11,\"id\":2,\"ok\":false,\"error\":\"camera_unavailable\"}\n",1,11));
    CHECK_THROWS(reply("{\"version\":8,\"id\":1,\"ok\":true,\"result\":{}}\n",1,11));
}

namespace {
using Slic3r::WrexLocal::Json;
using namespace std::chrono_literals;

struct TestCameraView {
    void publish(Frame frame) {
        std::lock_guard<std::mutex> lock(mutex);
        state=frame.state;
        if (state==State::Preview) ++previews;
    }
    std::mutex mutex;
    State state=State::Disabled;
    int previews=0;
};

struct TestCameraTransport {
    Json request(const char* name, const Json& args, bool, Clock::time_point) {
        const std::string op(name);
        if (op=="camera_enable") {
            if (reject) throw Slic3r::WrexLocal::ControlRejected("camera_unavailable");
            if (break_transport) throw std::runtime_error("invalid command framing");
            if (args.at("confirmed")!=true || args.at("sessionId")!=std::string(32,'a'))
                throw std::runtime_error("invalid test authorization");
            ++enables;
            return Json{{"profileId",std::string(32,'a')},{"instance",std::string(32,char('b'+enables-1))}};
        }
        if (op=="camera_disable") {
            ++disables;
            return Json{{"cameraState","stopping"}};
        }
        if (op=="camera_status") {
            ++status_checks;
            return Json{{"cameraState","disabled"}};
        }
        throw std::runtime_error("unexpected test command");
    }
    std::pair<Header,std::vector<std::uint8_t>> pull_media(
        const Id& profile, const Id& instance, const std::atomic<bool>& stop, Clock::time_point deadline)
    {
        ++pulls;
        while (block && !stop && Clock::now()<deadline)
            std::this_thread::sleep_for(2ms);
        if (fail_media || stop || Clock::now()>=deadline) throw std::runtime_error("test media fault");
        // Structurally valid synthetic SOF; the native GUI still validates
        // the real decoded JPEG dimensions at display time.
        std::vector<std::uint8_t> jpeg{255,216,255,224,0,4,0,0,255,192,0,8,8,0,16,0,32,1,255,217};
        return {Header{profile,instance,std::uint64_t(pulls.load()),State::Preview,
                       std::uint32_t(jpeg.size())},std::move(jpeg)};
    }
    void close_media() { ++media_closed; }
    int enables=0, disables=0, status_checks=0;
    bool reject=false, break_transport=false;
    std::atomic<bool> block{false},fail_media{false};
    std::atomic<int> pulls{0},media_closed{0};
};

template<class Predicate> bool wait_until(Predicate predicate)
{
    const auto deadline=Clock::now()+3s;
    while (!predicate() && Clock::now()<deadline) std::this_thread::sleep_for(5ms);
    return predicate();
}
}

TEST_CASE("Combined host services control slots without waiting for an in-flight media pull", "[WrexCombinedCameraProtocol]")
{
    TestCameraTransport transport;
    TestCameraView view;
    std::atomic<bool> wanted{false};
    std::atomic<CameraUiState> ui{CameraUiState::Inactive};
    {
        CombinedCameraSession<TestCameraTransport,TestCameraView> session(transport,std::string(32,'a'),view,wanted,ui);
        CHECK(ui.load()==CameraUiState::Disabled);
        transport.block=true;
        wanted=true;
        session.service(Clock::now()+2s);
        CHECK(ui.load()==CameraUiState::Preview);
        CHECK(wait_until([&] {return transport.pulls.load()==1;}));
        wanted=false;
        const auto before=Clock::now();
        session.service(Clock::now()+2s);
        CHECK(Clock::now()-before<1s);
        CHECK(ui.load()==CameraUiState::Stopping);
        CHECK(transport.disables==0);
        // Media is still blocked but the serialized executor was returned.
        session.service(Clock::now()+2s);
        CHECK(transport.disables==0);
        transport.block=false;
        CHECK(wait_until([&] {
            session.service(Clock::now()+2s);
            return ui.load()==CameraUiState::Disabled;
        }));
        CHECK(transport.disables==1);
        CHECK(transport.status_checks==1);
        CHECK(transport.media_closed.load()==0);
        {
            std::lock_guard<std::mutex> lock(view.mutex);
            CHECK(view.previews==0); // drained old generation was never displayed
        }
        wanted=true;
        session.service(Clock::now()+2s);
        CHECK(ui.load()==CameraUiState::Preview);
        CHECK(transport.enables==2);
        CHECK(wait_until([&] {
            std::lock_guard<std::mutex> lock(view.mutex);
            return view.previews>0;
        }));
        transport.fail_media=true;
        CHECK(wait_until([&] {return ui.load()==CameraUiState::Faulted;}));
        CHECK(wait_until([&] {return transport.media_closed.load()>0;}));
        session.service(Clock::now()+2s);
        CHECK(transport.enables==2);
    }
    CHECK(ui.load()==CameraUiState::Inactive);
}

TEST_CASE("Combined host treats a scoped camera failure differently from command framing failure", "[WrexCombinedCameraProtocol]")
{
    TestCameraTransport transport;
    TestCameraView view;
    std::atomic<bool> wanted{false};
    std::atomic<CameraUiState> ui{CameraUiState::Inactive};
    {
        CombinedCameraSession<TestCameraTransport,TestCameraView> session(transport,std::string(32,'a'),view,wanted,ui);
        wanted=true;
        transport.reject=true;
        CHECK_NOTHROW(session.service(Clock::now()+2s));
        CHECK(ui.load()==CameraUiState::Faulted);
        CHECK(wait_until([&] {return transport.media_closed.load()>0;}));
    }
    transport.reject=false;
    transport.break_transport=true;
    {
        CombinedCameraSession<TestCameraTransport,TestCameraView> session(transport,std::string(32,'a'),view,wanted,ui);
        wanted=true;
        // A shared command-channel failure cannot be claimed as ordinary
        // media failure and must propagate for owner teardown.
        CHECK_THROWS(session.service(Clock::now()+2s));
    }
}
