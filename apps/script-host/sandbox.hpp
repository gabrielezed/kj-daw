#pragma once

namespace kj::script {

// Gives up everything this process does not need, for good: from here on it can only read its input, write its output,
// use memory and end. Returns false when the system refuses, and then no script may run. On Windows the parent sets the
// limits, because a process cannot enter an AppContainer by itself.
bool enter_sandbox() noexcept;

} // namespace kj::script
