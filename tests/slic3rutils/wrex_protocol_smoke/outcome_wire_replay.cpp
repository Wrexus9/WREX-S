// Replay actual v5 response envelopes from disposable mock companions. This
// tests the native decoder and offline outcome contract, not any real device.
#include "slic3r/Utils/WrexLocalProtocol.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace Slic3r::WrexLocal;

int main(int argc, char** argv)
{
    try {
        if (argc != 2) throw std::runtime_error("Expected synthetic outcome fixture path");
        std::ifstream input(argv[1]);
        if (!input) throw std::runtime_error("Cannot open synthetic fixture");
        const auto fixture = Json::parse(input);
        require(fixture.is_array() && fixture.size() == 2);
        std::set<std::string> providers;
        std::size_t checked = 0;
        for (const auto& session : fixture) {
            const auto provider = session.at("provider").get<std::string>();
            require((provider == "moonraker" || provider == "flashforge") && providers.insert(provider).second);
            std::uint32_t last_id = 0;
            auto decode = [&](const Json& entry) {
                const auto id = entry.at("id").get<std::uint32_t>();
                require(id > last_id);
                last_id = id;
                ++checked;
                return reply(entry.at("reply").dump() + '\n', id, 5);
            };
            outcome_pilot_hello(decode(session.at("hello")));
            transfer_opened(decode(session.at("open")), provider);
            const auto ticket = decode(session.at("ticket"));
            stage_ticket(ticket, provider, session.at("byteSize").get<unsigned>());
            const auto transfer = decode(session.at("transferReview"));
            transfer_review(transfer, ticket, provider);
            const auto transferred = decode(session.at("transferResult"));
            start_pilot_transfer_result(transferred, transfer, provider);
            require(transferred.at("outcome") == "acknowledged");
            const auto start = decode(session.at("startReview"));
            start_review(start, transferred, transfer, session.at("startOperation").get<std::string>(),
                         session.at("startOptions"), provider);
            const auto started = decode(session.at("startResult"));
            start_result(started, start);
            require(started.at("outcome") == "acknowledged");
            std::uint32_t active_sequence = 0, outcome_sequence = 0;
            bool completed = false;
            Json outcome;
            const auto& observations = session.at("observations");
            require(observations.is_array() && !observations.empty());
            for (const auto& entry : observations) {
                const auto decoded = decode(entry.at("frame"));
                if (entry.at("operation") == "active_poll") {
                    require(!completed);
                    active_poll_result(decoded, start, ++active_sequence, "printing");
                    require(decoded.at("state") == "printing" || decoded.at("state") == "complete");
                    completed = decoded.at("state") == "complete";
                } else {
                    require(entry.at("operation") == "outcome_poll");
                    outcome_poll_result(decoded, transfer, start, ++outcome_sequence, provider, completed);
                    outcome = decoded;
                }
            }
            require(completed && active_sequence >= 2 && outcome_sequence >= 1 &&
                outcome.at("state") == "inspection_required" && outcome.at("inventoryApplied") == false);
            require(outcome.at("centigrams") == session.at("expectedCentigrams"));
        }
        std::cout << "Validated " << checked << " actual synthetic v5 envelopes for both providers.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Synthetic outcome wire replay rejected: " << error.what() << '\n';
        return 1;
    }
}
