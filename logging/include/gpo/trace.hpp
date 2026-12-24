#pragma once
#include <source_location>

namespace gpo {
// Call inside the handler consuming the exception. Rethrows are logged downstream.
void log_exception(std::source_location where = std::source_location::current()) noexcept;
}
