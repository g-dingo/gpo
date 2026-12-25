#include <gpo/log.hpp>
#include <quill/Backend.h>
#include <quill/Frontend.h>
#include <quill/sinks/ConsoleSink.h>
#include <quill/sinks/RotatingFileSink.h>
#include <cstdlib>
#include <stdexcept>

namespace gpo {
quill::Logger* app_logger = nullptr;

Logging::Logging(const std::string& service, const std::string& filename) {
    auto key = "GPO_" + service + "_LOG_LEVEL";
    auto value = std::getenv(key.c_str());
    if (!value || !*value)
        value = std::getenv("GPO_LOG_LEVEL");
    const auto level = quill::loglevel_from_string(value && *value ? value : "info");
    if (level == quill::LogLevel::Backtrace)
        throw std::invalid_argument("Backtrace is not a selectable log level");

    quill::ConsoleSinkConfig console;
    if (service != "WEB")
        console.set_stream("stderr");
    std::vector<std::shared_ptr<quill::Sink>> sinks{
        quill::Frontend::create_or_get_sink<quill::ConsoleSink>("console", console)};
    if (!filename.empty()) {
        quill::RotatingFileSinkConfig cfg;
        cfg.set_open_mode('a');
        cfg.set_remove_old_files(false);
        cfg.set_rotation_max_file_size(32 * 1024 * 1024);
        cfg.set_max_backup_files(5);
        sinks.push_back(quill::Frontend::create_or_get_sink<quill::RotatingFileSink>(filename, cfg));
    }
    app_logger = quill::Frontend::create_or_get_logger(
        service == "WEB" ? "web" : service == "SYNC" ? "sync" : "index", std::move(sinks),
        quill::PatternFormatterOptions{"%(time) %(log_level) %(logger) %(message)", "%Y-%m-%dT%H:%M:%S.%QmsZ",
                                       quill::Timezone::GmtTime});
    app_logger->set_log_level(level);
    quill::Backend::start();
}

Logging::~Logging() {
    app_logger->flush_log();
    quill::Backend::stop();
}
} // namespace gpo
