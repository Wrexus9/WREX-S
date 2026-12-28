// Replay genuine v6 envelopes from disposable companion sessions. No printer,
// native monitor process, real journal, credentials or print commands.
#include "slic3r/Utils/WrexLocalProtocol.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace Slic3r::WrexLocal;

int main(int argc, char** argv)
{
    try {
        require(argc == 2);
        std::ifstream input(argv[1]);
        require(static_cast<bool>(input));
        const auto fixture = Json::parse(input);
        require(fixture.is_array() && fixture.size() == 2);
        std::set<std::string> providers;
        std::size_t checked = 0;
        for (const auto& scenario : fixture) {
            const auto provider = scenario.at("provider").get<std::string>();
            require((provider == "moonraker" || provider == "flashforge") && providers.insert(provider).second);
            std::uint32_t last_id = 0;
            auto decode = [&](const char* name) {
                const auto& frame = scenario.at(name);
                const auto id = frame.at("id").get<std::uint32_t>();
                require(id > last_id);
                last_id = id;
                ++checked;
                return reply(frame.dump() + '\n', id, 6);
            };
            recovery_hello(decode("hello"));
            auto open = decode("open");
            recovery_opened(open, provider);
            require(open.at("records").size() == 1);
            auto record = open.at("records").front();
            require(record.at("exactTarget") == true && record.at("state") == "uncertain");
            require(record.at("action") == (provider == "flashforge" ? "cancel" : "transfer"));
            auto listed = decode("before");
            recovery_list(listed, provider);
            require(listed.at("records") == open.at("records"));
            auto first_review = decode("firstReview");
            recovery_review(first_review, record, provider);
            require(decode("declined") == Json{{"declined", true}});
            // Decline must not change the journal.
            auto after_decline = decode("afterDecline");
            recovery_list(after_decline, provider);
            require(after_decline == listed);
            auto second_review = decode("secondReview");
            recovery_review(second_review, record, provider);
            require(first_review.at("reviewId") != second_review.at("reviewId"));
            auto confirmed = decode("confirmed");
            recovery_confirmed(confirmed, record, provider);
            require(confirmed.at("records").empty());
            auto after = decode("after");
            recovery_list(after, provider);
            require(after.at("records").empty());
            require(decode("closed") == Json{{"closed", true}});
            require(decode("stopped") == Json{{"stopped", true}});
        }
        std::cout << "Validated " << checked << " actual synthetic v6 recovery envelopes for both providers.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Recovery replay failed: " << error.what() << '\n';
        return 1;
    }
}
