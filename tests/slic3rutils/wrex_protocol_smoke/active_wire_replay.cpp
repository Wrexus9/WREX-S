// Replay real v4 response envelopes emitted by the network-disabled Python
// companion simulator. This tests the contract between the two products,
// independent of wxWidgets, Windows pipe transport, firmware, or hardware.
#include "slic3r/Utils/WrexLocalProtocol.hpp"
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace Slic3r::WrexLocal;

int main(int argc, char** argv)
{
    try {
        if (argc != 2) throw std::runtime_error("Expected synthetic fixture path");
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
            auto decode = [&](const Json& envelope, const Json& request_id) {
                require(request_id.is_number_unsigned() || request_id.is_number_integer());
                const auto id = request_id.get<std::uint32_t>();
                require(id > last_id);
                last_id = id;
                ++checked;
                return reply(envelope.dump() + '\n', id, 4);
            };
            auto frame = [&](const char* key) {
                const auto& entry = session.at(key);
                return decode(entry.at("reply"), entry.at("id"));
            };
            active_pilot_hello(frame("hello"));
            const auto sid = transfer_opened(frame("open"), provider);
            const auto ticket = frame("ticket");
            stage_ticket(ticket, provider, session.at("byteSize").get<unsigned>());
            const auto transfer = frame("transferReview");
            transfer_review(transfer, ticket, provider);
            const auto transferred = frame("transferResult");
            start_pilot_transfer_result(transferred, transfer, provider);
            require(transferred.at("outcome") == "acknowledged");
            const auto start = frame("startReview");
            start_review(start, transferred, transfer, session.at("startOperation").get<std::string>(),
                         session.at("startOptions"), provider);
            const auto started = frame("startResult");
            start_result(started, start);
            require(started.at("outcome") == "acknowledged");
            std::uint32_t sequence = 1;
            std::string expected = "printing";
            const auto& controls = session.at("controls");
            require(controls.is_array() && controls.size() == 3);
            const std::array<std::string, 3> actions{{"pause", "resume", "cancel"}};
            for (std::size_t i = 0; i < actions.size(); ++i) {
                const auto& control = controls.at(i);
                const auto& action = actions.at(i);
                require(control.at("action") == action);
                const auto& polled = control.at("poll");
                const auto observation = decode(polled.at("reply"), polled.at("id"));
                active_poll_result(observation, start, sequence++, expected);
                require(active_action_allowed(observation, action));
                const auto& reviewed = control.at("review");
                const auto review = decode(reviewed.at("reply"), reviewed.at("id"));
                active_control_review(review, observation, control.at("operationId").get<std::string>(), action);
                const auto& executed = control.at("result");
                const auto result = decode(executed.at("reply"), executed.at("id"));
                active_control_result(result, review);
                require(result.at("outcome") == "acknowledged");
                expected = active_result_state(action);
            }
            const auto terminal = frame("terminalPoll");
            // Cancelled must not offer further active operations. The parser's
            // expected pre-terminal state is the last known active state.
            active_poll_result(terminal, start, sequence, "printing");
            require(terminal.at("state") == "cancelled" && terminal.at("actions").empty());
            (void)sid;
        }
        std::cout << "Validated " << checked << " real synthetic v4 envelopes for both providers.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Synthetic active wire replay rejected: " << error.what() << '\n';
        return 1;
    }
}
