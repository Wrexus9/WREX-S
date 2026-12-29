#include "WrexLocalMonitor.hpp"
#ifdef _WIN32
#include "I18N.hpp"
#include "slic3r/Utils/WrexLocalProtocol.hpp"
#include "slic3r/Utils/WrexMediaProtocol.hpp"
#include "slic3r/Utils/WrexMediaControl.hpp"
#include "slic3r/Utils/WrexCombinedCameraProtocol.hpp"
#include "slic3r/Utils/WrexCombinedCameraSession.hpp"
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/dirdlg.h>
#include <wx/msgdlg.h>
#include <wx/statbmp.h>
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/mstream.h>
#include <wx/log.h>
#include <wx/filepicker.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <array>
#include <mutex>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <utility>

namespace Slic3r::GUI {
namespace {
using namespace WrexLocal;
using namespace std::chrono_literals;
// Sticky process-local fence if a child exit cannot be verified.
static std::atomic<bool> g_exit_uncertain{false};

// Anonymous pipes: explicitly inherit only child stdio and, for v10, two media handles.
// A job object also disposes of descendants of Windows' venv Python launcher.
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE value) : m_value(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return m_value; }
    HANDLE* put() { reset(); return &m_value; }
    void reset() {
        if (m_value && m_value != INVALID_HANDLE_VALUE) CloseHandle(m_value);
        m_value = nullptr;
    }
    bool valid() const { return m_value && m_value != INVALID_HANDLE_VALUE; }
private:
    HANDLE m_value = nullptr;
};

class Attributes {
public:
    Attributes() {
        SIZE_T length = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &length);
        m_buffer.resize(length);
        m_ptr = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(m_buffer.data());
        require(InitializeProcThreadAttributeList(m_ptr, 1, 0, &length) != FALSE);
    }
    ~Attributes() { DeleteProcThreadAttributeList(m_ptr); }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return m_ptr; }
private:
    std::vector<unsigned char> m_buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST m_ptr = nullptr;
};

class Child {
public:
    explicit Child(const std::filesystem::path& root, const std::atomic<bool>& stop, bool transfer = false, bool start_pilot = false, bool active_pilot = false, bool outcome_pilot = false, bool recovery_pilot = false, bool profile_pilot = false, std::atomic<bool>* exited = nullptr, bool saved_control = false, bool camera_pilot = false, bool combined_pilot = false) :
        m_stop(stop), m_version(combined_pilot ? 11 : camera_pilot ? 10 : saved_control ? (recovery_pilot ? 9 : 8) : profile_pilot ? 7 : recovery_pilot ? 6 : outcome_pilot ? 5 : active_pilot ? 4 : start_pilot ? 3 : transfer ? 2 : 1)
    {
        require((!start_pilot || transfer) && (!active_pilot || start_pilot) && (!outcome_pilot || active_pilot) &&
                (!recovery_pilot || (!transfer && !start_pilot && !active_pilot && !outcome_pilot)) &&
                (!profile_pilot || (!transfer && !start_pilot && !active_pilot && !outcome_pilot && !recovery_pilot)) &&
                (!saved_control || (!profile_pilot && (transfer || recovery_pilot))) &&
                (!camera_pilot || (!transfer && !start_pilot && !active_pilot && !outcome_pilot && !recovery_pilot && !profile_pilot && !saved_control && exited)) &&
                (!combined_pilot || (transfer && start_pilot && active_pilot && outcome_pilot &&
                                     saved_control && !camera_pilot && !profile_pilot && !recovery_pilot && exited)));
        m_exited = exited;
        const auto exe = root / L".venv" / L"Scripts" / L"python.exe";
        const auto script = root / (combined_pilot ? L"native_camera_control_bridge.py" : camera_pilot ? L"native_camera_observation.py" : saved_control ? L"native_saved_control_bridge.py" : profile_pilot ? L"native_profile_bridge.py" : recovery_pilot ? L"recovery_bridge.py" : transfer ? L"control_bridge.py" : L"local_bridge.py");
        require(root.is_absolute() && root.root_name().wstring().size() == 2 &&
                root.root_name().wstring()[1] == L':' && std::filesystem::is_regular_file(exe) &&
                std::filesystem::is_regular_file(script) && !m_stop);
        // No shell, no PATH lookup, no credentials in the command line or
        // environment. -E/-s ignore Python environment and user site packages.
        std::wstring command = L"\"" + exe.wstring() + L"\" -E -s -B \"" + script.wstring() + L"\" --stdio" + (combined_pilot ? L" --native-saved-camera-control-pilot" : camera_pilot ? L" --native-saved-camera-observation" : saved_control ? (recovery_pilot ? L" --native-saved-recovery-pilot" : outcome_pilot ? L" --native-saved-outcome-pilot" : active_pilot ? L" --native-saved-active-pilot" : start_pilot ? L" --native-saved-start-pilot" : L" --native-saved-transfer") : profile_pilot ? L" --native-saved-observation" : recovery_pilot ? L" --native-recovery-pilot" : outcome_pilot ? L" --native-outcome-pilot" : active_pilot ? L" --native-active-pilot" : start_pilot ? L" --native-start-pilot" : transfer ? L" --native-transfer" : L"");
        SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        Handle in_child, out_child;
        require(CreatePipe(in_child.put(), m_input.put(), &security, 65536) != FALSE);
        require(CreatePipe(m_output.put(), out_child.put(), &security, 65536) != FALSE);
        require(SetHandleInformation(m_input.get(), HANDLE_FLAG_INHERIT, 0) != FALSE);
        require(SetHandleInformation(m_output.get(), HANDLE_FLAG_INHERIT, 0) != FALSE);
        Handle err(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        require(err.valid());
        Attributes attrs;
        std::vector<HANDLE> inherits{in_child.get(), out_child.get(), err.get()};
        Handle media_in_child, media_out_child;
        if (camera_pilot || combined_pilot) {
            require(CreatePipe(media_in_child.put(), m_media_input.put(), &security, 65536) != FALSE);
            require(CreatePipe(m_media_output.put(), media_out_child.put(), &security, 65536) != FALSE);
            require(SetHandleInformation(m_media_input.get(), HANDLE_FLAG_INHERIT, 0) != FALSE);
            require(SetHandleInformation(m_media_output.get(), HANDLE_FLAG_INHERIT, 0) != FALSE);
            inherits.push_back(media_in_child.get());
            inherits.push_back(media_out_child.get());
            // Only kernel handle values, never credentials or camera addresses.
            command += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(media_in_child.get())) +
                       L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(media_out_child.get()));
        }
        require(UpdateProcThreadAttribute(attrs.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          inherits.data(), inherits.size()*sizeof(HANDLE), nullptr, nullptr) != FALSE);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = in_child.get();
        startup.StartupInfo.hStdOutput = out_child.get();
        startup.StartupInfo.hStdError = err.get();
        startup.lpAttributeList = attrs.get();
        *m_job.put() = CreateJobObjectW(nullptr, nullptr);
        require(m_job.valid());
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE);
        PROCESS_INFORMATION pi{};
        require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                               nullptr, root.c_str(), &startup.StartupInfo, &pi) != FALSE);
        *m_process.put() = pi.hProcess;
        Handle thread(pi.hThread);
        if (m_exited) *m_exited = false;
        if (!AssignProcessToJobObject(m_job.get(), m_process.get())) {
            TerminateProcess(m_process.get(), 1);
            if (m_exited) {
                *m_exited = WaitForSingleObject(m_process.get(), 3000) == WAIT_OBJECT_0;
                if (!*m_exited) g_exit_uncertain = true;
            }
            require(false);
        }
        if (ResumeThread(thread.get()) == DWORD(-1)) {
            finish();
            require(false);
        }
    }
    ~Child() { finish(); }

    Json request(const char* op, const Json& args, bool closing = false,
                 std::chrono::steady_clock::time_point deadline_cap = {})
    {
        const bool camera_closing = (m_version == 10 || m_version == 11) && closing &&
            (std::string(op) == "close" || std::string(op) == "shutdown");
        require(m_id < 2147483647 && (!m_stop || camera_closing) &&
            (deadline_cap == std::chrono::steady_clock::time_point{} || std::chrono::steady_clock::now() < deadline_cap));
        const auto id = ++m_id;
        auto data = Json{{"version", m_version}, {"id", id}, {"op", op}, {"args", args}}.dump() + '\n';
        // At most one outstanding request. The total request fits easily
        // into the empty 64 KiB pipe; no unbounded producer can fill it.
        require(data.size() <= (m_version >= 2 ? 36000 : 4096));
        DWORD written = 0;
        require(WriteFile(m_input.get(), data.data(), DWORD(data.size()), &written, nullptr) != FALSE &&
                written == data.size());
        SecureZeroMemory(data.data(), data.size());
        auto deadline = std::chrono::steady_clock::now() + (closing ? (camera_closing ? 12s : 2s) : (m_version == 10 && std::string(op) == "hello" ? 10s : m_version >= 2 && std::string(op) == "hello" ? 270s :
            (m_version >= 2 && std::string(op) == "execute" ? 180s :
            (m_version >= 4 && (std::string(op) == "active_poll" || std::string(op) == "outcome_poll") ? 12s : 40s))));
        if (deadline_cap != std::chrono::steady_clock::time_point{})
            deadline = (std::min)(deadline, deadline_cap);
        std::string frame;
        while (std::chrono::steady_clock::now() < deadline && (!m_stop || camera_closing)) {
            DWORD available = 0;
            require(PeekNamedPipe(m_output.get(), nullptr, 0, nullptr, &available, nullptr) != FALSE);
            if (available != 0) {
                char chunk[4096];
                DWORD count = 0;
                const DWORD wanted = available < sizeof(chunk) ? available : DWORD(sizeof(chunk));
                require(ReadFile(m_output.get(), chunk, wanted, &count, nullptr) != FALSE && count != 0);
                frame.append(chunk, count);
                require(frame.size() <= max_frame);
                if (frame.find('\n') != std::string::npos)
                    return reply(frame, id, m_version);
            } else {
                require(WaitForSingleObject(m_process.get(), 0) == WAIT_TIMEOUT);
                std::this_thread::sleep_for(20ms);
            }
        }
        throw std::runtime_error("WREX-C bridge stopped or timed out");
    }

    // Called only on the dedicated media thread, never the command or UI
    // thread. One byte into the empty pull pipe, then bounded exact reads.
    std::pair<WrexMedia::Header, std::vector<std::uint8_t>> pull_media(
        const WrexMedia::Id& session, const WrexMedia::Id& instance,
        const std::atomic<bool>& stopped, WrexMedia::Clock::time_point deadline)
    {
        require((m_version == 10 || m_version == 11) && m_media_input.valid() && m_media_output.valid() && !stopped);
        DWORD written=0;
        const char pull='F';
        require(WriteFile(m_media_input.get(), &pull, 1, &written, nullptr) && written==1);
        auto read_exact = [&](std::uint8_t* data, std::size_t size) {
            while (size && !stopped && WrexMedia::Clock::now()<deadline) {
                DWORD available=0;
                require(PeekNamedPipe(m_media_output.get(),nullptr,0,nullptr,&available,nullptr)!=FALSE);
                if (!available) { std::this_thread::sleep_for(20ms); continue; }
                DWORD count=0;
                const DWORD wanted=DWORD((std::min)(size,std::size_t(available)));
                require(ReadFile(m_media_output.get(),data,wanted,&count,nullptr) && count && count<=wanted);
                size-=count; data+=count;
            }
            require(!size && !stopped && WrexMedia::Clock::now()<=deadline);
        };
        std::array<std::uint8_t,WrexMedia::header_size> raw{};
        read_exact(raw.data(),raw.size());
        const auto header=WrexMedia::parse_header(raw,session,instance);
        std::vector<std::uint8_t> jpeg(header.length);
        read_exact(jpeg.data(),jpeg.size());
        return {header,std::move(jpeg)};
    }
    // Media thread must already have joined (or be the sole caller).
    void close_media() { m_media_input.reset(); m_media_output.reset(); }

private:
    // A pipe closing or parent process exiting is not proof descendants
    // exited. Shut down the owned job and observe its active-process count.
    // If verification fails, the UI refuses a subsequent connection.
    void finish() noexcept {
        if (!m_exited || !m_process.valid() || !m_job.valid()) return;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        TerminateJobObject(m_job.get(), 1);
        while (std::chrono::steady_clock::now() < deadline) {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
            if (QueryInformationJobObject(m_job.get(), JobObjectBasicAccountingInformation,
                    &info, sizeof(info), nullptr) && info.ActiveProcesses == 0 &&
                    WaitForSingleObject(m_process.get(), 0) == WAIT_OBJECT_0) {
                *m_exited = true;
                return;
            }
            std::this_thread::sleep_for(20ms);
        }
        g_exit_uncertain = true;
    }

    const std::atomic<bool>& m_stop;
    std::atomic<bool>* m_exited = nullptr;
    Handle m_input, m_output, m_process, m_job, m_media_input, m_media_output;
    std::uint32_t m_id = 0, m_version;
};

struct Config {
    std::filesystem::path root;
    std::string provider, address, serial, code;
    bool check_only;
    bool transfer = false;
    std::filesystem::path file;
    bool start_pilot = false;
    bool active_pilot = false;
    bool outcome_pilot = false;
    bool recovery_pilot = false;
    Json saved = nullptr;
    bool combined_pilot = false;

    Json open_args() const {
        if (!saved.is_null()) {
            require(saved.at("provider") == provider && saved.at("address") == address);
            return saved_open_args(saved);
        }
        return Json{{"provider", provider}, {"address", address}, {"serial", serial},
                    {"checkCode", code}, {"operatorHandoffConfirmed", true}};
    }
};

enum class Status { Idle, Connecting, Connected, Offline, Passed, Failed, Stopped, Reviewing, Reviewed, Sending, Transferred, Uncertain, NotSent, Rejected, StartReady, StartReviewing, StartReviewed, Starting, Started, StartUncertain, StartNotSent, StartRejected, ActiveReady, ActiveReviewing, ActiveReviewed, ActiveSending, ActiveTerminal, ActiveLost, ActiveNotSent, ActiveUncertain, ActiveDisconnected, OutcomeObserving, OutcomeInspection, OutcomeManual, RecoveryListed, RecoveryPreparing, RecoveryReviewed, RecoveryRecording, RecoveryResolved, RecoveryDeclined, RecoveryExpired, RecoveryRejected, RecoveryUncertain };
struct Reading {
    Status status = Status::Idle;
    Json data;
};

// One latest frame with independent media timing. GUI copies only revisions;
// a stalled worker cannot extend the displayed frame's freshness.
class CameraPresentation {
public:
    void publish(WrexMedia::Frame frame) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_frame=std::move(frame);
        m_observed=WrexMedia::Clock::now();
        ++m_revision;
    }
    std::optional<WrexMedia::Frame> read(std::uint64_t& revision) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_frame.state==WrexMedia::State::Preview &&
            WrexMedia::Clock::now()-m_observed>WrexMedia::frame_max_age) {
            m_frame={WrexMedia::State::Stale,{},std::nullopt};
            ++m_revision;
        }
        if (revision==m_revision) return std::nullopt;
        revision=m_revision;
        return m_frame;
    }
private:
    std::mutex m_mutex;
    WrexMedia::Frame m_frame{WrexMedia::State::Disabled,{},std::nullopt};
    WrexMedia::Clock::time_point m_observed{};
    std::uint64_t m_revision=0;
};

using WrexMedia::CameraUiState;
using CombinedCameraSession=WrexMedia::CombinedCameraSession<Child,CameraPresentation>;

class MonitorWorker {
public:
    ~MonitorWorker() { stop(); }
    Reading reading() {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reading;
    }
    bool running() const { return m_running; }
    bool exit_verified() const { return m_exit_verified; }
    bool join_idle() {
        if (m_running) return false;
        if (m_thread.joinable()) m_thread.join();
        return m_exit_verified;
    }
    bool writing() const { return m_running && m_confirm; }
    CameraUiState camera_state() const { return m_camera_state.load(); }
    bool camera_requested() const { return m_camera_requested.load(); }
    bool request_camera(bool enable) {
        if (!m_running || m_stop ||
            (enable ? m_confirm || camera_state()!=CameraUiState::Disabled || m_camera_requested :
                      camera_state()!=CameraUiState::Preview || !m_camera_requested)) return false;
        // Stop intent only invalidates image immediately; the serialized
        // camera_disable waits until any outstanding control call finishes.
        m_camera_requested=enable;
        if (!enable) m_camera_view.publish({WrexMedia::State::Stopping,{},std::nullopt});
        return true;
    }
    std::optional<WrexMedia::Frame> camera_frame(std::uint64_t& revision) {
        return m_camera_view.read(revision);
    }
    void confirm() { m_confirm = true; }
    bool start_requested() const { return m_start_requested; }
    void request_start_review(Json options) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_start_options = std::move(options);
        }
        m_start_requested = true;
    }
    bool active_fresh() {
        std::lock_guard<std::mutex> lock(m_mutex);
        return active_fresh_locked();
    }
    // The UI can request but never call the bridge directly. A renewed poll
    // may advance sequence while a confirmation dialog is open; job and state
    // must still match, and the worker re-polls before review and execution.
    bool request_active_review(const std::string& action, const Json& observed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running || m_stop || m_reading.status != Status::ActiveReady ||
            !active_fresh_locked() || m_confirm || !m_active_request.empty())
            return false;
        const auto& current = m_reading.data;
        if (current.at("transferReceiptId") != observed.at("transferReceiptId") ||
            current.at("filename") != observed.at("filename") ||
            current.at("firmware") != observed.at("firmware") ||
            current.at("state") != observed.at("state") || !active_action_allowed(current, action))
            return false;
        m_active_request = action;
        m_reading.status = Status::ActiveReviewing;
        return true;
    }
    bool confirm_active_review(const Json& reviewed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running || m_stop || m_confirm || m_active_declined || m_reading.status != Status::ActiveReviewed ||
            !active_fresh_locked() || m_reading.data != reviewed)
            return false;
        m_confirm = true;
        return true;
    }
    void decline_active_review(const Json& reviewed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_running && !m_stop && !m_confirm && m_reading.status == Status::ActiveReviewed &&
            m_reading.data == reviewed)
            m_active_declined = true;
    }
    bool request_recovery_review(const Json& selected) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running || m_stop || m_confirm || m_reading.status != Status::RecoveryListed ||
            selected.at("exactTarget") != true) return false;
        const auto& records = m_reading.data.at("records");
        if (std::find(records.begin(), records.end(), selected) == records.end()) return false;
        m_recovery_requested = selected;
        m_reading.status = Status::RecoveryPreparing;
        return true;
    }
    bool recovery_fresh() {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reading.status == Status::RecoveryReviewed && !m_recovery_declined &&
            std::chrono::steady_clock::now() < m_recovery_deadline;
    }
    bool decide_recovery(const Json& reviewed, bool inspected) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running || m_stop || m_confirm || m_recovery_declined ||
            m_reading.status != Status::RecoveryReviewed || m_reading.data != reviewed ||
            std::chrono::steady_clock::now() >= m_recovery_deadline) return false;
        if (inspected) {
            m_confirm = true;
            m_reading.status = Status::RecoveryRecording;
        } else {
            m_recovery_declined = true;
        }
        return true;
    }
    void stop() {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
        if (m_active_phase) {
            const auto status = reading().status;
            if (status != Status::ActiveUncertain && status != Status::OutcomeInspection && status != Status::OutcomeManual)
                set(Status::ActiveDisconnected, Json{{"filename", m_start_filename}, {"proof", nullptr}});
        } else if (reading().status != Status::RecoveryResolved && reading().status != Status::RecoveryUncertain) {
            set(Status::Stopped);
        }
    }
    void start(Config config) {
        stop();
        if (!m_exit_verified) return;
        m_stop = false;
        m_camera_requested=false;
        m_camera_state=CameraUiState::Inactive;
        m_camera_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
        m_confirm = false;
        m_start_requested = false;
        m_start_phase = false;
        m_active_phase = false;
        m_active_issued = false;
        m_active_declined = false;
        m_active_request.clear();
        m_active_observed_at = {};
        m_start_filename.clear();
        m_recovery_requested = nullptr;
        m_recovery_deadline = {};
        m_recovery_declined = false;
        m_running = true;
        set(Status::Connecting);
        try {
            m_thread = std::thread([this, config = std::move(config)]() mutable {
                try {
                    const bool saved = !config.saved.is_null();
                    const bool saved_observation = saved && !config.transfer && !config.recovery_pilot;
                    Child child(config.root, m_stop, config.transfer, config.start_pilot, config.active_pilot, config.outcome_pilot,
                                config.recovery_pilot, saved_observation, &m_exit_verified,
                                (saved && !saved_observation) || config.combined_pilot, false, config.combined_pilot);
                    if (config.combined_pilot && config.check_only) {
                        combined_hello(child);
                        child.close_media();
                        require(child.request("shutdown",Json::object(),true)==Json{{"stopped",true}});
                        set(Status::Passed,Json{{"combined",true}});
                    } else if (config.recovery_pilot) {
                        run_recovery(child, config);
                    } else if (config.transfer) {
                        run_transfer(child, config);
                    } else {
                    if (saved_observation) profile_hello(child.request("hello", Json::object()));
                    else hello(child.request("hello", Json::object()));
                    if (config.check_only) {
                        // Open and close both providers using synthetic values.
                        // The established bridge performs no LAN I/O until poll.
                        for (const auto* provider : {"moonraker", "flashforge"}) {
                            const bool flash = std::string(provider) == "flashforge";
                            const auto session = opened(child.request("open",
                                Json{{"provider", provider}, {"address", "192.168.1.10"},
                                     {"serial", flash ? "synthetic-serial" : ""},
                                     {"checkCode", flash ? "synthetic-code" : ""},
                                     {"operatorHandoffConfirmed", true}}), provider);
                            require(child.request("close", Json{{"sessionId", session}}) == Json{{"closed", true}});
                        }
                        require(child.request("shutdown", Json::object()) == Json{{"stopped", true}});
                        set(Status::Passed);
                    } else {
                        auto args = config.open_args();
                        const auto session = opened(child.request("open", args), config.provider);
                        if (!config.saved.is_null()) saved_live_session(session, config.saved, true);
                        args.clear();
                        SecureZeroMemory(config.code.data(), config.code.size());
                        config.code.clear();
                        std::uint32_t sequence = 0;
                        while (!m_stop) {
                            set(Status::Connecting);
                            auto value = snapshot(child.request("poll", Json{{"sessionId", session}}),
                                                  config.provider, session, ++sequence);
                            if (value.is_null()) {
                                set(Status::Offline);
                                break;
                            }
                            set(Status::Connected, std::move(value));
                            for (int i = 0; i < 150 && !m_stop; ++i) std::this_thread::sleep_for(20ms);
                        }
                        // Cancellation destroys the owned job; a normal offline
                        // result uses the clean close/shutdown protocol.
                        if (!m_stop) {
                            require(child.request("close", Json{{"sessionId", session}}, true) == Json{{"closed", true}});
                            require(child.request("shutdown", Json::object(), true) == Json{{"stopped", true}});
                        }
                    }
                    }
                } catch (const ControlRejected& e) {
                    auto data = Json{{"error", e.what()}};
                    if (m_start_phase) {
                        data["filename"] = m_start_filename;
                        data["proof"] = nullptr;
                    }
                    set(config.recovery_pilot ? (m_confirm ? Status::RecoveryUncertain : Status::RecoveryRejected) :
                        m_active_phase ? (m_active_issued ? Status::ActiveUncertain : Status::ActiveLost) :
                        m_start_phase ? (m_confirm ? Status::StartUncertain : Status::StartRejected) :
                        (m_confirm ? Status::Uncertain : Status::Rejected), std::move(data));
                } catch (...) {
                    // Never forward raw JSON, vendor exceptions or credentials.
                    // Keep the independently correlated filename for inspection
                    // even if the start reply is lost or malformed.
                    const auto data = m_start_phase ?
                        Json{{"filename", m_start_filename}, {"proof", nullptr}} : Json(nullptr);
                    set(config.recovery_pilot ? (m_confirm ? Status::RecoveryUncertain : (m_stop ? Status::Stopped : Status::RecoveryRejected)) :
                        m_active_phase ? (m_active_issued ? Status::ActiveUncertain : Status::ActiveLost) :
                        m_start_phase ? (m_confirm ? Status::StartUncertain : Status::StartRejected) :
                        (m_confirm ? Status::Uncertain : (m_stop ? Status::Stopped : Status::Failed)), data);
                }
                m_camera_state=CameraUiState::Inactive;
                m_camera_requested=false;
                m_camera_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
                m_running = false;
            });
        } catch (...) {
            m_running = false;
            set(Status::Failed);
        }
    }
private:
    static void combined_hello(Child& child) {
        const auto greeting=child.request("hello",Json::object());
        if (greeting.contains("transferEnabled") && greeting.at("transferEnabled")==false)
            throw ControlRejected("windows_gate_failed");
        WrexMedia::validate_combined_hello(greeting);
    }

    // Recovery uses an independent process with a read-only inspection and one
    // exact journal acknowledgement. It never stages a slice or issues motion.
    void run_recovery(Child& child, Config& config) {
        const auto greeting = child.request("hello", Json::object());
        if (greeting.contains("recoveryEnabled") && greeting.at("recoveryEnabled").is_boolean() &&
            greeting.at("recoveryEnabled") == false)
            throw ControlRejected("windows_gate_failed");
        if (config.saved.is_null()) recovery_hello(greeting);
        else saved_recovery_hello(greeting);
        auto args = config.open_args();
        const auto opened = child.request("open", args);
        args.clear();
        SecureZeroMemory(config.code.data(), config.code.size());
        config.code.clear();
        const auto session = recovery_opened(opened, config.provider);
        if (!config.saved.is_null()) saved_live_session(session, config.saved, false);
        const auto session_args = Json{{"sessionId", session}};
        // Use a fresh list before allowing selection, independent of open.
        const auto listed = child.request("list", session_args);
        recovery_list(listed, config.provider);
        set(Status::RecoveryListed, listed);
        const auto close = [&] {
            // Closing cannot change the already validated resolve result.
            // No second acknowledgement is ever sent if a close reply is lost.
            if (!m_stop) try {
                require(child.request("close", session_args, true) == Json{{"closed", true}});
                require(child.request("shutdown", Json::object(), true) == Json{{"stopped", true}});
            } catch (...) {}
        };
        Json selected;
        while (!m_stop) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                selected = m_recovery_requested;
            }
            if (!selected.is_null()) break;
            std::this_thread::sleep_for(20ms);
        }
        if (m_stop) return;
        // Deadline starts before the network observation, not on UI display.
        const auto deadline = std::chrono::steady_clock::now() + 60s;
        const auto reviewed = child.request("prepare",
            Json{{"sessionId", session}, {"operationId", selected.at("operationId")}}, false, deadline);
        recovery_review(reviewed, selected, config.provider);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_recovery_deadline = deadline;
            m_reading = {Status::RecoveryReviewed, reviewed};
        }
        while (!m_stop) {
            bool declined = false, confirmed = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                declined = m_recovery_declined;
                confirmed = m_confirm;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                m_confirm = false;
                set(Status::RecoveryExpired, listed);
                close();
                return;
            }
            if (declined) {
                require(child.request("decline", Json{{"sessionId", session},
                    {"reviewId", reviewed.at("reviewId")}}, false, deadline) == Json{{"declined", true}});
                set(Status::RecoveryDeclined, listed);
                close();
                return;
            }
            if (confirmed) {
                const auto result = child.request("confirm", Json{{"sessionId", session},
                    {"operationId", selected.at("operationId")}, {"reviewId", reviewed.at("reviewId")},
                    {"operatorInspected", true}}, false, deadline);
                recovery_confirmed(result, selected, config.provider);
                // All other blocking records remain present. Reject an
                // inconsistent reply rather than showing a cleared journal.
                auto remaining = Json::array();
                for (const auto& record : listed.at("records"))
                    if (record.at("operationId") != selected.at("operationId")) remaining.push_back(record);
                require(result.at("records") == remaining);
                close();
                set(Status::RecoveryResolved, Json{{"operationId", selected.at("operationId")},
                    {"records", result.at("records")}});
                m_confirm = false;
                return;
            }
            std::this_thread::sleep_for(20ms);
        }
    }
    void run_transfer(Child& child, Config& config) {
        if (config.combined_pilot) {
            require(!config.saved.is_null() && config.provider=="flashforge" && config.transfer &&
                    config.start_pilot && config.active_pilot && config.outcome_pilot && !config.recovery_pilot);
            combined_hello(child);
        } else {
            auto greeting = child.request("hello", Json::object());
            if (greeting.contains("transferEnabled") && greeting.at("transferEnabled") == false)
                throw ControlRejected("windows_gate_failed");
            if (!config.saved.is_null()) saved_control_hello(greeting, config.start_pilot, config.active_pilot, config.outcome_pilot);
            else if (config.outcome_pilot) outcome_pilot_hello(greeting);
            else if (config.active_pilot) active_pilot_hello(greeting);
            else if (config.start_pilot) start_pilot_hello(greeting);
            else transfer_hello(greeting);
        }
        auto args = config.open_args();
        auto open = child.request("open", args);
        args.clear();
        SecureZeroMemory(config.code.data(), config.code.size());
        config.code.clear();
        const auto session = transfer_opened(open, config.provider);
        if (!config.saved.is_null()) saved_live_session(session, config.saved, false);
        std::unique_ptr<CombinedCameraSession> camera;
        if (config.combined_pilot)
            camera=std::make_unique<CombinedCameraSession>(child,session,m_camera_view,m_camera_requested,m_camera_state);
        set(Status::Reviewing);
        // Stream bounded selected-file bytes. No source paths, settings or
        // arbitrary commands cross the child protocol. WREX-C stages it once.
        require(std::filesystem::is_regular_file(config.file));
        const auto size = std::filesystem::file_size(config.file);
        require(size > 0 && size <= 25 * 1024 * 1024);
        std::ifstream input(config.file, std::ios::binary);
        require(input.is_open());
        require(child.request("stage_begin", Json{{"sessionId", session}, {"byteSize", size}}) ==
            Json{{"accepted", true}});
        std::array<char, 16384> buffer{};
        std::uint32_t offset = 0;
        const std::string digits = "0123456789abcdef";
        while (offset < size && !m_stop) {
            const auto count = (std::min)(size - offset, std::uintmax_t(buffer.size()));
            require(bool(input.read(buffer.data(), std::streamsize(count))));
            std::string hex;
            hex.reserve(size_t(count * 2));
            for (size_t i = 0; i < count; ++i) {
                const auto byte = static_cast<unsigned char>(buffer[i]);
                hex += digits[byte >> 4];
                hex += digits[byte & 15];
            }
            const auto ack = child.request("stage_chunk", Json{{"sessionId", session},
                {"offset", offset}, {"hex", hex}});
            offset += static_cast<std::uint32_t>(count);
            require(exact_keys(ack, {"received"}) && integer_is(ack.at("received"), offset));
        }
        if (m_stop) return;
        require(input.peek() == std::char_traits<char>::eof() && !input.bad());
        const auto ticket = child.request("stage_finish", Json{{"sessionId", session}});
        stage_ticket(ticket, config.provider, offset);
        const auto review = child.request("prepare", Json{{"sessionId", session},
            {"operationId", ticket.at("artifactId")}, {"action", "transfer"}, {"target", ticket}});
        transfer_review(review, ticket, config.provider);
        set(Status::Reviewed, review);
        const auto deadline = std::chrono::steady_clock::now() + 175s;
        while (!m_confirm && !m_stop && std::chrono::steady_clock::now() < deadline) {
            if (camera) camera->service(deadline);
            std::this_thread::sleep_for(20ms);
        }
        if (m_stop) return;
        if (!m_confirm || std::chrono::steady_clock::now() >= deadline) {
            set(Status::NotSent, review);
        } else {
            set(Status::Sending, review);
            auto execute = Json{{"sessionId", session}, {"operationId", review.at("operationId")},
                {"reviewId", review.at("reviewId")}, {"operatorConfirmed", true}};
            if (review.at("requiresPhysicalColorConfirmation") == true)
                execute["physicalColorsConfirmed"] = true;
            const auto result = child.request("execute", execute);
            if (config.start_pilot) start_pilot_transfer_result(result, review, config.provider);
            else transfer_result(result, review, config.provider);
            if (config.start_pilot && result.at("outcome") == "acknowledged") {
                // Transfer is complete. Only this live session can review a
                // physical start; never adopt a name after reconnect.
                m_start_filename = result.at("filename").get<std::string>();
                m_start_phase = true;
                m_confirm = false;
                run_start(child, config, session, review, result, camera.get());
            } else {
                set(result.at("outcome") == "acknowledged" ? Status::Transferred :
                    (result.at("outcome") == "not_sent" ? Status::NotSent : Status::Uncertain), result);
            }
        }
        if (camera) camera.reset(); // join media, close pipe ends before v11 close
        if (config.combined_pilot && m_stop) return;
        // A lost close acknowledgement must never lead to a retry. The
        // transfer result is already recorded durably by the companion.
        try {
            child.request("close", Json{{"sessionId", session}}, true);
            child.request("shutdown", Json::object(), true);
        } catch (...) {}
    }

    void run_start(Child& child, const Config& config, const std::string& session,
                   const Json& transfer_review, const Json& result, CombinedCameraSession* camera) {
        // Both user acknowledgements take place AFTER verified transfer. No
        // automatic dispatch, even when every check passes.
        set(Status::StartReady, Json{{"review", transfer_review}, {"transfer", result}});
        const auto review_deadline = std::chrono::steady_clock::now() + 180s;
        while (!m_start_requested && !m_stop && std::chrono::steady_clock::now() < review_deadline) {
            if (camera) camera->service(review_deadline);
            std::this_thread::sleep_for(20ms);
        }
        if (m_stop) return;
        if (!m_start_requested || std::chrono::steady_clock::now() >= review_deadline) {
            set(Status::StartNotSent, result);
            return;
        }
        Json options;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            options = m_start_options;
        }
        require(start_options(options, config.provider));
        // A start is a different operation, with an independent identifier.
        // The bridge binds it to the receipt, original artifact and owner.
        std::random_device random;
        std::string operation;
        const std::string digits = "0123456789abcdef";
        for (int i = 0; i < 16; ++i) {
            const auto byte = random() & 255;
            operation += digits[byte >> 4];
            operation += digits[byte & 15];
        }
        require(operation != transfer_review.at("operationId") && operation != result.at("transferReceiptId") &&
                operation != session);
        set(Status::StartReviewing, result);
        // The native timeout includes the preparation round trip, rather
        // than assuming that a modal dialog extends bridge authorization.
        const auto deadline = std::chrono::steady_clock::now() + 60s;
        const auto review = child.request("prepare", Json{{"sessionId", session},
            {"operationId", operation}, {"action", "start"},
            {"target", {{"transferReceiptId", result.at("transferReceiptId")}, {"startOptions", options}}},
            {"physicalReviewed", true}});
        start_review(review, result, transfer_review, operation, options, config.provider);
        set(Status::StartReviewed, review);
        while (!m_confirm && !m_stop && std::chrono::steady_clock::now() < deadline) {
            if (camera) camera->service(deadline);
            std::this_thread::sleep_for(20ms);
        }
        if (m_stop) return;
        if (!m_confirm || std::chrono::steady_clock::now() >= deadline) {
            set(Status::StartNotSent, result);
            return;
        }
        set(Status::Starting, review);
        const auto started = child.request("execute", Json{{"sessionId", session},
            {"operationId", operation}, {"reviewId", review.at("reviewId")}, {"operatorConfirmed", true}});
        start_result(started, review);
        if (config.active_pilot && started.at("outcome") == "acknowledged") {
            // Never reconnect to control an already-running print. The
            // current bridge retains its lease and the exact start receipt.
            m_active_phase = true;
            m_confirm = false;
            run_active(child, session, transfer_review, review, camera);
            // Never grant control again after a terminal observation. The v5
            // capability only extends the original lease for read-only evidence.
            const auto terminal = reading();
            if (config.outcome_pilot && !m_stop && terminal.status == Status::ActiveTerminal)
                run_outcome(child, session, transfer_review, review, config.provider,
                    terminal.data.at("state") == "complete", camera);
        } else {
            set(started.at("outcome") == "acknowledged" ? Status::Started :
                (started.at("outcome") == "not_sent" ? Status::StartNotSent : Status::StartUncertain), started);
        }
    }

    bool active_fresh_locked() const {
        return m_active_observed_at != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() - m_active_observed_at < 12s;
    }

    // All active communication stays in the original child. Poll while the
    // user reviews or confirms; any lost identity, unsupported observation,
    // stale reading, or terminal state permanently ends that control lease.
    void run_active(Child& child, const std::string& session, const Json& transferred_review,
                    const Json& started_review, CombinedCameraSession* camera) {
        std::uint32_t sequence = 0;
        std::string expected = "printing";
        std::set<std::string> operation_ids{
            session, transferred_review.at("operationId").get<std::string>(),
            transferred_review.at("reviewId").get<std::string>(),
            started_review.at("operationId").get<std::string>(),
            started_review.at("reviewId").get<std::string>(),
            started_review.at("transferReceiptId").get<std::string>()};
        Json observation;
        auto poll = [&]() {
            if (m_stop) return false;
            const auto began = std::chrono::steady_clock::now();
            observation = child.request("active_poll", Json{{"sessionId", session},
                {"transferReceiptId", started_review.at("transferReceiptId")}});
            active_poll_result(observation, started_review, ++sequence, expected);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                // Do not credit network delay as fresh observation time.
                m_active_observed_at = began;
            }
            if (observation.at("state") == "unavailable") {
                m_confirm = false;
                set(Status::ActiveLost, observation);
                return false;
            }
            if (observation.at("state") == "complete" || observation.at("state") == "cancelled") {
                m_confirm = false;
                set(Status::ActiveTerminal, observation);
                return false;
            }
            return true;
        };
        auto wait_for_poll = [&](bool review) {
            const auto next = std::chrono::steady_clock::now() + 2s;
            while (!m_stop && std::chrono::steady_clock::now() < next) {
                if (review && (m_confirm || m_active_declined)) break;
                if (!review) {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (!m_active_request.empty()) break;
                }
                if (camera) camera->service(next);
                std::this_thread::sleep_for(20ms);
            }
        };
        while (!m_stop) {
            if (!poll()) return;
            // Do not overwrite a review request made by the UI during poll.
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_active_request.empty()) m_reading = {Status::ActiveReady, observation};
            }
            wait_for_poll(false);
            if (m_stop) return;
            std::string action;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                action = std::move(m_active_request);
                m_active_request.clear();
            }
            if (action.empty()) continue;
            // Re-poll just before requesting a review. No stale UI selection
            // or pre-confirmed command is valid by itself.
            if (!poll()) return;
            require(active_action_allowed(observation, action));
            std::random_device random;
            std::string operation;
            const std::string digits = "0123456789abcdef";
            for (int i = 0; i < 16; ++i) {
                const auto byte = random() & 255;
                operation += digits[byte >> 4];
                operation += digits[byte & 15];
            }
            require(operation_ids.insert(operation).second);
            const auto deadline = std::chrono::steady_clock::now() + 60s;
            const auto review = child.request("prepare", Json{{"sessionId", session}, {"operationId", operation},
                {"action", action}, {"target", {{"transferReceiptId", started_review.at("transferReceiptId")}}},
                {"physicalReviewed", true}});
            active_control_review(review, observation, operation, action);
            require(operation_ids.insert(review.at("reviewId").get<std::string>()).second);
            if (!poll()) return;
            m_active_declined = false;
            set(Status::ActiveReviewed, review);
            while (!m_stop && !m_confirm && !m_active_declined && std::chrono::steady_clock::now() < deadline) {
                wait_for_poll(true);
                if (m_stop || m_confirm || m_active_declined || std::chrono::steady_clock::now() >= deadline) break;
                if (!poll()) return;
            }
            if (m_stop) return;
            if (m_active_declined || !m_confirm || std::chrono::steady_clock::now() >= deadline) {
                // The review was never executed. End the pilot rather than
                // keep an outstanding review or silently reauthorize it.
                m_confirm = false;
                set(Status::ActiveNotSent, review);
                return;
            }
            // Check again after the modal confirmation. Terminal/changed or
            // unverified job evidence must prevent crossing the write boundary.
            if (!poll()) return;
            if (std::chrono::steady_clock::now() >= deadline || !active_fresh()) {
                m_confirm = false;
                set(Status::ActiveNotSent, review);
                return;
            }
            set(Status::ActiveSending, review);
            m_active_issued = true;
            const auto result = child.request("execute", Json{{"sessionId", session}, {"operationId", operation},
                {"reviewId", review.at("reviewId")}, {"operatorConfirmed", true}});
            active_control_result(result, review);
            m_active_issued = false;
            m_confirm = false;
            if (result.at("outcome") != "acknowledged") {
                set(result.at("outcome") == "not_sent" ? Status::ActiveNotSent : Status::ActiveUncertain, result);
                return;
            }
            expected = active_result_state(action);
            if (expected == "cancelled") {
                auto terminal = result;
                terminal["state"] = expected;
                set(Status::ActiveTerminal, std::move(terminal));
                return;
            }
            // Pause/resume may enable a different command only after a new,
            // correlated observation of the acknowledged state.
            set(Status::ActiveReviewing, result);
        }
    }

    // This read-only stage cannot prepare/start/control a job, claim completion
    // or apply inventory. Waiting is bounded and no reconnect/adoption is allowed.
    void run_outcome(Child& child, const std::string& session, const Json& transferred_review,
                     const Json& started_review, const std::string& provider, bool allow_inspection,
                     CombinedCameraSession* camera)
    {
        m_confirm = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_active_request.clear();
            m_active_observed_at = {};
        }
        const auto local_status = [&](const char* reason) {
            // A local lack of validated evidence is not a bridge assertion.
            return Json{{"filename", started_review.at("filename")}, {"reason", reason}, {"inventoryApplied", false}};
        };
        set(Status::OutcomeObserving, local_status("waiting_for_terminal"));
        const auto deadline = std::chrono::steady_clock::now() + 60s;
        std::uint32_t sequence = 0;
        try {
            while (!m_stop && std::chrono::steady_clock::now() < deadline) {
                auto result = child.request("outcome_poll", Json{{"sessionId", session},
                    {"transferReceiptId", started_review.at("transferReceiptId")}}, false, deadline);
                outcome_poll_result(result, transferred_review, started_review, ++sequence, provider, allow_inspection);
                if (m_stop || std::chrono::steady_clock::now() >= deadline) break;
                if (result.at("state") == "inspection_required") {
                    set(Status::OutcomeInspection, std::move(result));
                    return;
                }
                if (result.at("state") == "manual_review") {
                    set(Status::OutcomeManual, std::move(result));
                    return;
                }
                // A cancelled job cannot become a completion candidate; even
                // an observing response is insufficient reason to wait longer.
                if (!allow_inspection) {
                    set(Status::OutcomeManual, local_status("cancelled"));
                    return;
                }
                set(Status::OutcomeObserving, std::move(result));
                const auto next = std::chrono::steady_clock::now() + 2s;
                while (!m_stop && std::chrono::steady_clock::now() < next &&
                       std::chrono::steady_clock::now() < deadline) {
                    if (camera) camera->service((std::min)(next,deadline));
                    std::this_thread::sleep_for(20ms);
                }
            }
            set(Status::OutcomeManual, local_status(m_stop ? "interrupted" : "terminal_unverified"));
        } catch (...) {
            set(Status::OutcomeManual, local_status(m_stop ? "interrupted" :
                std::chrono::steady_clock::now() >= deadline ? "terminal_unverified" : "invalid_evidence"));
            // A failed reply may leave an outstanding request or invalid
            // framing. Destroy the child instead of sending another request.
            m_stop = true;
        }
    }

    void set(Status status, Json data = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reading = {status, std::move(data)};
    }
    CameraPresentation m_camera_view;
    std::atomic<bool> m_camera_requested{false};
    std::atomic<CameraUiState> m_camera_state{CameraUiState::Inactive};
    std::mutex m_mutex;
    Reading m_reading;
    Json m_start_options;
    Json m_recovery_requested;
    bool m_recovery_declined = false;
    std::chrono::steady_clock::time_point m_recovery_deadline{};
    std::string m_active_request;
    std::chrono::steady_clock::time_point m_active_observed_at{};
    // Active phase and possible-write marker belong only to the worker
    // (or are reset/read after joining it).
    bool m_active_phase = false, m_active_issued = false;
    // m_start_phase is set/reset only by the worker or when it is joined.
    bool m_start_phase = false;
    std::string m_start_filename;
    std::atomic<bool> m_stop{false}, m_running{false}, m_confirm{false}, m_start_requested{false}, m_active_declined{false}, m_exit_verified{true};
    std::thread m_thread;
};

wxString display(const Json& value, double scale = 1.)
{
    if (value.is_number()) return wxString::Format("%.1f", value.get<double>() * scale);
    if (value.is_string()) return wxString::FromUTF8(value.get_ref<const std::string&>().c_str());
    return wxString(L"—");
}

wxString display_snapshot(const Json& t)
{
    // Only allowlisted UI data; never the raw vendor or protocol payload.
    wxString text = wxString::Format(_L("Reported state: %s"), display(t.at("state")));
    text += "\n" + wxString::Format(_L("Progress: %s %%   Elapsed: %s min"), display(t.at("progress"), 100),
                                    display(t.at("printSeconds"), 1. / 60));
    text += "\n" + wxString::Format(_L("Bed: %s / %s °C"), display(t.at("bedC")), display(t.at("bedTargetC")));
    const auto& actual = t.at("nozzleC");
    const auto& targets = t.at("targetNozzleC");
    for (std::size_t i = 0; i < (std::max)(actual.size(), targets.size()); ++i)
        text += "\n" + wxString::Format(_L("Tool %d: %s / %s °C"), int(i + 1),
                                         display(i < actual.size() ? actual.at(i) : Json(nullptr)),
                                         display(i < targets.size() ? targets.at(i) : Json(nullptr)));
    if (t.contains("slots"))
        for (const auto& slot : t.at("slots")) {
            const auto present = slot.at("present").is_null() ? _L("Unknown") :
                                 (slot.at("present") == true ? _L("Present") : _L("Not present"));
            text += "\n" + wxString::Format(_L("Slot %d: %s %s — %s"), slot.at("id").get<int>(),
                                              display(slot.at("material")), display(slot.at("color")), present);
        }
    if (t.at("detailAvailable") == false) text += "\n" + _L("Some printer details are unavailable.");
    return text;
}

wxString display_review(const Json& v)
{
    const auto& plan = v.at("slice");
    wxString text = wxString::Format(_L("Intended model: %s\nFirmware / software: %s\nPrinter state: standby"),
        display(plan.at("model")), display(v.at("printer").at("firmware")));
    text += "\n" + wxString::Format(_L("Remote filename: %s\nBytes: %s\nSHA-256: %s"),
        display(v.at("filename")), wxString::Format("%u", v.at("byteSize").get<unsigned>()), display(v.at("sha256")));
    if (plan.at("tools").empty())
        text += "\n" + wxString::Format(_L("Material: %s  Nozzle: %s mm"), display(plan.at("material")), display(plan.at("nozzle")));
    else {
        for (const auto& tool : plan.at("tools"))
            text += "\n" + wxString::Format(_L("Slot %d: %s — %s g; slice %s / loaded %s"),
                tool.at("slot").get<int>(), display(tool.at("material")), wxString::Format("%.2f", tool.at("grams").get<double>()),
                display(tool.at("sliceColor")), display(tool.at("physicalColor")));
        text += "\n" + wxString::Format(_L("Total estimate: %s g (no inventory deduction)"), wxString::Format("%.2f", plan.at("total").get<double>()));
    }
    for (const auto& w : plan.at("warnings"))
        text += "\n" + wxString::Format(_L("Slicer warning: %s"), display(w));
    if (v.at("requiresPhysicalColorConfirmation") == true)
        text += "\n" + _L("Different RGB values: confirm the actual physical colors in original slots. No remapping.");
    return text;
}

wxString display_start_review(const Json& v)
{
    wxString text = wxString::Format(_L("Remote file: %s\nFirmware / software: %s\nPrinter state: standby"),
        display(v.at("filename")), display(v.at("printer").at("firmware")));
    const auto& options = v.at("startOptions");
    if (options.is_null())
        text += "\n" + _L("K1 Max: no additional start options.");
    else {
        text += "\n" + wxString::Format(_L("Bed leveling: %s\nFlow calibration: %s"),
            options.at("bedLeveling") == true ? _L("Yes") : _L("No"),
            options.at("flowCalibration") == true ? _L("Yes") : _L("No"));
    }
    return text;
}

wxString active_action_label(const std::string& action)
{
    if (action == "pause") return _L("Pause");
    if (action == "resume") return _L("Resume");
    if (action == "cancel") return _L("Cancel print");
    return wxEmptyString;
}

wxString display_active_observation(const Json& v)
{
    return wxString::Format(_L("Linked remote job: %s\nFirmware / software: %s\nReported state: %s"),
        display(v.at("filename")), display(v.at("firmware")), display(v.at("state")));
}

wxString display_active_review(const Json& v)
{
    return wxString::Format(_L("Reviewed operation: %s\nLinked remote job: %s\nFirmware / software: %s\nReported state: %s"),
        active_action_label(v.at("action").get<std::string>()), display(v.at("filename")),
        display(v.at("printer").at("firmware")), display(v.at("printer").at("state")));
}

wxString outcome_reason_text(const Json& reason)
{
    if (reason == "waiting_for_terminal") return _L("Waiting for a correlated terminal observation.");
    if (reason == "waiting_for_history") return _L("Waiting for matching completed printer history.");
    if (reason == "waiting_for_live_layer") return _L("Live layer evidence has not yet been established.");
    if (reason == "confirming_completion") return _L("Waiting for a second matching terminal sample.");
    if (reason == "interrupted") return _L("Observation interrupted. Completion is not verified.");
    if (reason == "cancelled") return _L("Print was cancelled. This is not completion evidence.");
    if (reason == "fault") return _L("Printer fault or error. Inspect the printer.");
    if (reason == "history_invalid") return _L("Printer history does not establish the linked job outcome.");
    if (reason == "metadata_invalid") return _L("Slice or reported usage metadata is invalid.");
    if (reason == "mapping_changed") return _L("Original physical material or slot mapping changed.");
    if (reason == "unverified_start") return _L("Exact linked start was not established.");
    if (reason == "uncertain_control") return _L("A control operation is uncertain. Inspect the printer.");
    if (reason == "terminal_unverified") return _L("Terminal evidence could not be verified in the review window.");
    return _L("Evidence missing, malformed, uncorrelated or bridge unavailable.");
}

wxString display_outcome(const Reading& reading)
{
    const auto& v = reading.data;
    wxString text = wxString::Format(_L("Linked remote job: %s"), display(v.at("filename")));
    if (reading.status == Status::OutcomeInspection) {
        if (v.at("method") == "reported_length_ratio") {
            text += "\n" + _L("Estimate method: reported filament length / sliced length × sliced grams.");
            text += "\n" + wxString::Format(_L("Material: %s"), display(v.at("material")));
            const auto& e = v.at("evidence");
            text += "\n" + wxString::Format(_L("Reported length: %s mm; sliced length: %s mm; sliced mass: %s g"),
                display(e.at("reportedLengthMm")), display(e.at("slicedLengthMm")), display(e.at("slicedGrams")));
        } else {
            text += "\n" + _L("Estimate method: original sliced per-slot usage, not measured consumption.");
            for (const auto& slot : v.at("slots"))
                text += "\n" + wxString::Format(_L("Slot %d: %s %s — %s g"), slot.at("slot").get<int>(),
                    display(slot.at("material")), display(slot.at("physicalColor")),
                    wxString::Format("%.2f", slot.at("centigrams").get<double>() / 100.));
            text += "\n" + _L("Live layer observed; two matching full-layer terminal samples.");
        }
        text += "\n" + wxString::Format(_L("Reported duration: %d min; estimated total: %s g"),
            v.at("minutes").get<int>(), wxString::Format("%.2f", v.at("centigrams").get<double>() / 100.));
        text += "\n" + _L("Inspection required: inspect the physical result and printer before deciding the outcome.");
        text += "\n" + wxString::Format(_L("Firmware / software: %s\nReviewed SHA-256: %s"),
            display(v.at("firmware")), display(v.at("sha256")));
        if (!v.at("jobKey").is_null())
            text += "\n" + wxString::Format(_L("Printer history identity: %s"), display(v.at("jobKey")));
    } else {
        text += "\n" + outcome_reason_text(v.at("reason"));
        text += "\n" + _L("No validated usage estimate is available.");
    }
    text += "\n" + _L("No inventory applied. No spool assignment. Not authorization to mark a print complete.");
    return text;
}

wxString recovery_action_label(const Json& action)
{
    if (action == "transfer") return _L("File transfer");
    if (action == "start") return _L("Physical start");
    if (action == "pause") return _L("Pause");
    if (action == "resume") return _L("Resume");
    if (action == "cancel") return _L("Cancellation");
    return _L("Unknown action");
}

wxString display_recovery_record(const Json& record)
{
    auto text = wxString::Format(_L("Operation: %s\nOperation ID: %s\nJournal state: %s"),
        recovery_action_label(record.at("action")), display(record.at("operationId")), display(record.at("state")));
    text += "\n" + (record.at("exactTarget") == true ? _L("Target: matches the configured printer identity; no independent physical identity proof.") :
        _L("Target: different or partial identity match; cannot resolve for this printer."));
    if (!record.at("filename").is_null())
        text += "\n" + wxString::Format(_L("Expected transfer filename (derived from operation ID): %s"), display(record.at("filename")));
    else text += "\n" + _L("Journal filename: not available.");
    text += "\n" + _L("Journal time: not recorded.");
    return text;
}

wxString display_recovery_records(const Json& records)
{
    if (records.empty()) return _L("No unresolved journal records for this target.");
    auto text = _L("Unresolved journal records. Inspect the exact record before acknowledging it. No printer operation is authorized.");
    for (const auto& record : records)
        text += "\n\n" + display_recovery_record(record);
    return text;
}

wxString display_recovery_review(const Json& v)
{
    const auto& observation = v.at("observation");
    auto text = display_recovery_record(v.at("record"));
    text += "\n\n" + wxString::Format(_L("Fresh read-only printer observation\nReported state: %s\nReported filename: %s\nObserved at (UTC): %s"),
        display(observation.at("state")), observation.at("filename").is_null() ? _L("Not available") :
        display(observation.at("filename")), display(observation.at("observedAt")));
    text += "\n" + _L("The live observation is not proof of the journal operation's outcome.");
    return text;
}

wxString recovery_prompt(const Json& v)
{
    auto text = display_recovery_review(v) + "\n\n";
    const auto& action = v.at("record").at("action");
    if (action == "transfer")
        text += _L("Physically check the printer's file list and the expected remote filename. A matching name does not prove the bytes or transfer outcome. Do not retry automatically.");
    else if (action == "start")
        text += _L("Physically inspect the printer and the actual job and history where available. The print may already have started; do not issue another start based on a missing or uncertain reply.");
    else if (action == "pause")
        text += _L("Physically inspect the printer and the actual job and history where available. Pause may already have taken effect; do not repeat it based on an uncertain reply.");
    else if (action == "resume")
        text += _L("Physically inspect the printer and the actual job and history where available. Motion and heating may already have resumed; do not issue another resume based on an uncertain reply.");
    else
        text += _L("Physically inspect the printer and the actual job and history where available. Cancellation may already have taken effect. Idle alone does not prove cancellation; do not issue another cancellation based on an uncertain reply.");
    text += "\n\n" + _L("If you cannot identify the actual attempt or verify its physical outcome, choose No and leave the journal record blocked.");
    text += "\n\n" + _L("I am physically at the selected printer, I inspected this exact unresolved record and the printer's state, and I understand the operation's outcome is not established. Record my inspection of this one journal record only? This does not send a printer command, retry, mark success, adopt a job or change inventory. A fresh normal review is required for any later operation.");
    return text;
}

// Shared bounded JPEG rendering for the read-only and combined camera lanes.
void render_camera_frame(const WrexMedia::Frame& frame, wxStaticBitmap* bitmap,
                         wxStaticText* status, const wxString& disabled_label)
{
    using WrexMedia::State;
        wxString label;
        wxImage image(320,180,true);
        switch (frame.state) {
        case State::Connecting: label=_L("Camera connecting"); break;
        case State::Preview: {
            // Validate SOF before the GUI decoder; use only the JPEG handler.
            wxMemoryInputStream stream(frame.jpeg.data(),frame.jpeg.size());
            wxImage decoded;
            wxLogNull quiet;
            if (frame.size && decoded.LoadFile(stream,wxBITMAP_TYPE_JPEG) &&
                decoded.IsOk() && decoded.GetWidth()==frame.size->width &&
                decoded.GetHeight()==frame.size->height) {
                const double ratio=(std::min)(320.0/decoded.GetWidth(),180.0/decoded.GetHeight());
                const int w=(std::max)(1,int(decoded.GetWidth()*ratio));
                const int h=(std::max)(1,int(decoded.GetHeight()*ratio));
                image=decoded.Scale(w,h,wxIMAGE_QUALITY_NORMAL);
                image.Resize(wxSize(320,180),wxPoint((320-w)/2,(180-h)/2),0,0,0);
                label=_L("Local camera preview");
            } else label=_L("Camera frame invalid — telemetry independent");
            break;
        }
        case State::Stale: label=_L("Camera frame stale"); break;
        case State::Stopping: label=_L("Camera stopping"); break;
        case State::Stopped: label=_L("Camera stopped"); break;
        case State::Disabled: label=disabled_label; break;
        case State::Unavailable: label=_L("Camera unavailable — telemetry independent"); break;
        }
    bitmap->SetBitmap(wxBitmap(image));
    status->SetLabel(label);
}

// Lifetime is nested inside Child. Stop and join before touching its media
// handles or allowing Child to terminate/release its physical owner.
class MediaReader {
public:
    MediaReader(Child& child, CameraPresentation& view, std::atomic<bool>& stop,
                const WrexMedia::Id& session, const WrexMedia::Id& instance)
        : m_child(child), m_stop(stop), m_view(view)
    {
        m_view.publish({WrexMedia::State::Connecting,{},std::nullopt});
        m_thread=std::thread([this,session,instance] {
            using namespace WrexMedia;
            Receiver receiver(session,instance);
            State last=State::Connecting;
            try {
                while (!m_stop) {
                    const auto requested=Clock::now();
                    auto packet=m_child.pull_media(session,instance,m_stop,requested+pull_deadline);
                    const bool accepted=receiver.accept(packet.first,std::move(packet.second),requested,Clock::now());
                    const auto& frame=receiver.snapshot(Clock::now());
                    // Repeated non-preview states need not repaint. A duplicate
                    // JPEG does NOT count as a new observation.
                    if (frame.state!=last || (accepted && frame.state==State::Preview)) {
                        m_view.publish(frame);
                        last=frame.state;
                    }
                    for (int i=0;i<25 && !m_stop;++i) std::this_thread::sleep_for(20ms);
                }
            } catch (...) {
                // Camera fault does not change the command session or telemetry.
            }
            m_view.publish({m_stop ? State::Disabled : State::Unavailable,{},std::nullopt});
            // EOF is sticky on the child media lane; capture terminates separately.
            m_child.close_media();
        });
    }
    ~MediaReader() {
        m_stop=true;
        if (m_thread.joinable()) m_thread.join();
    }
private:
    Child& m_child;
    std::atomic<bool>& m_stop;
    CameraPresentation& m_view;
    std::thread m_thread;
};

// A separate, optional saved LAN observation panel. No control/recovery
// opcodes, profile auto-selection, network on catalog refresh or UI-thread I/O.
class SavedConnectionsDialog : public wxDialog {
public:
    SavedConnectionsDialog(wxWindow* parent, std::filesystem::path root) :
        wxDialog(parent, wxID_ANY, _L("Saved LAN connections"), wxDefaultPosition,
                 wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
        m_root(std::move(root)), m_timer(this)
    {
        auto* outer = new wxBoxSizer(wxVERTICAL);
        auto* note = new wxStaticText(this, wxID_ANY,
            _L("Local encrypted connections — observation only. Save or forget does not contact the printer. No automatic reconnect or printer commands."));
        note->Wrap(520);
        outer->Add(note, 0, wxEXPAND | wxALL, 10);
        auto* fields = new wxFlexGridSizer(2, 8, 8);
        fields->AddGrowableCol(1, 1);
        auto add = [&](const wxString& label, wxWindow* ctrl) {
            fields->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
            fields->Add(ctrl, 1, wxEXPAND);
        };
        m_choice = new wxChoice(this, wxID_ANY);
        add(_L("Saved printer"), m_choice);
        m_provider = new wxChoice(this, wxID_ANY);
        m_provider->Append("Creality K1 Max");
        m_provider->Append("Flashforge Creator 5 Pro");
        m_provider->SetSelection(0);
        add(_L("New printer"), m_provider);
        m_address = new wxTextCtrl(this, wxID_ANY);
        m_serial = new wxTextCtrl(this, wxID_ANY);
        m_code = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
        for (auto* input : {m_address, m_serial, m_code}) input->SetMaxLength(256);
        add(_L("LAN address"), m_address);
        add(_L("Printer serial"), m_serial);
        add(_L("LAN check code"), m_code);
        outer->Add(fields, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
        auto* actions = new wxBoxSizer(wxHORIZONTAL);
        m_refresh = new wxButton(this, wxID_ANY, _L("Refresh saved"));
        m_save = new wxButton(this, wxID_ANY, _L("Save new"));
        m_forget = new wxButton(this, wxID_ANY, _L("Forget selected"));
        for (auto* b : {m_refresh, m_save, m_forget}) actions->Add(b, 0, wxRIGHT, 6);
        outer->Add(actions, 0, wxALL, 10);
        m_handoff = new wxCheckBox(this, wxID_ANY, _L("I stopped other WREX-C and vendor-app control of the selected printer."));
        outer->Add(m_handoff, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
        auto* controls = new wxBoxSizer(wxHORIZONTAL);
        m_connect = new wxButton(this, wxID_ANY, _L("Observe selected"));
        m_use = new wxButton(this, wxID_ANY, _L("Use selected in local monitor"));
        m_disconnect = new wxButton(this, wxID_ANY, _L("Disconnect"));
        controls->Add(m_connect, 0, wxRIGHT, 8);
        controls->Add(m_use, 0, wxRIGHT, 8);
        controls->Add(m_disconnect);
        outer->Add(controls, 0, wxALL, 10);
        auto* camera_actions = new wxBoxSizer(wxHORIZONTAL);
        m_camera_test = new wxButton(this, wxID_ANY, _L("Test camera bridge offline"));
        m_camera_open = new wxButton(this, wxID_ANY, _L("Observe with C5P camera"));
        m_camera_disable = new wxButton(this, wxID_ANY, _L("Stop preview"));
        camera_actions->Add(m_camera_test,0,wxRIGHT,6);
        camera_actions->Add(m_camera_open,0,wxRIGHT,6);
        camera_actions->Add(m_camera_disable);
        outer->Add(camera_actions,0,wxLEFT | wxRIGHT | wxBOTTOM,10);
        m_camera_status=new wxStaticText(this,wxID_ANY,_L("Local camera preview is optional."));
        outer->Add(m_camera_status,0,wxEXPAND | wxLEFT | wxRIGHT,10);
        m_camera_bitmap=new wxStaticBitmap(this,wxID_ANY,wxBitmap(wxImage(320,180,true)));
        m_camera_bitmap->SetMinSize(wxSize(320,180));
        outer->Add(m_camera_bitmap,0,wxALIGN_CENTER | wxALL,6);
        m_camera_bitmap->Hide();
        m_status = new wxStaticText(this, wxID_ANY, _L("Refresh to view saved printers."));
        outer->Add(m_status, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
        m_output = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition,
            wxSize(540, 190), wxTE_MULTILINE | wxTE_READONLY);
        outer->Add(m_output, 1, wxEXPAND | wxALL, 10);
        m_close = new wxButton(this, wxID_CANCEL, _L("Close"));
        outer->Add(m_close, 0, wxALIGN_RIGHT | wxALL, 10);
        SetSizerAndFit(outer);
        CentreOnParent();
        m_refresh->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { launch("list", Json::object()); });
        m_save->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (m_busy || !m_exited || m_address->GetValue().empty()) return;
            if (wxMessageBox(_L("Save these entered LAN details in Windows encrypted local storage? No printer connection will be made."),
                _L("Save connection"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
            const bool flash = m_provider->GetSelection() == 1;
            Json a{{"provider", flash ? "flashforge" : "moonraker"},
                {"address", m_address->GetValue().ToStdString(wxConvUTF8)},
                {"serial", flash ? m_serial->GetValue().ToStdString(wxConvUTF8) : ""},
                {"checkCode", flash ? m_code->GetValue().ToStdString(wxConvUTF8) : ""}, {"confirmed",true}};
            m_code->Clear();
            m_serial->Clear();
            launch("save", std::move(a));
        });
        m_forget->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            auto row = selected();
            if (m_busy || !m_exited || row.is_null()) return;
            const auto prompt = display(row.at("model")) + " — " + display(row.at("address")) + "\n" +
                _L("Forget only this saved LAN record? This does not revoke a WREX pairing, change the printer or reset its journal.");
            if (wxMessageBox(prompt, _L("Forget saved connection"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
            auto args = target_args(row); args["confirmed"] = true;
            launch("forget", std::move(args));
        });
        m_connect->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            auto row = selected();
            if (m_busy || !m_exited || row.is_null() || !m_handoff->GetValue()) return;
            auto args = target_args(row); args["operatorHandoffConfirmed"] = true;
            launch("open", std::move(args));
        });
        m_camera_test->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) {
            launch("camera_test",Json::object());
        });
        m_camera_open->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) {
            const auto row=selected();
            if (m_busy || !m_exited || row.is_null() || row.at("provider")!="flashforge" ||
                !m_handoff->GetValue()) return;
            if (wxMessageBox(_L("Open a local read-only C5P camera and telemetry session? No print command, recording or cloud upload is enabled."),
                _L("Open camera preview"),wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION,this)!=wxYES) return;
            auto args=target_args(row); args["operatorHandoffConfirmed"]=true;
            launch("camera",std::move(args));
        });
        m_camera_disable->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) {
            m_camera_stop=true; // media join/EOF never blocks this UI event
            m_camera_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
            update();
        });
        m_use->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto row = selected();
            if (m_busy || !m_exited || g_exit_uncertain || row.is_null()) return;
            m_picked = row; // validated catalog row; no connection request here
            EndModal(wxID_OK);
        });
        m_disconnect->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (m_camera_mode && m_busy) request_camera_disconnect();
            else if (!m_mutating) stop();
        });
        m_choice->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        m_provider->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { m_serial->Clear(); m_code->Clear(); update(); });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
            if (m_camera_mode && m_busy && e.CanVeto()) {
                request_camera_disconnect();
                e.Veto();
            } else if (m_mutating && m_busy && e.CanVeto()) e.Veto();
            else e.Skip();
        });
        Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) {
            if (m_camera_mode && m_busy) request_camera_disconnect();
            else if (!m_mutating || !m_busy) e.Skip();
        }, wxID_CANCEL);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update(); });
        m_timer.Start(200);
        update();
    }
    ~SavedConnectionsDialog() override { m_timer.Stop(); stop(); }
    bool finish_session() { stop(); return m_exited; }
    Json picked() const { return m_picked; }

private:
    enum class Phase { Idle, Working, Catalog, Observing, Offline, Failed, Disconnected, CameraTestPassed };
    Json selected() const {
        const auto i = m_choice->GetSelection();
        if (i == wxNOT_FOUND || static_cast<std::size_t>(i) >= m_rows.size() ||
            m_rows.at(i).at("state") != "saved") return nullptr;
        return m_rows.at(i);
    }
    static Json target_args(const Json& row) {
        return Json{{"profileId",row.at("profileId")},{"provider",row.at("provider")},{"address",row.at("address")}};
    }
    void set(Phase phase, Json result = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_phase = phase;
        m_result = std::move(result);
    }
    void stop() {
        // A local record mutation is not interrupted by a normal close.
        if (!m_mutating) m_stop = true;
        m_camera_stop=true;
        if (m_thread.joinable()) m_thread.join();
        m_mutating = false;
        m_handoff->SetValue(false);
        update();
    }
    void request_camera_disconnect() {
        m_stop=true;
        m_camera_stop=true;
        m_camera_view.publish({WrexMedia::State::Disabled,{},std::nullopt});
        m_handoff->SetValue(false);
        update();
    }
    void launch(std::string action, Json args) {
        if (m_busy || !m_exited || g_exit_uncertain) return;
        if (m_thread.joinable()) m_thread.join();
        m_stop = false;
        m_mutating = action == "save" || action == "forget";
        m_camera_mode=action=="camera";
        m_camera_stop=!m_camera_mode;
        m_camera_view.publish({m_camera_mode ? WrexMedia::State::Connecting : WrexMedia::State::Disabled,{},std::nullopt});
        if (m_camera_bitmap->IsShown()!=m_camera_mode) {
            m_camera_bitmap->Show(m_camera_mode);
            GetSizer()->SetSizeHints(this);
            if (m_camera_mode) Fit();
            Layout();
        }
        m_busy = true;
        m_handoff->SetValue(false);
        m_output->Clear();
        if (action != "open" && action!="camera" && action!="camera_test") { m_rows = Json::array(); m_choice->Clear(); }
        set(Phase::Working);
        try {
            m_thread = std::thread([this, action = std::move(action), args = std::move(args)]() mutable {
                try {
                    const bool camera=action=="camera" || action=="camera_test";
                    Child child(m_root, m_stop, false, false, false, false, false, !camera, &m_exited, false, camera);
                    if (camera) {
                        WrexMedia::validate_hello(child.request("hello",Json::object()));
                        if (action=="camera_test") {
                            child.close_media();
                            require(child.request("shutdown",Json::object(),true)==Json{{"stopped",true}});
                            set(Phase::CameraTestPassed);
                        } else {
                            const auto session=opened(child.request("open",args),"flashforge");
                            require(session!=args.at("profileId"));
                            args.clear();
                            std::unique_ptr<MediaReader> reader;
                            // An explicitly rejected enable may leave valid
                            // telemetry. Transport/protocol uncertainty does not.
                            try {
                                if (m_camera_stop) child.close_media();
                                else {
                                const auto instance=WrexMedia::enabled_instance(
                                    child.request("camera_enable",Json{{"sessionId",session},{"confirmed",true}}),session);
                                reader=std::make_unique<MediaReader>(child,m_camera_view,m_camera_stop,
                                    WrexMedia::id_from_hex(session),instance);
                                }
                            } catch (const ControlRejected&) {
                                child.close_media();
                                m_camera_view.publish({WrexMedia::State::Unavailable,{},std::nullopt});
                            }
                            std::uint32_t sequence=0;
                            while (!m_stop) {
                                auto v=snapshot(child.request("poll",Json{{"sessionId",session}}),"flashforge",session,++sequence);
                                if (v.is_null()) set(Phase::Offline);
                                else set(Phase::Observing,std::move(v));
                                for (int i=0;i<150 && !m_stop;++i) std::this_thread::sleep_for(20ms);
                            }
                            reader.reset(); // actual media join, then close transaction
                            child.close_media();
                            require(child.request("close",Json{{"sessionId",session}},true)==Json{{"closed",true}});
                            require(child.request("shutdown",Json::object(),true)==Json{{"stopped",true}});
                            set(Phase::Disconnected);
                        }
                    } else {
                    profile_hello(child.request("hello", Json::object()));
                    if (action != "open") {
                        const auto response = child.request(action.c_str(), args);
                        const auto rows = profile_records(response, action);
                        if (action == "forget")
                            require(response.at("forgottenProfileId") == args.at("profileId"));
                        args.clear();
                        require(child.request("shutdown", Json::object(), true) == Json{{"stopped", true}});
                        set(Phase::Catalog, rows);
                    } else {
                        const auto provider = args.at("provider").get<std::string>();
                        const auto expected_id = args.at("profileId").get<std::string>();
                        const auto session = opened(child.request("open",args),provider);
                        require(session == expected_id);
                        args.clear();
                        std::uint32_t sequence = 0;
                        while (!m_stop) {
                            set(Phase::Working);
                            auto v = snapshot(child.request("poll", Json{{"sessionId",session}}),provider,session,++sequence);
                            if (v.is_null()) { set(Phase::Offline); break; }
                            set(Phase::Observing,std::move(v));
                            for (int i=0; i<150 && !m_stop; ++i) std::this_thread::sleep_for(20ms);
                        }
                        if (!m_stop) {
                            require(child.request("close", Json{{"sessionId",session}}, true) == Json{{"closed",true}});
                            require(child.request("shutdown",Json::object(),true) == Json{{"stopped",true}});
                        } else set(Phase::Disconnected);
                    }
                    }
                } catch (...) {
                    if (action=="camera")
                        m_camera_view.publish({WrexMedia::State::Unavailable,{},std::nullopt});
                    set(m_stop ? Phase::Disconnected : Phase::Failed);
                }
                m_busy = false;
            });
        } catch (...) { m_busy = false; set(Phase::Failed); }
        update();
    }
    void update() {
        const bool busy = m_busy;
        const bool ready = !busy && m_exited && !g_exit_uncertain;
        if (!busy) m_mutating = false;
        Phase phase; Json result;
        { std::lock_guard<std::mutex> lock(m_mutex); phase = m_phase; result = m_result; }
        if (ready && phase == Phase::Catalog && result != m_rows) {
            m_rows = result;
            m_choice->Clear();
            for (const auto& row : m_rows)
                m_choice->Append(row.at("state") == "saved" ?
                    display(row.at("model")) + " — " + display(row.at("address")) :
                    _L("Unavailable — ") + display(row.at("profileId")));
            m_choice->SetSelection(wxNOT_FOUND);
            m_handoff->SetValue(false);
        }
        if (ready && phase == Phase::Failed && !m_rows.empty()) {
            m_rows = Json::array();
            m_choice->Clear();
            m_handoff->SetValue(false);
        }
        const bool flash = m_provider->GetSelection() == 1;
        const bool chosen = !selected().is_null();
        m_choice->Enable(ready);
        m_provider->Enable(ready);
        m_address->Enable(ready);
        m_serial->Enable(ready && flash);
        m_code->Enable(ready && flash);
        m_refresh->Enable(ready);
        m_save->Enable(ready && !m_address->GetValue().empty() &&
            (!flash || (!m_serial->GetValue().empty() && !m_code->GetValue().empty())));
        m_forget->Enable(ready && chosen);
        m_connect->Enable(ready && chosen && m_handoff->GetValue());
        m_camera_test->Enable(ready);
        m_camera_open->Enable(ready && chosen && selected().at("provider")=="flashforge" && m_handoff->GetValue());
        m_camera_disable->Enable(busy && m_camera_mode && !m_camera_stop);
        if (m_camera_mode && m_camera_bitmap->IsShown()) update_camera();
        else m_camera_status->SetLabel(_L("Local camera preview is optional."));
        m_use->Enable(ready && chosen);
        m_handoff->Enable(ready && chosen);
        m_disconnect->Enable(busy && !m_mutating && !(m_camera_mode && m_stop));
        m_close->Enable(!busy || (!m_mutating && !m_camera_mode));
        wxString status, output;
        if (!busy && !m_exited) status = _L("Child exit unverified — close and inspect before restarting WREX-S.");
        else switch (phase) {
        case Phase::Idle: status = _L("Refresh to view saved printers."); break;
        case Phase::Working: status = _L("Working — no printer command authorized."); break;
        case Phase::Catalog: status = _L("Local catalog refreshed — select a printer explicitly."); break;
        case Phase::Observing: status = _L("Connected — observation only"); output = display_snapshot(result); break;
        case Phase::Offline: status = m_camera_mode ? _L("Telemetry unavailable — read-only polling continues.") : _L("Printer unreachable — reconnect manually."); break;
        case Phase::Failed: status = _L("Request failed or uncertain — refresh saved records before trying again."); break;
        case Phase::Disconnected: status = _L("Disconnected — no automatic reconnect."); break;
        case Phase::CameraTestPassed: status = _L("Camera bridge offline handshake passed — no printer contact."); break;
        }
        if (m_camera_mode && busy && m_stop)
            status=_L("Disconnecting — waiting for the owned camera session to exit.");
        m_status->SetLabel(status);
        if (m_output->GetValue() != output) m_output->ChangeValue(output);
    }

    void update_camera() {
        auto frame=m_camera_view.read(m_cam_revision);
        if (!frame) return;
        if (m_camera_stop) frame=WrexMedia::Frame{WrexMedia::State::Disabled,{},std::nullopt};
        render_camera_frame(*frame,m_camera_bitmap,m_camera_status,_L("Preview hidden — reconnect to enable again"));
    }
    std::filesystem::path m_root;
    wxTimer m_timer;
    std::thread m_thread;
    std::atomic<bool> m_busy{false}, m_stop{false}, m_exited{true};
    bool m_mutating = false; // UI thread only
    bool m_camera_mode=false; // UI thread only
    std::atomic<bool> m_camera_stop{true};
    CameraPresentation m_camera_view;
    std::uint64_t m_cam_revision=0;
    wxStaticBitmap* m_camera_bitmap{};
    wxStaticText* m_camera_status{};
    wxButton *m_camera_open{}, *m_camera_disable{}, *m_camera_test{};
    std::mutex m_mutex;
    Phase m_phase = Phase::Idle;
    Json m_result, m_rows = Json::array(), m_picked = nullptr;
    wxChoice *m_choice{}, *m_provider{};
    wxTextCtrl *m_address{}, *m_serial{}, *m_code{}, *m_output{};
    wxCheckBox* m_handoff{};
    wxStaticText* m_status{};
    wxButton *m_refresh{}, *m_save{}, *m_forget{}, *m_connect{}, *m_use{}, *m_disconnect{}, *m_close{};
};

class MonitorDialog : public wxDialog {
public:
    explicit MonitorDialog(wxWindow* parent) :
        wxDialog(parent, wxID_ANY, _L("WREX-C local monitor"), wxDefaultPosition, wxDefaultSize,
                 wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), m_timer(this)
    {
        auto* outer = new wxBoxSizer(wxVERTICAL);
        auto* description = new wxStaticText(this, wxID_ANY,
            _L("Select a trusted WREX-C installation. Read-only by default; optional transfer, supervised start, linked active-job controls, completion evidence and separate operation recovery. No website or automatic inventory changes."));
        description->Wrap(560);
        outer->Add(description, 0, wxALL | wxEXPAND, 10);
        auto* fields = new wxFlexGridSizer(2, 8, 8);
        fields->AddGrowableCol(1, 1);
        auto add = [&](const wxString& label, wxWindow* widget) {
            fields->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
            fields->Add(widget, 1, wxEXPAND);
        };
        m_root = new wxDirPickerCtrl(this, wxID_ANY, wxEmptyString, _L("Choose trusted WREX-C folder"));
        add(_L("WREX-C folder"), m_root);
        m_saved = new wxButton(this, wxID_ANY, _L("Manage saved LAN connections"));
        add(_L("Saved printers"), m_saved);
        m_source = new wxStaticText(this, wxID_ANY, _L("Manual LAN entry"));
        add(_L("Connection source"), m_source);
        m_manual = new wxButton(this, wxID_ANY, _L("Use manual LAN entry"));
        add(wxEmptyString, m_manual);
        m_provider = new wxChoice(this, wxID_ANY);
        m_provider->Append("Creality K1 Max");
        m_provider->Append("Flashforge Creator 5 Pro");
        m_provider->SetSelection(0);
        add(_L("Printer"), m_provider);
        m_address = new wxTextCtrl(this, wxID_ANY);
        add(_L("LAN address"), m_address);
        m_serial = new wxTextCtrl(this, wxID_ANY);
        add(_L("Printer serial"), m_serial);
        m_code = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
        add(_L("LAN check code"), m_code);
        m_address->SetMaxLength(256);
        m_serial->SetMaxLength(256);
        m_code->SetMaxLength(256);
        m_transfer = new wxCheckBox(this, wxID_ANY, _L("Enable transfer review (Windows validation required)"));
        add(_L("Mode"), m_transfer);
        m_pilot = new wxCheckBox(this, wxID_ANY, _L("Enable supervised physical start (pilot; accepted E4.2 required)"));
        add(_L("Start pilot"), m_pilot);
        m_active_pilot = new wxCheckBox(this, wxID_ANY, _L("Enable linked pause / resume / cancel (pilot; accepted E4.3a required)"));
        add(_L("Active controls"), m_active_pilot);
        m_outcome_pilot = new wxCheckBox(this, wxID_ANY, _L("Enable completion evidence (pilot; accepted E4.3b required)"));
        add(_L("Outcome review"), m_outcome_pilot);
        m_combined=new wxCheckBox(this,wxID_ANY,_L("Enable combined C5P camera and controls (pilot)"));
        add(_L("Camera control"),m_combined);
        m_recovery = new wxCheckBox(this, wxID_ANY, _L("Recovery only (Windows validation required)"));
        add(_L("Journal recovery"), m_recovery);
        m_file = new wxFilePickerCtrl(this, wxID_ANY, wxEmptyString, _L("Select an exported sliced file"),
            _L("Exported slices (*.gcode;*.3mf)|*.gcode;*.3mf"), wxDefaultPosition, wxDefaultSize,
            wxFLP_OPEN | wxFLP_FILE_MUST_EXIST | wxFLP_USE_TEXTCTRL);
        add(_L("Exported slice"), m_file);
        m_bed = new wxChoice(this, wxID_ANY);
        m_flow = new wxChoice(this, wxID_ANY);
        for (auto* option : {m_bed, m_flow}) {
            option->Append(_L("Choose after transfer"));
            option->Append(_L("Yes"));
            option->Append(_L("No"));
            option->SetSelection(0);
        }
        add(_L("C5P bed leveling"), m_bed);
        add(_L("C5P flow calibration"), m_flow);
        outer->Add(fields, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
        m_handoff = new wxCheckBox(this, wxID_ANY, _L("I stopped other WREX-C and vendor-app control of this printer."));
        outer->Add(m_handoff, 0, wxALL, 10);
        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        m_test = new wxButton(this, wxID_ANY, _L("Test bridge offline"));
        m_start = new wxButton(this, wxID_ANY, _L("Review slice and printer"));
        m_stop = new wxButton(this, wxID_ANY, _L("Disconnect"));
        buttons->Add(m_test, 0, wxRIGHT, 8);
        buttons->Add(m_start, 0, wxRIGHT, 8);
        buttons->Add(m_stop, 0, wxRIGHT, 8);
        m_send = new wxButton(this, wxID_ANY, _L("Transfer reviewed file"));
        buttons->Add(m_send);
        outer->Add(buttons, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
        auto* start_buttons = new wxBoxSizer(wxHORIZONTAL);
        m_review_start = new wxButton(this, wxID_ANY, _L("Review physical start"));
        m_execute_start = new wxButton(this, wxID_ANY, _L("Start reviewed print"));
        start_buttons->Add(m_review_start, 0, wxRIGHT, 8);
        start_buttons->Add(m_execute_start);
        outer->Add(start_buttons, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
        auto* active_buttons = new wxBoxSizer(wxHORIZONTAL);
        m_review_pause = new wxButton(this, wxID_ANY, _L("Review pause"));
        m_review_resume = new wxButton(this, wxID_ANY, _L("Review resume"));
        m_review_cancel = new wxButton(this, wxID_ANY, _L("Review cancellation"));
        m_execute_active = new wxButton(this, wxID_ANY, _L("Execute reviewed action"));
        active_buttons->Add(m_review_pause, 0, wxRIGHT, 8);
        active_buttons->Add(m_review_resume, 0, wxRIGHT, 8);
        active_buttons->Add(m_review_cancel, 0, wxRIGHT, 8);
        active_buttons->Add(m_execute_active);
        outer->Add(active_buttons, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
        auto* recovery_buttons = new wxBoxSizer(wxHORIZONTAL);
        m_recovery_choice = new wxChoice(this, wxID_ANY);
        m_recovery_choice->SetMinSize(wxSize(235, -1));
        m_recovery_review = new wxButton(this, wxID_ANY, _L("Review selected record"));
        m_recovery_confirm = new wxButton(this, wxID_ANY, _L("Record inspection"));
        recovery_buttons->Add(m_recovery_choice, 1, wxRIGHT, 8);
        recovery_buttons->Add(m_recovery_review, 0, wxRIGHT, 8);
        recovery_buttons->Add(m_recovery_confirm);
        outer->Add(recovery_buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
        auto* camera_actions=new wxBoxSizer(wxHORIZONTAL);
        m_combined_test=new wxButton(this,wxID_ANY,_L("Test combined bridge offline"));
        m_camera_enable=new wxButton(this,wxID_ANY,_L("Enable preview"));
        m_camera_disable=new wxButton(this,wxID_ANY,_L("Stop preview"));
        camera_actions->Add(m_combined_test,0,wxRIGHT,6);
        camera_actions->Add(m_camera_enable,0,wxRIGHT,6);
        camera_actions->Add(m_camera_disable);
        outer->Add(camera_actions,0,wxLEFT | wxRIGHT | wxBOTTOM,10);
        m_camera_status=new wxStaticText(this,wxID_ANY,_L("Combined camera preview is optional."));
        outer->Add(m_camera_status,0,wxEXPAND | wxLEFT | wxRIGHT,10);
        auto* evidence=new wxBoxSizer(wxHORIZONTAL);
        m_status = new wxStaticText(this, wxID_ANY, _L("Disconnected"));
        outer->Add(m_status, 0, wxALL, 10);
        m_output = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(560, 240),
                                  wxTE_MULTILINE | wxTE_READONLY);
        evidence->Add(m_output, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
        m_camera_bitmap=new wxStaticBitmap(this,wxID_ANY,wxBitmap(wxImage(320,180,true)));
        m_camera_bitmap->SetMinSize(wxSize(320,180));
        evidence->Add(m_camera_bitmap,0,wxALIGN_TOP | wxRIGHT | wxBOTTOM,10);
        m_camera_bitmap->Hide();
        outer->Add(evidence,1,wxEXPAND);
        m_close = new wxButton(this, wxID_CANCEL, _L("Close"));
        outer->Add(m_close, 0, wxALIGN_RIGHT | wxALL, 10);
        SetSizerAndFit(outer);
        CentreOnParent();
        m_saved->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (g_exit_uncertain || !m_saved_shutdown_verified || !m_worker.join_idle() || m_root->GetPath().empty()) return;
            const auto root = std::filesystem::path(m_root->GetPath().ToStdWstring());
            std::error_code ec;
            if (!std::filesystem::is_regular_file(root / L"native_profile_bridge.py", ec)) {
                wxMessageBox(_L("The selected companion does not include the saved connection pilot."),
                    _L("Saved LAN connections"), wxOK | wxICON_INFORMATION, this);
                return;
            }
            m_handoff->SetValue(false);
            // Catalog changes (including Forget) invalidate any prior UI
            // selection. Re-select explicitly after closing the manager.
            clear_saved_selection();
            SavedConnectionsDialog dialog(this, root);
            const auto result = dialog.ShowModal();
            m_saved_shutdown_verified = dialog.finish_session();
            if (result == wxID_OK && m_saved_shutdown_verified && !g_exit_uncertain && !dialog.picked().is_null()) {
                m_selected_saved = dialog.picked();
                m_selected_root = root;
                m_provider->SetSelection(m_selected_saved.at("provider") == "flashforge" ? 1 : 0);
                m_address->ChangeValue(display(m_selected_saved.at("address")));
                m_serial->ChangeValue(wxEmptyString);
                m_code->ChangeValue(wxEmptyString);
                m_handoff->SetValue(false);
            }
            update();
        });
        m_manual->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            if (!m_worker.running()) { clear_saved_selection(); update(); }
        });
        m_test->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(true); });
        m_combined_test->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) { start(true,true); });
        m_combined->Bind(wxEVT_CHECKBOX,[this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        m_camera_enable->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) {
            if (m_worker.camera_state()!=CameraUiState::Disabled || !m_worker.running() ||
                m_worker.writing() || m_worker.camera_requested()) return;
            if (wxMessageBox(_L("Display local preview for this owned C5P session? A camera frame does not establish printer state, motion safety or job outcome."),
                _L("Enable local preview"),wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION,this)==wxYES)
                m_worker.request_camera(true);
            update();
        });
        m_camera_disable->Bind(wxEVT_BUTTON,[this](wxCommandEvent&) {
            m_worker.request_camera(false); update();
        });
        m_start->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(false); });
        m_stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_worker.writing()) return; m_worker.stop(); m_handoff->SetValue(false); update(); });
        m_recovery->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            if (m_recovery->GetValue()) {
                m_transfer->SetValue(false);
                m_pilot->SetValue(false);
                m_active_pilot->SetValue(false);
                m_outcome_pilot->SetValue(false);
            }
            m_handoff->SetValue(false);
            update();
        });
        m_transfer->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            if (!m_transfer->GetValue()) {
                m_pilot->SetValue(false);
                m_active_pilot->SetValue(false);
                m_outcome_pilot->SetValue(false);
            }
            m_handoff->SetValue(false); update();
        });
        m_pilot->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            if (!m_pilot->GetValue()) {
                m_active_pilot->SetValue(false);
                m_outcome_pilot->SetValue(false);
            }
            m_handoff->SetValue(false); update();
        });
        m_active_pilot->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            if (!m_active_pilot->GetValue()) m_outcome_pilot->SetValue(false);
            m_handoff->SetValue(false); update();
        });
        m_outcome_pilot->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        for (auto* option : {m_bed, m_flow})
            option->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { update(); });
        m_send->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            if (reading.status != Status::Reviewed || !m_worker.running() || m_worker.writing()) return;
            auto prompt = _L("I reviewed the exact exported slice in Preview, the target printer, the warnings and the original physical slots. Transfer only; do not start printing?");
            if (reading.data.at("requiresPhysicalColorConfirmation") == true)
                prompt += "\n" + _L("I also verified that each differing RGB value represents the intended loaded physical color.");
            if (wxMessageBox(prompt, _L("Confirm transfer"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES &&
                m_worker.running() && m_worker.reading().status == Status::Reviewed) {
                m_worker.confirm();
                update();
            }
        });
        m_review_start->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            if (reading.status != Status::StartReady || !m_worker.running() || m_worker.writing() ||
                m_worker.start_requested() || !m_pilot->GetValue()) return;
            const bool flash = m_provider->GetSelection() == 1;
            if (flash && (m_bed->GetSelection() <= 0 || m_flow->GetSelection() <= 0)) return;
            const Json options = flash ? Json{{"bedLeveling", m_bed->GetSelection() == 1},
                {"flowCalibration", m_flow->GetSelection() == 1}} : Json(nullptr);
            auto prompt = _L("I am physically at the correct printer, the bed and motion area are clear, and I inspected the exact transferred file, nozzle, plate and loaded materials/slots. No other app or operator will start a job. I will supervise the print.\n\nPrepare a physical-start review only?");
            if (flash)
                prompt += "\n" + wxString::Format(_L("Bed leveling: %s\nFlow calibration: %s"),
                    options.at("bedLeveling") == true ? _L("Yes") : _L("No"),
                    options.at("flowCalibration") == true ? _L("Yes") : _L("No"));
            if (wxMessageBox(prompt, _L("Confirm physical inspection"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES &&
                m_worker.running() && m_worker.reading().status == Status::StartReady && !m_worker.start_requested()) {
                m_worker.request_start_review(options);
                update();
            }
        });
        m_execute_start->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            if (reading.status != Status::StartReviewed || !m_worker.running() || m_worker.writing() ||
                !m_pilot->GetValue()) return;
            const auto prompt = display_start_review(reading.data) + "\n\n" +
                _L("This will command physical printer motion and heating. I confirm the bed is still clear, the printer is ready, and I am present to supervise. Start this exact reviewed print now?");
            if (wxMessageBox(prompt, _L("Confirm physical print start"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES &&
                m_worker.running() && !m_worker.writing()) {
                const auto current = m_worker.reading();
                if (current.status == Status::StartReviewed && current.data == reading.data) {
                    m_worker.confirm();
                    update();
                }
            }
        });
        m_review_pause->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { review_active("pause"); });
        m_review_resume->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { review_active("resume"); });
        m_review_cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { review_active("cancel"); });
        m_execute_active->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            if (reading.status != Status::ActiveReviewed || !m_worker.running() || m_worker.writing() ||
                !m_worker.active_fresh() || !m_active_pilot->GetValue()) return;
            const auto action = reading.data.at("action").get<std::string>();
            auto prompt = display_active_review(reading.data) + "\n\n";
            if (action == "cancel")
                prompt += _L("This will cancel the exact active physical print. Cancellation is not a completed print or an inventory event. I verified the job at the printer and intend to stop it. Cancel this reviewed print now?");
            else if (action == "pause")
                prompt += _L("I am physically present and verified the exact running job. Pause this reviewed print now?");
            else if (action == "resume")
                prompt += _L("This can resume printer motion and heating. I am physically present, the motion area is clear, and I verified the exact paused job. Resume this reviewed print now?");
            else return;
            prompt += "\n\n" + _L("Declining ends this control pilot without sending the reviewed operation. Use the printer panel thereafter.");
            if (wxMessageBox(prompt, action == "cancel" ? _L("Confirm destructive print cancellation") : _L("Confirm reviewed operation"),
                wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES)
                m_worker.confirm_active_review(reading.data);
            else
                m_worker.decline_active_review(reading.data);
            update();
        });
        m_recovery_choice->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { update(); });
        m_recovery_review->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            const auto index = m_recovery_choice->GetSelection();
            if (!m_recovery->GetValue() || reading.status != Status::RecoveryListed || !m_worker.running() ||
                index == wxNOT_FOUND || m_recovery_records != reading.data.at("records") ||
                static_cast<std::size_t>(index) >= m_recovery_records.size()) return;
            m_worker.request_recovery_review(m_recovery_records.at(index));
            update();
        });
        m_recovery_confirm->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            const auto reading = m_worker.reading();
            if (!m_recovery->GetValue() || reading.status != Status::RecoveryReviewed ||
                !m_worker.running() || m_worker.writing() || !m_worker.recovery_fresh()) return;
            const auto prompt = wxString::Format(_L("Configured target: %s at %s"),
                m_provider->GetStringSelection(), m_address->GetValue()) + "\n\n" + recovery_prompt(reading.data);
            const bool inspected = wxMessageBox(prompt, _L("Record physical inspection"),
                wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES;
            m_worker.decide_recovery(reading.data, inspected);
            update();
        });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
            if (m_worker.writing() && e.CanVeto()) e.Veto();
            else e.Skip();
        });
        Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { if (!m_worker.writing()) e.Skip(); }, wxID_CANCEL);
        m_provider->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        for (auto* input : {m_address, m_serial, m_code})
            input->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update(); });
        m_timer.Start(200);
        update();
    }
    ~MonitorDialog() override { m_timer.Stop(); m_worker.stop(); }
private:
    void update_combined_camera() {
        const auto phase=m_worker.camera_state();
        auto frame=m_worker.camera_frame(m_cam_revision);
        // The UI must not display an in-flight frame after Stop or close.
        if (frame) {
            using WrexMedia::State;
            if (phase==CameraUiState::Inactive || phase==CameraUiState::Disabled)
                frame=WrexMedia::Frame{State::Disabled,{},std::nullopt};
            else if (phase==CameraUiState::Faulted)
                frame=WrexMedia::Frame{State::Unavailable,{},std::nullopt};
            else if (!m_worker.camera_requested() || phase==CameraUiState::Stopping)
                frame=WrexMedia::Frame{State::Stopping,{},std::nullopt};
            else if (phase==CameraUiState::Enabling)
                frame=WrexMedia::Frame{State::Connecting,{},std::nullopt};
        }
        if (frame)
            render_camera_frame(*frame,m_camera_bitmap,m_camera_status,_L("Preview disabled — can enable during this session."));
        if (phase==CameraUiState::Inactive)
            m_camera_status->SetLabel(_L("Combined camera preview is optional."));
        else if (phase==CameraUiState::Faulted)
            m_camera_status->SetLabel(_L("Preview unavailable for this session — printer controls remain independent."));
        else if (phase==CameraUiState::Disabled && m_worker.camera_requested())
            m_camera_status->SetLabel(_L("Preview requested — waiting for the command worker."));
    }
    void review_active(const std::string& action) {
        const auto reading = m_worker.reading();
        if (reading.status != Status::ActiveReady || !m_worker.running() || m_worker.writing() ||
            !m_active_pilot->GetValue() || !m_worker.active_fresh() || !active_action_allowed(reading.data, action))
            return;
        auto prompt = display_active_observation(reading.data) + "\n\n" +
            wxString::Format(_L("Requested operation: %s"), active_action_label(action)) + "\n" +
            _L("I am at the correct printer, verified this exact current job, and no other operator or app will control it. I will supervise the operation and use the printer panel if the link is lost. Prepare an operation review only?");
        if (wxMessageBox(prompt, _L("Confirm active-job inspection"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) == wxYES) {
            m_worker.request_active_review(action, reading.data);
            update();
        }
    }

    void clear_saved_selection() {
        if (m_selected_saved.is_null()) return;
        m_selected_saved = nullptr;
        m_combined->SetValue(false);
        m_selected_root.clear();
        m_address->ChangeValue(wxEmptyString);
        m_serial->ChangeValue(wxEmptyString);
        m_code->ChangeValue(wxEmptyString);
        m_handoff->SetValue(false);
    }
    void start(bool test, bool combined_test=false) {
        if (m_worker.running() || !m_worker.exit_verified() || !m_saved_shutdown_verified || g_exit_uncertain) return;
        if (m_root->GetPath().empty() || (!test && (!m_handoff->GetValue() || m_address->GetValue().empty() || (m_transfer->GetValue() && m_file->GetPath().empty())))) return;
        const bool saved = !test && !m_selected_saved.is_null();
        const bool combined=combined_test || (!test && m_combined->GetValue());
        if (combined && !test && !(saved && m_selected_saved.at("provider")=="flashforge" &&
            m_transfer->GetValue() && m_pilot->GetValue() && m_active_pilot->GetValue() &&
            m_outcome_pilot->GetValue() && !m_recovery->GetValue())) return;
        const auto root = std::filesystem::path(m_root->GetPath().ToStdWstring());
        if (saved && root != m_selected_root) { clear_saved_selection(); update(); return; }
        if (combined) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(root / L"native_camera_control_bridge.py",ec)) {
                wxMessageBox(_L("Select the matching companion for this combined pilot. No operation will be sent."),
                    _L("Combined C5P pilot"),wxOK | wxICON_INFORMATION,this);
                return;
            }
            if (!test && wxMessageBox(_L("I have validated the read-only E4.5a camera and supervised controls on this exact C5P. The combined pilot starts preview disabled and requires separate opt-in. Camera evidence never authorizes a command; I remain physically present. Continue?"),
                _L("Opt in to combined C5P pilot"),wxYES_NO | wxNO_DEFAULT | wxICON_WARNING,this)!=wxYES) return;
        }
        if (saved && (m_transfer->GetValue() || m_recovery->GetValue())) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(root / L"native_saved_control_bridge.py", ec)) {
                wxMessageBox(_L("This companion does not support saved control or recovery. Select the matching companion. No operation will be sent."), _L("Saved LAN connection"), wxOK | wxICON_INFORMATION, this);
                return;
            }
        }
        if (!test && m_recovery->GetValue() &&
            wxMessageBox(_L("Open a separate recovery-only session to review unresolved records for this printer? No slice, transfer, print start or other printer command is permitted. You must inspect the exact physical printer before recording an acknowledgement. This is not proof of success."),
                _L("Opt in to journal recovery"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
        if (!test && m_transfer->GetValue() && m_pilot->GetValue() &&
            wxMessageBox(_L("I have accepted E4.2 native transfer on this printer and understand this candidate can issue one supervised print start. The Windows companion gate must pass. Continue?"),
                _L("Opt in to supervised start pilot"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
        if (!test && m_transfer->GetValue() && m_pilot->GetValue() && m_active_pilot->GetValue() &&
            wxMessageBox(_L("I have accepted E4.3a supervised start on this exact physical printer. I will remain present and test each operation individually. The active pilot can only control its own freshly started print; use the printer panel if the link or outcome is uncertain. Continue?"),
                _L("Opt in to active-job control pilot"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
        if (!test && m_transfer->GetValue() && m_pilot->GetValue() && m_active_pilot->GetValue() && m_outcome_pilot->GetValue() &&
            wxMessageBox(_L("I have accepted E4.3b supervised active controls on this exact printer. I will supervise and inspect the result. Completion evidence is a read-only usage estimate, not physical print-completion authorization; no spool assignment or inventory change. Continue?"),
                _L("Opt in to standalone outcome review"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this) != wxYES) return;
        const bool flash = m_provider->GetSelection() == 1;
        Config cfg{std::filesystem::path(m_root->GetPath().ToStdWstring()), flash ? "flashforge" : "moonraker",
                   test ? "" : m_address->GetValue().ToStdString(wxConvUTF8),
                   !test && !saved && flash ? m_serial->GetValue().ToStdString(wxConvUTF8) : "",
                   !test && !saved && flash ? m_code->GetValue().ToStdString(wxConvUTF8) : "", test,
                   !test && m_transfer->GetValue(), std::filesystem::path(m_file->GetPath().ToStdWstring()),
                   !test && m_transfer->GetValue() && m_pilot->GetValue(),
                   !test && m_transfer->GetValue() && m_pilot->GetValue() && m_active_pilot->GetValue(),
                   !test && m_transfer->GetValue() && m_pilot->GetValue() && m_active_pilot->GetValue() && m_outcome_pilot->GetValue(),
                   !test && m_recovery->GetValue(), saved ? m_selected_saved : Json(nullptr),combined};
        if (combined_test) {
            cfg.provider="flashforge";
            cfg.transfer=cfg.start_pilot=cfg.active_pilot=cfg.outcome_pilot=true;
        }
        m_bed->SetSelection(0);
        m_flow->SetSelection(0);
        if (!test) m_code->Clear();
        m_handoff->SetValue(false);
        m_worker.start(std::move(cfg));
        update();
    }
    void update() {
        const bool busy = m_worker.running();
        const bool safe = m_worker.exit_verified() && m_saved_shutdown_verified && !g_exit_uncertain;
        if (!busy && !m_selected_saved.is_null() &&
            std::filesystem::path(m_root->GetPath().ToStdWstring()) != m_selected_root)
            clear_saved_selection();
        const bool saved = !m_selected_saved.is_null();
        m_source->SetLabel(saved ? _L("Saved LAN connection (credentials loaded in child)") : _L("Manual LAN entry"));
        m_manual->Enable(!busy && safe && saved);
        m_saved->Enable(!busy && safe && !m_root->GetPath().empty());
        const bool flash = m_provider->GetSelection() == 1;
        m_root->Enable(!busy);
        const bool recovery = m_recovery->GetValue();
        m_recovery->Enable(!busy);
        const bool transfer = !recovery && m_transfer->GetValue();
        m_transfer->Enable(!busy && !recovery);
        const bool pilot = transfer && m_pilot->GetValue();
        m_pilot->Enable(!busy && transfer);
        const bool active_pilot = pilot && m_active_pilot->GetValue();
        m_active_pilot->Enable(!busy && pilot);
        m_outcome_pilot->Enable(!busy && active_pilot);
        const bool combined_allowed=saved && flash && active_pilot && m_outcome_pilot->GetValue();
        if (!busy && !combined_allowed) m_combined->SetValue(false);
        m_combined->Enable(!busy && safe && combined_allowed);
        m_combined_test->Enable(!busy && safe && !m_root->GetPath().empty());
        const auto camera_state=m_worker.camera_state();
        m_camera_enable->Enable(busy && !m_worker.writing() && camera_state==CameraUiState::Disabled && !m_worker.camera_requested());
        m_camera_disable->Enable(busy && camera_state==CameraUiState::Preview && m_worker.camera_requested());
        const bool camera_visible=busy && camera_state!=CameraUiState::Inactive;
        if (m_camera_bitmap->IsShown()!=camera_visible) {
            m_camera_bitmap->Show(camera_visible);
            Layout();
            if (camera_visible) {
                // Enlarge only horizontally; keep all existing controls in reach.
                auto size=GetSize(); const auto minimum=GetSizer()->GetMinSize();
                if (size.GetWidth()<minimum.GetWidth()+24)
                    SetSize(wxSize(minimum.GetWidth()+24,size.GetHeight()));
            }
        }
        update_combined_camera();
        m_file->Enable(!busy && transfer);
        m_start->SetLabel(recovery ? _L("Review pending operations") : transfer ? _L("Review slice and printer") : _L("Connect"));
        m_provider->Enable(!busy && !saved);
        m_address->Enable(!busy && !saved);
        m_serial->Enable(!busy && !saved && flash);
        m_code->Enable(!busy && !saved && flash);
        m_handoff->Enable(!busy);
        m_test->Enable(!busy && safe && !transfer && !recovery && !m_root->GetPath().empty());
        m_start->Enable(!busy && safe && m_handoff->GetValue() && !m_root->GetPath().empty() &&
                        !m_address->GetValue().empty() && (!transfer || !m_file->GetPath().empty()) && (saved || !flash || (!m_serial->GetValue().empty() && !m_code->GetValue().empty())));
        m_stop->Enable(busy && !m_worker.writing());
        m_close->Enable(!m_worker.writing());
        const auto reading = m_worker.reading();
        m_send->Enable(busy && !m_worker.writing() && reading.status == Status::Reviewed);
        const bool start_ready = pilot && busy && reading.status == Status::StartReady && !m_worker.start_requested();
        m_bed->Enable(start_ready && flash);
        m_flow->Enable(start_ready && flash);
        m_review_start->Enable(start_ready && (!flash || (m_bed->GetSelection() > 0 && m_flow->GetSelection() > 0)));
        m_execute_start->Enable(pilot && busy && !m_worker.writing() && reading.status == Status::StartReviewed);
        const bool fresh = active_pilot && busy && !m_worker.writing() && m_worker.active_fresh();
        const bool active_ready = fresh && reading.status == Status::ActiveReady;
        m_review_pause->Enable(active_ready && active_action_allowed(reading.data, "pause"));
        m_review_resume->Enable(active_ready && active_action_allowed(reading.data, "resume"));
        m_review_cancel->Enable(active_ready && active_action_allowed(reading.data, "cancel"));
        const bool active_reviewed = fresh && reading.status == Status::ActiveReviewed;
        m_execute_active->Enable(active_reviewed);
        const auto records = recovery && busy && reading.status == Status::RecoveryListed ?
            reading.data.at("records") : Json::array();
        if (m_recovery_records != records) {
            m_recovery_records = records;
            m_recovery_choice->Clear();
            for (const auto& record : records)
                m_recovery_choice->Append(wxString::Format(_L("%s — %s — %s"),
                    recovery_action_label(record.at("action")), display(record.at("operationId")),
                    record.at("exactTarget") == true ? _L("Exact target") : _L("Not exact")));
            m_recovery_choice->SetSelection(wxNOT_FOUND);
        }
        m_recovery_choice->Enable(!records.empty());
        const auto selected = m_recovery_choice->GetSelection();
        m_recovery_review->Enable(!records.empty() && selected != wxNOT_FOUND &&
            static_cast<std::size_t>(selected) < records.size() && records.at(selected).at("exactTarget") == true);
        m_recovery_confirm->Enable(recovery && busy && !m_worker.writing() &&
            reading.status == Status::RecoveryReviewed && m_worker.recovery_fresh());
        wxString status;
        switch (reading.status) {
        case Status::Connecting: status = (transfer || recovery) ? _L("Checking Windows regressions and connecting…") : _L("Connecting…"); break;
        case Status::Connected: status = _L("Connected — observation only"); break;
        case Status::Offline: status = _L("Printer unreachable — reconnect manually"); break;
        case Status::Passed: status = reading.data.is_object() && reading.data.contains("combined") ?
            _L("Combined bridge offline handshake passed — no printer contacted") :
            _L("Offline bridge handshake and session checks passed — no printer contacted"); break;
        case Status::Failed: status = _L("Bridge failed or timed out — check the selected installation and reconnect manually"); break;
        case Status::Reviewing: status = _L("Staging exported file and reviewing printer…"); break;
        case Status::Reviewed: status = _L("Review ready — expires within 3 minutes"); break;
        case Status::Sending: status = _L("Transfer in progress — do not close"); break;
        case Status::Transferred: status = _L("Transfer acknowledged — inspect printer; no print started by WREX"); break;
        case Status::StartReady: status = _L("Transfer acknowledged — inspect printer within 3 minutes"); break;
        case Status::StartReviewing: status = _L("Checking transferred file and printer again — no start sent"); break;
        case Status::StartReviewed: status = _L("Start review ready — expires within 60 seconds"); break;
        case Status::Starting: status = _L("Physical print start in progress — do not close"); break;
        case Status::Started: status = _L("Start acknowledged — supervise printer, use its panel for controls"); break;
        case Status::StartUncertain: status = _L("Start outcome uncertain — inspect printer. No automatic retry."); break;
        case Status::StartNotSent: status = _L("Start not sent or expired — transfer was acknowledged earlier"); break;
        case Status::StartRejected: status = _L("Start review rejected — inspect transferred file and printer"); break;
        case Status::ActiveReady: status = fresh ? _L("Linked active job — review an available action") : _L("Refreshing active-job evidence — controls disabled"); break;
        case Status::ActiveReviewing: status = _L("Checking exact linked job — no new operation sent"); break;
        case Status::ActiveReviewed: status = fresh ? _L("Active operation review ready — expires within 60 seconds") : _L("Refreshing active-job evidence — confirmation disabled"); break;
        case Status::ActiveSending: status = _L("Physical operation in progress — do not close"); break;
        case Status::ActiveTerminal: status = _L("Linked job reached a terminal state — inspect printer; no stock deduction"); break;
        case Status::ActiveLost: status = _L("Active-job control unavailable — inspect printer and use its panel"); break;
        case Status::ActiveNotSent: status = _L("Reviewed action declined, not sent or expired — use printer panel"); break;
        case Status::ActiveUncertain: status = _L("Active operation outcome uncertain — inspect printer; no retry"); break;
        case Status::ActiveDisconnected: status = _L("Disconnected — no cancellation issued by disconnect; use printer panel"); break;
        case Status::OutcomeObserving: status = _L("Awaiting read-only terminal evidence — all printer controls disabled"); break;
        case Status::OutcomeInspection: status = _L("Completion evidence ready — physical inspection required; no stock deduction"); break;
        case Status::OutcomeManual: status = _L("Manual review required — no validated completion estimate; no stock deduction"); break;
        case Status::RecoveryListed: status = _L("Recovery only — select an exact unresolved journal record"); break;
        case Status::RecoveryPreparing: status = _L("Checking exact record and fresh read-only printer evidence"); break;
        case Status::RecoveryReviewed: status = _L("Physical inspection required — expires within 60 seconds"); break;
        case Status::RecoveryRecording: status = _L("Recording inspection of one journal record — do not close"); break;
        case Status::RecoveryResolved: status = _L("Inspection recorded — no operation outcome established"); break;
        case Status::RecoveryDeclined: status = _L("Inspection declined — journal remains blocked"); break;
        case Status::RecoveryExpired: status = _L("Inspection review expired — journal remains blocked"); break;
        case Status::RecoveryRejected: status = _L("Recovery review rejected — no inspection confirmed"); break;
        case Status::RecoveryUncertain: status = _L("Journal acknowledgement unconfirmed — inspect journal before trying again"); break;
        case Status::Uncertain: status = _L("Outcome uncertain — inspect printer. No automatic retry."); break;
        case Status::NotSent: status = _L("Review expired or transfer not sent"); break;
        case Status::Rejected: status = _L("Review rejected — no transfer authorized"); break;
        default: status = _L("Disconnected"); break;
        }
        if (!busy && !safe) status = _L("Child exit unverified — inspect printer and restart WREX-S.");
        m_status->SetLabel(status);
        wxString output;
        if (reading.status == Status::Connected) output = display_snapshot(reading.data);
        else if (reading.status == Status::Reviewed || reading.status == Status::Sending)
            output = display_review(reading.data);
        else if (reading.status == Status::StartReady) {
            output = display_review(reading.data.at("review"));
            output += "\n" + wxString::Format(_L("Transfer evidence: %s\nNo start sent. Choose physical start options (C5P), then review only."),
                display(reading.data.at("transfer").at("proof")));
        } else if (reading.status == Status::StartReviewed || reading.status == Status::Starting)
            output = display_start_review(reading.data);
        else if ((reading.status == Status::Transferred || reading.status == Status::Uncertain ||
                  reading.status == Status::StartReviewing || reading.status == Status::Started ||
                  reading.status == Status::StartNotSent || reading.status == Status::StartUncertain) &&
                 reading.data.contains("filename"))
            output = wxString::Format(_L("Remote file: %s\nEvidence: %s"), display(reading.data.at("filename")), display(reading.data.at("proof")));
        else if (reading.status == Status::Rejected || reading.status == Status::StartRejected) {
            if (reading.data.contains("filename"))
                output = wxString::Format(_L("Remote file: %s"), display(reading.data.at("filename")));
            if (reading.data.contains("error")) {
                if (!output.empty()) output += "\n";
                output += display(reading.data.at("error"));
                if (reading.data.at("error") == "windows_gate_failed")
                    output += "\n" + _L("Run the WREX-C Windows regression launcher to obtain diagnostics.");
            }
        }
        if (reading.status == Status::ActiveReady ||
            (reading.status == Status::ActiveReviewing && reading.data.contains("firmware")))
            output = display_active_observation(reading.data);
        else if (reading.status == Status::ActiveReviewed || reading.status == Status::ActiveSending)
            output = display_active_review(reading.data);
        else if (reading.status == Status::ActiveReviewing || reading.status == Status::ActiveTerminal ||
                 reading.status == Status::ActiveLost || reading.status == Status::ActiveNotSent ||
                 reading.status == Status::ActiveUncertain || reading.status == Status::ActiveDisconnected) {
            if (reading.data.contains("filename"))
                output = wxString::Format(_L("Linked remote job: %s"), display(reading.data.at("filename")));
            if (reading.data.contains("state"))
                output += "\n" + wxString::Format(_L("Reported state: %s"), display(reading.data.at("state")));
            if (reading.data.contains("proof"))
                output += "\n" + wxString::Format(_L("Evidence: %s"), display(reading.data.at("proof")));
            if (reading.data.contains("error"))
                output += "\n" + display(reading.data.at("error"));
        }
        if (reading.status == Status::Uncertain || reading.status == Status::StartUncertain || reading.status == Status::ActiveUncertain ||
            ((reading.status == Status::Rejected || reading.status == Status::StartRejected) &&
             reading.data.contains("error") && reading.data.at("error") == "review_pending"))
            output += "\n" + _L("Inspect the printer. Disconnect and reconnect using Journal recovery with a compatible companion, or use the standalone WREX-C pending-operation review for older companions. Do not retry automatically.");
        if (reading.status == Status::OutcomeObserving || reading.status == Status::OutcomeInspection ||
            reading.status == Status::OutcomeManual)
            output = display_outcome(reading);
        else if (m_outcome_pilot->GetValue() &&
            (reading.status == Status::ActiveLost || reading.status == Status::ActiveNotSent ||
             reading.status == Status::ActiveUncertain || reading.status == Status::ActiveDisconnected ||
             reading.status == Status::StartUncertain || reading.status == Status::StartNotSent))
            output += "\n" + _L("No validated completion evidence. Manual inspection required. No inventory applied.");
        if (reading.status == Status::RecoveryListed || reading.status == Status::RecoveryPreparing ||
            reading.status == Status::RecoveryDeclined || reading.status == Status::RecoveryExpired)
            output = display_recovery_records(reading.data.at("records"));
        else if (reading.status == Status::RecoveryReviewed || reading.status == Status::RecoveryRecording)
            output = display_recovery_review(reading.data);
        else if (reading.status == Status::RecoveryResolved) {
            output = wxString::Format(_L("Inspection recorded for operation ID: %s"), display(reading.data.at("operationId")));
            output += "\n" + _L("No printer command, retry, job adoption or inventory change. Recovery session ended; start a fresh normal review for later operations.");
            output += "\n\n" + display_recovery_records(reading.data.at("records"));
        } else if (reading.status == Status::RecoveryRejected || reading.status == Status::RecoveryUncertain) {
            output = _L("No printer command or inventory change was authorized. Reopen recovery to inspect the current journal; do not reset it or retry a printer operation automatically.");
            if (reading.data.contains("error") && reading.data.at("error") == "windows_gate_failed")
                output += "\n" + _L("Run the WREX-C Windows regression launcher to obtain diagnostics.");
        }
        if (m_output->GetValue() != output) m_output->ChangeValue(output);
    }
    MonitorWorker m_worker;
    bool m_saved_shutdown_verified = true;
    wxButton *m_saved{}, *m_manual{};
    wxStaticText* m_source{};
    Json m_selected_saved = nullptr;
    std::filesystem::path m_selected_root;
    wxTimer m_timer;
    wxDirPickerCtrl* m_root{};
    wxChoice *m_provider{}, *m_bed{}, *m_flow{}, *m_recovery_choice{};
    Json m_recovery_records = Json::array();
    wxTextCtrl *m_address{}, *m_serial{}, *m_code{}, *m_output{};
    wxCheckBox *m_handoff{}, *m_transfer{}, *m_pilot{}, *m_active_pilot{}, *m_outcome_pilot{}, *m_recovery{};
    wxFilePickerCtrl* m_file{};
    wxButton *m_test{}, *m_start{}, *m_stop{}, *m_send{}, *m_close{}, *m_review_start{}, *m_execute_start{};
    wxButton *m_review_pause{}, *m_review_resume{}, *m_review_cancel{}, *m_execute_active{}, *m_recovery_review{}, *m_recovery_confirm{};
    wxStaticText* m_status{};
    wxCheckBox* m_combined{};
    wxButton *m_combined_test{}, *m_camera_enable{}, *m_camera_disable{};
    wxStaticBitmap* m_camera_bitmap{};
    wxStaticText* m_camera_status{};
    std::uint64_t m_cam_revision=0;
};
} // namespace

void show_wrex_local_monitor(wxWindow* parent)
{
    MonitorDialog dialog(parent);
    dialog.ShowModal();
}
// Launch the deliberately separate, offline companion viewer. No control
// protocol, printer credentials, project paths, or shell command are passed.
void show_wrex_profile_review(wxWindow* parent)
{
    wxDirDialog pick(parent, _L("Choose a trusted E5.1a WREX-C installation"),
                     wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
    if (pick.ShowModal() != wxID_OK)
        return;
    try {
        const std::filesystem::path root(pick.GetPath().ToStdWstring());
        const auto exe = root / L".venv" / L"Scripts" / L"python.exe";
        const auto script = root / L"profile_review_pilot.py";
        WrexLocal::require(root.is_absolute() && root.root_name().wstring().size() == 2 &&
                root.root_name().wstring()[1] == L':' &&
                GetDriveTypeW(root.root_path().c_str()) == DRIVE_FIXED &&
                std::filesystem::is_regular_file(exe) &&
                std::filesystem::is_regular_file(script));
        if (wxMessageBox(_L("Open the read-only profile review from this trusted WREX-C folder? No printer or WREX account will be connected."),
                         _L("WREX profile review"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, parent) != wxYES)
            return;
        std::wstring command = L"\"" + exe.wstring() + L"\" -E -s -B \"" + script.wstring() + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        WrexLocal::require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, root.c_str(), &startup, &process) != FALSE);
        // The review window is independent and can be closed without affecting
        // the slicer or an active WREX-C LAN/control connection.
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    } catch (...) {
        wxMessageBox(_L("Could not open the offline review. Choose the prepared E5.1a companion and initialize its local Python environment."),
                     _L("WREX profile review unavailable"), wxOK | wxICON_WARNING, parent);
    }
}
} // namespace Slic3r::GUI
#endif // _WIN32
