#include <gpo/log.hpp>
#include <quill/Backend.h>
#include <quill/Frontend.h>
#include <quill/sinks/ConsoleSink.h>
#include <quill/sinks/RotatingFileSink.h>

namespace gpo {
quill::Logger* web_logger = nullptr;

WebLogging::WebLogging(const std::string& filename) {
    quill::Backend::start();
    quill::RotatingFileSinkConfig cfg;
    cfg.set_open_mode('a');
    cfg.set_remove_old_files(false);
    cfg.set_rotation_max_file_size(32 * 1024 * 1024);
    cfg.set_max_backup_files(5);
    auto file = quill::Frontend::create_or_get_sink<quill::RotatingFileSink>(filename, cfg);
    auto console = quill::Frontend::create_or_get_sink<quill::ConsoleSink>("console");
    web_logger = quill::Frontend::create_or_get_logger(
        "web", {console, file},
        quill::PatternFormatterOptions{"%(time) %(log_level) %(logger) %(message)", "%Y-%m-%dT%H:%M:%S.%QmsZ",
                                       quill::Timezone::GmtTime});
}

WebLogging::~WebLogging() {
    web_logger->flush_log();
    quill::Backend::stop();
}
} // namespace gpo
