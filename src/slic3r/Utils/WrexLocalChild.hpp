#pragma once

#ifdef _WIN32
#include "WrexLocalProtocol.hpp"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace Slic3r::WrexLocal {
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
    explicit Child(const std::filesystem::path& root, const std::atomic<bool>& stop) : m_stop(stop)
    {
        const auto exe = root / L".venv" / L"Scripts" / L"python.exe";
        const auto script = root / L"local_bridge.py";
        require(root.is_absolute() && root.root_name().wstring().size() == 2 &&
                root.root_name().wstring()[1] == L':' && std::filesystem::is_regular_file(exe) &&
                std::filesystem::is_regular_file(script) && !m_stop);
        // No shell, no PATH lookup, no credentials in the command line or
        // environment. -E/-s ignore Python environment and user site packages.
        std::wstring command = L"\"" + exe.wstring() + L"\" -E -s -B \"" + script.wstring() + L"\" --stdio";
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
        auto data = Json{{"version", 1}, {"id", id}, {"op", op}, {"args", args}}.dump() + '\n';
        // At most one outstanding request. The total request fits easily
        // into the empty 64 KiB pipe; no unbounded producer can fill it.
        require(data.size() <= 4096);
        DWORD written = 0;
        require(WriteFile(m_input.get(), data.data(), DWORD(data.size()), &written, nullptr) != FALSE &&
                written == data.size());
        SecureZeroMemory(data.data(), data.size());
        const auto deadline = std::chrono::steady_clock::now() + (closing ? 2s : 40s);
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
                    return reply(frame, id);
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
    std::uint32_t m_id = 0;
};

} // namespace Slic3r::WrexLocal
#endif
