#ifndef ONSLICER_TEST_SCRIPT_HPP
#define ONSLICER_TEST_SCRIPT_HPP

// For tests of the bridge without a hand on the mouse. See onslicer/bridge/TESTING.md.

#include <string>

namespace Onslicer {

// Wraps the text of a script so that it can use send(), wait(), app() and log() in the page of the tab.
std::string wrap_test_script(const std::string &script);

// The text of a message that a test script sent with log(). False for every other message.
bool read_test_log(const std::string &message, std::string &text);

// What a test script asked the app to do with app(), and the id for the answer. False for every other message.
bool read_test_action(const std::string &message, std::string &id, std::string &action);

} // namespace Onslicer

#endif
