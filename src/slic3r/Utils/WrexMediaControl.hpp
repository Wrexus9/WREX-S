#pragma once

#include "WrexLocalProtocol.hpp"
#include "WrexMediaProtocol.hpp"

namespace Slic3r::WrexMedia {
inline void validate_hello(const WrexLocal::Json& v)
{
    using WrexLocal::Json;
    require(WrexLocal::exact_keys(v,{"protocol","mode","providers","operations","media","maxFrameBytes"}) &&
        WrexLocal::integer_is(v.at("protocol"),10) && v.at("mode")=="saved_camera_observation" &&
        v.at("providers")==Json::array({"flashforge"}) &&
        v.at("operations")==Json::array({"hello","open","poll","camera_enable","camera_disable",
                                        "camera_status","close","shutdown"}) &&
        v.at("media")=="WRC1" && WrexLocal::integer_is(v.at("maxFrameBytes"),max_jpeg));
}
inline Id enabled_instance(const WrexLocal::Json& v, const std::string& session)
{
    require(WrexLocal::exact_keys(v,{"profileId","instance"}) && v.at("profileId")==session &&
        v.at("instance").is_string());
    const auto id=id_from_hex(v.at("instance").get<std::string>());
    require(id!=id_from_hex(session));
    return id;
}
} // namespace Slic3r::WrexMedia
