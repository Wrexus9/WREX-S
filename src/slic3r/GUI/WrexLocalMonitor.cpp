#include "WrexLocalMonitor.hpp"
#ifdef _WIN32
#include "I18N.hpp"
#include "slic3r/Utils/WrexLocalProtocol.hpp"
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/dialog.h>
#include <wx/msgdlg.h>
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
#include <string>
#include <thread>
#include <vector>
#include <utility>

namespace Slic3r::GUI {
namespace {
using namespace WrexLocal;
using namespace std::chrono_literals;

// Anonymous pipes: explicitly inherit ONLY the three child stdio handles.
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
    explicit Child(const std::filesystem::path& root, const std::atomic<bool>& stop, bool transfer = false) : m_stop(stop), m_version(transfer ? 2 : 1)
    {
        const auto exe = root / L".venv" / L"Scripts" / L"python.exe";
        const auto script = root / (transfer ? L"control_bridge.py" : L"local_bridge.py");
        require(root.is_absolute() && root.root_name().wstring().size() == 2 &&
                root.root_name().wstring()[1] == L':' && std::filesystem::is_regular_file(exe) &&
                std::filesystem::is_regular_file(script) && !m_stop);
        // No shell, no PATH lookup, no credentials in the command line or
        // environment. -E/-s ignore Python environment and user site packages.
        std::wstring command = L"\"" + exe.wstring() + L"\" -E -s -B \"" + script.wstring() + L"\" --stdio" + (transfer ? L" --native-transfer" : L"");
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
        HANDLE inherits[]{in_child.get(), out_child.get(), err.get()};
        require(UpdateProcThreadAttribute(attrs.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                          inherits, sizeof(inherits), nullptr, nullptr) != FALSE);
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
        if (!AssignProcessToJobObject(m_job.get(), m_process.get()) || ResumeThread(thread.get()) == DWORD(-1)) {
            TerminateProcess(m_process.get(), 1);
            require(false);
        }
    }

    Json request(const char* op, const Json& args, bool closing = false)
    {
        require(m_id < 2147483647 && !m_stop);
        const auto id = ++m_id;
        auto data = Json{{"version", m_version}, {"id", id}, {"op", op}, {"args", args}}.dump() + '\n';
        // At most one outstanding request. The total request fits easily
        // into the empty 64 KiB pipe; no unbounded producer can fill it.
        require(data.size() <= (m_version == 2 ? 36000 : 4096));
        DWORD written = 0;
        require(WriteFile(m_input.get(), data.data(), DWORD(data.size()), &written, nullptr) != FALSE &&
                written == data.size());
        SecureZeroMemory(data.data(), data.size());
        const auto deadline = std::chrono::steady_clock::now() + (closing ? 2s : (m_version == 2 && std::string(op) == "hello" ? 270s :
            (m_version == 2 && std::string(op) == "execute" ? 180s : 40s)));
        std::string frame;
        while (std::chrono::steady_clock::now() < deadline && !m_stop) {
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

private:
    const std::atomic<bool>& m_stop;
    Handle m_input, m_output, m_process, m_job;
    std::uint32_t m_id = 0, m_version;
};

struct Config {
    std::filesystem::path root;
    std::string provider, address, serial, code;
    bool check_only;
    bool transfer = false;
    std::filesystem::path file;
};

enum class Status { Idle, Connecting, Connected, Offline, Passed, Failed, Stopped, Reviewing, Reviewed, Sending, Transferred, Uncertain, NotSent, Rejected };
struct Reading {
    Status status = Status::Idle;
    Json data;
};

class MonitorWorker {
public:
    ~MonitorWorker() { stop(); }
    Reading reading() {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reading;
    }
    bool running() const { return m_running; }
    bool writing() const { return m_running && m_confirm; }
    void confirm() { m_confirm = true; }
    void stop() {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
        set(Status::Stopped);
    }
    void start(Config config) {
        stop();
        m_stop = false;
        m_confirm = false;
        m_running = true;
        set(Status::Connecting);
        try {
            m_thread = std::thread([this, config = std::move(config)]() mutable {
                try {
                    Child child(config.root, m_stop, config.transfer);
                    if (config.transfer) {
                        run_transfer(child, config);
                    } else {
                    hello(child.request("hello", Json::object()));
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
                        auto args = Json{{"provider", config.provider}, {"address", config.address},
                                         {"serial", config.serial}, {"checkCode", config.code},
                                         {"operatorHandoffConfirmed", true}};
                        const auto session = opened(child.request("open", args), config.provider);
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
                    set(m_confirm ? Status::Uncertain : Status::Rejected, Json{{"error", e.what()}});
                } catch (...) {
                    // Never forward raw JSON, vendor exceptions or credentials.
                    set(m_confirm ? Status::Uncertain : (m_stop ? Status::Stopped : Status::Failed));
                }
                m_running = false;
            });
        } catch (...) {
            m_running = false;
            set(Status::Failed);
        }
    }
private:
    void run_transfer(Child& child, Config& config) {
        auto greeting = child.request("hello", Json::object());
        if (greeting.contains("transferEnabled") && greeting.at("transferEnabled") == false)
            throw ControlRejected("windows_gate_failed");
        transfer_hello(greeting);
        auto args = Json{{"provider", config.provider}, {"address", config.address},
                         {"serial", config.serial}, {"checkCode", config.code},
                         {"operatorHandoffConfirmed", true}};
        auto open = child.request("open", args);
        args.clear();
        SecureZeroMemory(config.code.data(), config.code.size());
        config.code.clear();
        const auto session = transfer_opened(open, config.provider);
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
        while (!m_confirm && !m_stop && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(20ms);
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
            transfer_result(result, review, config.provider);
            set(result.at("outcome") == "acknowledged" ? Status::Transferred :
                (result.at("outcome") == "not_sent" ? Status::NotSent : Status::Uncertain), result);
        }
        // A lost close acknowledgement must never lead to a retry. The
        // transfer result is already recorded durably by the companion.
        try {
            child.request("close", Json{{"sessionId", session}}, true);
            child.request("shutdown", Json::object(), true);
        } catch (...) {}
    }

    void set(Status status, Json data = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reading = {status, std::move(data)};
    }
    std::mutex m_mutex;
    Reading m_reading;
    std::atomic<bool> m_stop{false}, m_running{false}, m_confirm{false};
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

class MonitorDialog : public wxDialog {
public:
    explicit MonitorDialog(wxWindow* parent) :
        wxDialog(parent, wxID_ANY, _L("WREX-C local monitor"), wxDefaultPosition, wxDefaultSize,
                 wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), m_timer(this)
    {
        auto* outer = new wxBoxSizer(wxVERTICAL);
        auto* description = new wxStaticText(this, wxID_ANY,
            _L("Select a trusted WREX-C installation. Read-only by default; optional exported-slice transfer. No website, print start or automatic inventory changes."));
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
        m_transfer = new wxCheckBox(this, wxID_ANY, _L("Enable transfer-only review (Windows validation required)"));
        add(_L("Mode"), m_transfer);
        m_file = new wxFilePickerCtrl(this, wxID_ANY, wxEmptyString, _L("Select an exported sliced file"),
            _L("Exported slices (*.gcode;*.3mf)|*.gcode;*.3mf"), wxDefaultPosition, wxDefaultSize,
            wxFLP_OPEN | wxFLP_FILE_MUST_EXIST | wxFLP_USE_TEXTCTRL);
        add(_L("Exported slice"), m_file);
        outer->Add(fields, 0, wxEXPAND | wxLEFT | wxRIGHT, 10);
        m_handoff = new wxCheckBox(this, wxID_ANY, _L("I stopped other WREX-C monitoring and control for this printer."));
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
        m_status = new wxStaticText(this, wxID_ANY, _L("Disconnected"));
        outer->Add(m_status, 0, wxALL, 10);
        m_output = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(560, 240),
                                  wxTE_MULTILINE | wxTE_READONLY);
        outer->Add(m_output, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
        m_close = new wxButton(this, wxID_CANCEL, _L("Close"));
        outer->Add(m_close, 0, wxALIGN_RIGHT | wxALL, 10);
        SetSizerAndFit(outer);
        CentreOnParent();
        m_test->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(true); });
        m_start->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(false); });
        m_stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_worker.writing()) return; m_worker.stop(); m_handoff->SetValue(false); update(); });
        m_transfer->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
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
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
            if (m_worker.writing() && e.CanVeto()) e.Veto();
            else e.Skip();
        });
        Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) { if (!m_worker.writing()) e.Skip(); }, wxID_CANCEL);
        m_provider->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { m_handoff->SetValue(false); update(); });
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update(); });
        m_timer.Start(200);
        update();
    }
    ~MonitorDialog() override { m_timer.Stop(); m_worker.stop(); }
private:
    void start(bool test) {
        if (m_worker.running()) return;
        if (m_root->GetPath().empty() || (!test && (!m_handoff->GetValue() || m_address->GetValue().empty() || (m_transfer->GetValue() && m_file->GetPath().empty())))) return;
        const bool flash = m_provider->GetSelection() == 1;
        Config cfg{std::filesystem::path(m_root->GetPath().ToStdWstring()), flash ? "flashforge" : "moonraker",
                   test ? "" : m_address->GetValue().ToStdString(wxConvUTF8),
                   !test && flash ? m_serial->GetValue().ToStdString(wxConvUTF8) : "",
                   !test && flash ? m_code->GetValue().ToStdString(wxConvUTF8) : "", test,
                   !test && m_transfer->GetValue(), std::filesystem::path(m_file->GetPath().ToStdWstring())};
        if (!test) m_code->Clear();
        m_handoff->SetValue(false);
        m_worker.start(std::move(cfg));
        update();
    }
    void update() {
        const bool busy = m_worker.running();
        const bool flash = m_provider->GetSelection() == 1;
        m_root->Enable(!busy);
        const bool transfer = m_transfer->GetValue();
        m_transfer->Enable(!busy);
        m_file->Enable(!busy && transfer);
        m_start->SetLabel(transfer ? _L("Review slice and printer") : _L("Connect"));
        m_provider->Enable(!busy);
        m_address->Enable(!busy);
        m_serial->Enable(!busy && flash);
        m_code->Enable(!busy && flash);
        m_handoff->Enable(!busy);
        m_test->Enable(!busy && !transfer && !m_root->GetPath().empty());
        m_start->Enable(!busy && m_handoff->GetValue() && !m_root->GetPath().empty() &&
                        !m_address->GetValue().empty() && (!transfer || !m_file->GetPath().empty()) && (!flash || (!m_serial->GetValue().empty() && !m_code->GetValue().empty())));
        m_stop->Enable(busy && !m_worker.writing());
        m_close->Enable(!m_worker.writing());
        const auto reading = m_worker.reading();
        m_send->Enable(busy && !m_worker.writing() && reading.status == Status::Reviewed);
        wxString status;
        switch (reading.status) {
        case Status::Connecting: status = transfer ? _L("Checking Windows regressions and connecting…") : _L("Connecting…"); break;
        case Status::Connected: status = _L("Connected — observation only"); break;
        case Status::Offline: status = _L("Printer unreachable — reconnect manually"); break;
        case Status::Passed: status = _L("Offline bridge handshake and session checks passed — no printer contacted"); break;
        case Status::Failed: status = _L("Bridge failed or timed out — check the selected installation and reconnect manually"); break;
        case Status::Reviewing: status = _L("Staging exported file and reviewing printer…"); break;
        case Status::Reviewed: status = _L("Review ready — expires within 3 minutes"); break;
        case Status::Sending: status = _L("Transfer in progress — do not close"); break;
        case Status::Transferred: status = _L("Transfer acknowledged — inspect printer; no print started by WREX"); break;
        case Status::Uncertain: status = _L("Outcome uncertain — inspect printer. No automatic retry."); break;
        case Status::NotSent: status = _L("Review expired or transfer not sent"); break;
        case Status::Rejected: status = _L("Review rejected — no transfer authorized"); break;
        default: status = _L("Disconnected"); break;
        }
        m_status->SetLabel(status);
        wxString output;
        if (reading.status == Status::Connected) output = display_snapshot(reading.data);
        else if (reading.status == Status::Reviewed || reading.status == Status::Sending)
            output = display_review(reading.data);
        else if (reading.status == Status::Transferred || (reading.status == Status::Uncertain && reading.data.contains("filename")))
            output = wxString::Format(_L("Remote file: %s\nEvidence: %s"), display(reading.data.at("filename")), display(reading.data.at("proof")));
        else if (reading.status == Status::Rejected && reading.data.contains("error")) {
            output = display(reading.data.at("error"));
            if (reading.data.at("error") == "windows_gate_failed")
                output += "\n" + _L("Run the WREX-C Windows regression launcher to obtain diagnostics.");
        }
        if (reading.status == Status::Uncertain || (reading.status == Status::Rejected && reading.data.at("error") == "review_pending"))
            output += "\n" + _L("Inspect the printer and use the WREX-C transfer pilot to review and resolve any pending operation before trying again.");
        if (m_output->GetValue() != output) m_output->ChangeValue(output);
    }
    MonitorWorker m_worker;
    wxTimer m_timer;
    wxDirPickerCtrl* m_root{};
    wxChoice* m_provider{};
    wxTextCtrl *m_address{}, *m_serial{}, *m_code{}, *m_output{};
    wxCheckBox *m_handoff{}, *m_transfer{};
    wxFilePickerCtrl* m_file{};
    wxButton *m_test{}, *m_start{}, *m_stop{}, *m_send{}, *m_close{};
    wxStaticText* m_status{};
};
} // namespace

void show_wrex_local_monitor(wxWindow* parent)
{
    MonitorDialog dialog(parent);
    dialog.ShowModal();
}
} // namespace Slic3r::GUI
#endif // _WIN32
