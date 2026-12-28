#pragma once

// Host negotiation/lifecycle for a single linked v11 control session.
// No pipe I/O, printer operations, UI dependencies or new ownership authority.
#include "slic3r/Utils/WrexMediaControl.hpp"
#include <cstddef>
#include <optional>
#include <set>

namespace Slic3r::WrexMedia {
inline void validate_combined_hello(const WrexLocal::Json& v)
{
    using WrexLocal::Json;
    require(WrexLocal::exact_keys(v,{"protocol","mode","transferEnabled","providers","actions",
                                     "media","maxFrameBytes","cameraOperations"}) &&
        WrexLocal::integer_is(v.at("protocol"),11) &&
        v.at("mode")=="saved_camera_control_pilot" &&
        v.at("transferEnabled").is_boolean() && v.at("transferEnabled")==true &&
        v.at("providers")==Json::array({"flashforge"}) &&
        v.at("actions")==Json::array({"transfer","start","pause","resume","cancel"}) &&
        v.at("media")=="WRC1" && WrexLocal::integer_is(v.at("maxFrameBytes"),max_jpeg) &&
        v.at("cameraOperations")==Json::array({"camera_enable","camera_disable","camera_status"}));
}

enum class SlotState { Enabled, Disabled, Stopping, Unavailable };
inline SlotState slot_state(const WrexLocal::Json& v)
{
    require(WrexLocal::exact_keys(v,{"cameraState"}));
    if (v.at("cameraState")=="enabled") return SlotState::Enabled;
    if (v.at("cameraState")=="disabled") return SlotState::Disabled;
    if (v.at("cameraState")=="stopping") return SlotState::Stopping;
    require(v.at("cameraState")=="unavailable");
    return SlotState::Unavailable;
}

// This is only the media lane state, not the printer/control session.
// Host serializes state transitions and feeds a separately bounded reader.
// Never block the command executor waiting for a media pull to drain.
class CombinedPreviewLifecycle {
public:
    enum class Phase { Disabled, Enabling, Preview, Quiescing, DisableReady,
                       Disabling, WaitingStopped, Faulted };
    explicit CombinedPreviewLifecycle(Id session) : m_session(session) {}
    Phase phase() const { return m_phase; }
    bool pending_pull() const { return m_pull_pending; }

    bool begin_enable()
    {
        require(m_phase==Phase::Disabled && !m_pull_pending);
        // Finite per-session memory. If exhausted, only preview is disabled
        // for this owner; never reset a linked job just to reopen a camera.
        if (m_generations.size()>=64) {
            fault();
            return false;
        }
        m_phase=Phase::Enabling;
        return true;
    }
    void enabled(const Id& generation)
    {
        require(m_phase==Phase::Enabling && generation!=m_session &&
                m_generations.count(generation)==0);
        m_generations.insert(generation);
        m_instance=generation;
        m_phase=Phase::Preview;
    }
    std::optional<Id> begin_pull()
    {
        if (m_phase!=Phase::Preview || m_pull_pending) return std::nullopt;
        require(m_instance.has_value());
        m_pull_pending=true;
        return m_instance;
    }
    // Called after reading the ENTIRE response under one pull deadline and
    // validating its header. In quiescing state drain, but never display it.
    // On malformed/timeout/EOF, caller must fault and close media ends only.
    bool complete_pull(const Id& session, const Id& instance)
    {
        if (!m_pull_pending || !m_instance || session!=m_session ||
            instance!=*m_instance || (m_phase!=Phase::Preview && m_phase!=Phase::Quiescing)) {
            fault();
            return false;
        }
        m_pull_pending=false;
        if (m_phase==Phase::Quiescing) {
            m_phase=Phase::DisableReady;
            return false;
        }
        return true;
    }
    void request_disable()
    {
        require(m_phase==Phase::Preview);
        m_phase=m_pull_pending ? Phase::Quiescing : Phase::DisableReady;
        // GUI invalidates display immediately; no newer pulls are scheduled.
    }
    void begin_disable()
    {
        require(m_phase==Phase::DisableReady && !m_pull_pending);
        m_phase=Phase::Disabling;
    }
    void observe_stopped(SlotState state)
    {
        require(m_phase==Phase::Disabling || m_phase==Phase::WaitingStopped);
        if (state==SlotState::Stopping) m_phase=Phase::WaitingStopped;
        else if (state==SlotState::Disabled) {
            m_instance.reset();
            m_phase=Phase::Disabled;
        } else {
            // Unavailable or an unexpected enabled reply cannot reopen a
            // media generation. Keep the control session operational.
            fault();
        }
    }
    // Fault is sticky for this child. Host clears preview and closes media
    // endpoints, not the child control pipes or linked job receipt.
    void fault()
    {
        m_pull_pending=false;
        m_instance.reset();
        m_phase=Phase::Faulted;
    }
private:
    Id m_session;
    std::optional<Id> m_instance;
    std::set<Id> m_generations;
    Phase m_phase=Phase::Disabled;
    bool m_pull_pending=false;
};
} // namespace Slic3r::WrexMedia
