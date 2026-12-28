#include "slic3r/Utils/WrexMediaProtocol.hpp"
#include <catch2/catch_test_macros.hpp>

using namespace Slic3r::WrexMedia;
using namespace std::chrono_literals;

namespace {
const Id profile=id_from_hex(std::string(32,'a')), instance=id_from_hex(std::string(32,'b'));
std::array<std::uint8_t,header_size> bytes(std::uint64_t seq, State state, std::uint32_t size)
{
    std::array<std::uint8_t,header_size> b{};
    b[0]='W';b[1]='R';b[2]='C';b[3]='1';
    std::copy(profile.begin(),profile.end(),b.begin()+4);
    std::copy(instance.begin(),instance.end(),b.begin()+20);
    for (int i=43;i>=36;--i) { b[i]=std::uint8_t(seq);seq>>=8; }
    b[44]=std::uint8_t(state);
    for (int i=48;i>=45;--i) { b[i]=std::uint8_t(size);size>>=8; }
    return b;
}
// Synthetic SOF marker, not an actual decoded image.
std::vector<std::uint8_t> jpeg()
{
    return {255,216,255,224,0,4,0,0,255,192,0,8,8,0,16,0,32,1,255,217};
}
}

TEST_CASE("Camera packet rejects invalid header before allocating media", "[WrexMediaProtocol]")
{
    auto b=bytes(3,State::Preview,20);
    auto h=parse_header(b,profile,instance);
    CHECK(h.sequence==3);
    CHECK(h.length==20);
    CHECK(h.state==State::Preview);
    b[0]='X'; CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Preview,20); b[4]^=1;
    CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Preview,20); b[20]^=1;
    CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Preview,max_jpeg+1); CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Preview,0); CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(0,State::Preview,20); CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Stopped,20); CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(3,State::Disabled,0); b[44]=255; CHECK_THROWS(parse_header(b,profile,instance));
    b=bytes(0x100000002ULL,State::Connecting,0);
    CHECK(parse_header(b,profile,instance).sequence==0x100000002ULL);
    CHECK_THROWS(id_from_hex("invalid"));
    CHECK_THROWS(id_from_hex(std::string(32,'A')));
}

TEST_CASE("Camera preview bounds JPEG dimensions and generation freshness", "[WrexMediaProtocol]")
{
    auto frame=jpeg();
    const auto d=dimensions(frame);
    CHECK(d.has_value()); CHECK(d->width==32); CHECK(d->height==16);
    auto bad=frame; bad[15]=255;
    CHECK_FALSE(dimensions(bad).has_value());
    bad=frame; bad[10]=255;
    CHECK_FALSE(dimensions(bad).has_value());
    bad=frame; bad.pop_back();
    CHECK_FALSE(dimensions(bad).has_value());

    Receiver r(profile,instance);
    const auto now=Clock::time_point{}+100s;
    auto h=parse_header(bytes(1,State::Preview,frame.size()),profile,instance);
    CHECK(r.accept(h,frame,now-1s,now));
    CHECK(r.snapshot(now).jpeg==frame);
    CHECK_FALSE(r.accept(h,frame,now+16s,now+17s));
    auto next=h; next.sequence=5;
    CHECK_FALSE(r.accept(next,frame,now,now+21s));
    CHECK(r.snapshot(now+21s).state==State::Stale);
    CHECK(r.snapshot(now+21s).jpeg.empty());
    next.instance[0]^=1;
    CHECK_FALSE(r.accept(next,frame,now+21s,now+22s));
    next=h; next.sequence=2;
    CHECK(r.accept(next,frame,now+21s,now+22s));
    auto failed=next; failed.state=State::Unavailable; failed.length=0;
    CHECK(r.accept(failed,{},now+22s,now+23s));
    CHECK(r.snapshot(now+23s).jpeg.empty());
    CHECK_FALSE(r.accept(next,frame,now+23s,now+24s));
    next.sequence=3;
    CHECK_THROWS(r.accept(next,bad,now+24s,now+25s));
    r.close();
    CHECK_FALSE(r.accept(next,frame,now+25s,now+26s));
    CHECK(r.snapshot(now+26s).state==State::Stopped);
}

#include "slic3r/Utils/WrexMediaControl.hpp"
TEST_CASE("Camera control handshake is separate, exact, and bound to the fresh session", "[wrex_media]")
{
    using Slic3r::WrexLocal::Json;
    Json hello={{"protocol",10},{"mode","saved_camera_observation"},{"providers",Json::array({"flashforge"})},
        {"operations",Json::array({"hello","open","poll","camera_enable","camera_disable","camera_status","close","shutdown"})},
        {"media","WRC1"},{"maxFrameBytes",384*1024}};
    CHECK_NOTHROW(validate_hello(hello));
    for (auto key: {"protocol","mode","providers","operations","media","maxFrameBytes"}) {
        auto bad=hello;
        bad[key]=nullptr;
        CHECK_THROWS(validate_hello(bad));
    }
    auto bad=hello;bad["execute"]=true;
    CHECK_THROWS(validate_hello(bad));
    const std::string session(32,'a'), generation(32,'b');
    const auto receipt=Json{{"profileId",session},{"instance",generation}};
    CHECK(enabled_instance(receipt,session)==instance);
    CHECK_THROWS(enabled_instance(receipt,generation));
    CHECK_THROWS(enabled_instance(Json{{"profileId",session},{"instance",session}},session));
    CHECK_THROWS(enabled_instance(Json{{"profileId",session},{"instance","bad"}},session));
    CHECK_THROWS(enabled_instance(Json{{"profileId",session},{"instance",generation},{"url","unexpected"}},session));
    const auto message=Json{{"version",10},{"id",1},{"ok",true},{"result",hello}}.dump()+"\n";
    CHECK(Slic3r::WrexLocal::reply(message,1,10)==hello);
    CHECK_THROWS(Slic3r::WrexLocal::reply(message,1,7));
    const auto reject=Json{{"version",10},{"id",2},{"ok",false},{"error","camera_request_rejected"}}.dump()+"\n";
    bool exact_rejection=false;
    try { Slic3r::WrexLocal::reply(reject,2,10); }
    catch (const Slic3r::WrexLocal::ControlRejected&) { exact_rejection=true; }
    CHECK(exact_rejection);
    const auto fail=Json{{"version",10},{"id",2},{"ok",false},{"error","bridge_failure"}}.dump()+"\n";
    CHECK_THROWS(Slic3r::WrexLocal::reply(fail,2,10));
}
