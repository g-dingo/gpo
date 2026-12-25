#pragma once
#include <quill/LogMacros.h>
#include <quill/Logger.h>
#include <string>

namespace gpo {
extern quill::Logger* app_logger;

// The backend must outlive every coroutine.
class Logging {
  public:
    explicit Logging(const std::string& service, const std::string& filename = {});
    ~Logging();
    Logging(const Logging&) = delete;
    Logging& operator=(const Logging&) = delete;
};
} // namespace gpo
