// The plugin library that links QtCore, and C++ as a plugin is: the Qt of its
// build is whatever the build line says (the Qt of the machine, a second copy).
#include <QtCore/qglobal.h>

#include <format>
#include <string>

extern "C" const char* probe_call() {
    static std::string answer;
    answer = std::string("Qt ") + qVersion() + " " + std::format("{}", 1.5);
    return answer.c_str();
}
