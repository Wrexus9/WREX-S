#pragma once

#include "WrexCombinedCameraProtocol.hpp"
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace Slic3r::WrexMedia {

// The transport owns separately bounded media and serialized command pipes;
// the presentation owns one freshness-bounded frame. Isolated test doubles
// can exercise the same lifecycle and thread synchronization without Win32.
// Only the media lane uses these states. Operation status, receipts and
// journal remain in the established MonitorWorker command state machine.
enum class CameraUiState { Inactive, Disabled, Enabling, Preview, Stopping, Faulted };

template<class Transport, class Presentation>
class CombinedCameraSession {
public:
    CombinedCameraSession(Transport& child, std::string session, Presentation& view,
                          std::atomic<bool>& wanted, std::atomic<CameraUiState>& ui)
        : m_child(child), m_session(std::move(session)), m_id(WrexMedia::id_from_hex(m_session)),
          m_lifecycle(m_id), m_view(view), m_wanted(wanted), m_ui(ui)
    {
        m_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
        m_thread=std::thread([this] { media_loop(); });
        m_ui=CameraUiState::Disabled;
    }
    ~CombinedCameraSession() {
        // Only final owner teardown joins; normal stop drains asynchronously.
        m_abort=true;
        if (m_thread.joinable()) m_thread.join();
        m_child.close_media();
        m_wanted=false;
        m_ui=CameraUiState::Inactive;
        m_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
    }

    // Called only by the existing command executor in idle wait slots. A
    // caller checks queued physical actions first. A request already started
    // on the shared command pipe has a bounded deadline; a lost/malformed
    // command reply must fail closed, not send another request into it.
    // Skip short gaps rather than extending printer poll/review deadlines.
    void service(WrexMedia::Clock::time_point limit) {
        using namespace std::chrono_literals;
        using Phase=CombinedPreviewLifecycle::Phase;
        const auto now=Clock::now();
        if (limit-now<1s) return;
        const char* op=nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_lifecycle.phase()==Phase::Disabled && m_wanted) {
                if (!m_lifecycle.begin_enable()) { fault_locked(); return; }
                m_ui=CameraUiState::Enabling;
                m_view.publish({State::Connecting,{},std::nullopt});
                op="camera_enable";
            } else if (m_lifecycle.phase()==Phase::Preview && !m_wanted) {
                m_lifecycle.request_disable();
                m_ui=CameraUiState::Stopping;
                m_view.publish({State::Stopping,{},std::nullopt});
                m_stop_deadline=now+15s;
            }
            if (m_lifecycle.phase()==Phase::DisableReady) {
                m_lifecycle.begin_disable();
                op="camera_disable";
            } else if (m_lifecycle.phase()==Phase::WaitingStopped &&
                       now>=m_next_status) {
                op="camera_status";
            }
            if ((m_lifecycle.phase()==Phase::Quiescing ||
                 m_lifecycle.phase()==Phase::WaitingStopped || m_lifecycle.phase()==Phase::Disabling) &&
                now>=m_stop_deadline) {
                fault_locked();
                return;
            }
        }
        if (!op) return;
        const bool enabling=std::string(op)=="camera_enable";
        auto args=WrexLocal::Json{{"sessionId",m_session}};
        if (enabling) args["confirmed"]=true;
        WrexLocal::Json result;
        try {
            result=m_child.request(op,args,false,(std::min)(limit,now+1s));
        } catch (const WrexLocal::ControlRejected& e) {
            // Only explicit camera-scoped rejection leaves the command lane
            // synchronized. A broken/uncertain command transport fails closed.
            if (std::string(e.what())!="camera_request_rejected" &&
                std::string(e.what())!="camera_unavailable") throw;
            std::lock_guard<std::mutex> lock(m_mutex);
            fault_locked();
            return;
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_lifecycle.phase()==Phase::Faulted) return;
        try {
            if (enabling) {
                m_lifecycle.enabled(enabled_instance(result,m_session));
                m_ui=CameraUiState::Preview;
            } else {
                m_lifecycle.observe_stopped(slot_state(result));
                m_next_status=Clock::now()+500ms;
                if (m_lifecycle.phase()==Phase::Faulted) fault_locked();
                else if (m_lifecycle.phase()==Phase::Disabled) {
                    m_ui=CameraUiState::Disabled;
                    m_view.publish({State::Disabled,{},std::nullopt});
                }
            }
        } catch (...) {
            // The complete scoped reply was received but invalid for media.
            // Discard this lane, not the still synchronized command channel.
            fault_locked();
        }
    }
private:
    // Caller owns m_mutex. The media worker, not the command/UI worker,
    // closes its pipe ends after exiting any bounded pull.
    void fault_locked() {
        m_lifecycle.fault();
        m_ui=CameraUiState::Faulted;
        m_view.publish({WrexMedia::State::Unavailable,{},std::nullopt});
    }
    void media_loop() {
        using namespace std::chrono_literals;
        using Phase=CombinedPreviewLifecycle::Phase;
        std::optional<Id> receiver_id;
        std::optional<Receiver> receiver;
        State last=State::Connecting;
        try {
            while (!m_abort) {
                std::optional<Id> generation;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_lifecycle.phase()==Phase::Faulted) break;
                    // Stop request prevents even the next pull before the
                    // command executor has scheduled camera_disable.
                    if (m_wanted) generation=m_lifecycle.begin_pull();
                }
                if (!generation) {
                    std::this_thread::sleep_for(20ms);
                    continue;
                }
                if (!receiver_id || *receiver_id!=*generation) {
                    receiver.emplace(m_id,*generation);
                    receiver_id=generation;
                    last=State::Connecting;
                }
                const auto requested=Clock::now();
                auto packet=m_child.pull_media(m_id,*generation,m_abort,requested+pull_deadline);
                const bool accepted=receiver->accept(packet.first,std::move(packet.second),requested,Clock::now());
                const auto& frame=receiver->snapshot(Clock::now());
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_lifecycle.phase()==Phase::Faulted) break;
                    const bool display_frame=m_lifecycle.complete_pull(m_id,*generation);
                    if (display_frame && m_wanted && !m_abort &&
                        (frame.state!=last || (accepted && frame.state==State::Preview))) {
                        m_view.publish(frame);
                        last=frame.state;
                    }
                }
                for (int i=0;i<25 && !m_abort && m_wanted;++i)
                    std::this_thread::sleep_for(20ms);
            }
        } catch (...) {
            if (!m_abort) {
                std::lock_guard<std::mutex> lock(m_mutex);
                fault_locked();
            }
        }
        // EOF ends only the capture/pull side, not the command pipe.
        m_child.close_media();
    }
    Transport& m_child;
    std::string m_session;
    WrexMedia::Id m_id;
    WrexMedia::CombinedPreviewLifecycle m_lifecycle;
    Presentation& m_view;
    std::atomic<bool>& m_wanted;
    std::atomic<CameraUiState>& m_ui;
    std::atomic<bool> m_abort{false};
    std::mutex m_mutex;
    WrexMedia::Clock::time_point m_stop_deadline{},m_next_status{};
    std::thread m_thread;
};

} // namespace Slic3r::WrexMedia
