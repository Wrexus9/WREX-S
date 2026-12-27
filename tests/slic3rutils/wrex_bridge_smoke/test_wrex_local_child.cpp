// Real Windows host transport, synthetic Python child. No printer or network.
#include "WrexLocalChild.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

using namespace Slic3r::WrexLocal;

static void scenario(const std::filesystem::path& root, const char* name)
{
    std::ofstream file(root / "scenario.txt", std::ios::trunc);
    file << name;
    if (!file) throw std::runtime_error("Cannot write fixture scenario");
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return 2;
    const std::filesystem::path root(argv[1]);
    try {
        {
            scenario(root, "normal");
            std::atomic<bool> stop{false};
            Child child(root, stop);
            hello(child.request("hello", Json::object()));
            require(child.request("shutdown", Json::object(), true).at("stopped") == true);
            std::cout << "PASS: real child launch, spaced path, hello and shutdown\n";
        }
        for (const auto* name : {"wrong_id", "duplicate_key", "malformed", "oversized", "exit", "timeout", "cancel"}) {
            scenario(root, name);
            std::atomic<bool> stop{false};
            Child child(root, stop);
            std::atomic<bool> rejected{false};
            const auto before = std::chrono::steady_clock::now();
            std::thread canceller;
            if (std::string(name) == "cancel")
                canceller = std::thread([&] { std::this_thread::sleep_for(100ms); stop = true; });
            try { child.request("hello", Json::object(), true); }
            catch (const std::exception&) { rejected = true; }
            if (canceller.joinable()) canceller.join();
            require(rejected);
            require(std::chrono::steady_clock::now() - before < 5s);
            std::cout << "PASS: rejects " << name << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "Windows bridge regression failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
