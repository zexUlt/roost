#pragma once

namespace roost {

// Whether the command line of roostd (argv[0] is the program) will set --log
// and run the daemon: `--log <file>` or `--log=<file>` before a `--`, and no
// `--dump`, which returns before the log is opened. The value of `--log <file>`
// is not an option: `--log --dump` names the file "--dump". It decides whether
// the message pattern is set before the application object exists, when the
// parser has not run yet, so it follows the parser's rules by hand.
bool NamesLogOption(int argc, const char* const* argv);

}  // namespace roost
