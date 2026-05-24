#include "PCH.h"
#include "Hooks.h"

#include <spdlog/sinks/basic_file_sink.h>

namespace {
    void SetupLog()
    {
        auto dir = SKSE::log::log_directory();
        if (!dir) {
            return;
        }
        const auto path = *dir / "MusicalChairnt.log";

        auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path.string(), true);
        auto log = std::make_shared<spdlog::logger>("global", std::move(sink));
        log->set_level(spdlog::level::info);
        log->flush_on(spdlog::level::info);

        spdlog::set_default_logger(std::move(log));
        spdlog::set_pattern("[%H:%M:%S.%e] [%l] %v");
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse)
{
    SKSE::Init(a_skse);
    SetupLog();

    logger::info("Musical Chairn't v1.0.0 loading (runtime {})...",
        REL::Module::get().version().string());

    MusicalChairnt::Hooks::Install();

    logger::info("Musical Chairn't loaded.");
    return true;
}
