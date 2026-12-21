#pragma once
#include <quill/LogMacros.h>
#include <quill/Logger.h>
#include <string>

namespace gpo {
extern quill::Logger* web_logger;

// The backend must outlive every request coroutine.
class WebLogging {
  public:
    explicit WebLogging(const std::string& filename);
    ~WebLogging();
    WebLogging(const WebLogging&) = delete;
    WebLogging& operator=(const WebLogging&) = delete;
};
} // namespace gpo
