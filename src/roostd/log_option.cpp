#include "roostd/log_option.hpp"

#include <string_view>

namespace roost {

bool NamesLogOption(int argc, const char* const* argv) {
    bool log = false;
    bool dump = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        // What follows is positional.
        if (argument == "--") {
            break;
        }
        if (argument == "--dump") {
            dump = true;
        } else if (argument == "--log") {
            log = true;
            // The next argument is its value, whatever it looks like.
            ++i;
        } else if (argument.starts_with("--log=")) {
            log = true;
        }
    }
    return log && !dump;
}

}  // namespace roost
