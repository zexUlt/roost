// Includes roost/plugin.hpp at C++14: the header must refuse with its own
// #error (ctest sdk_header_hpp_needs_cxx17), not with errors from inside it.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.hpp>
