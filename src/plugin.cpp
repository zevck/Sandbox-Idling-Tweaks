#include "PCH.h"
#include "Hooks.h"
#include "Config.h"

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

    SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* a_msg) {
        switch (a_msg->type) {
        case SKSE::MessagingInterface::kDataLoaded:
            MusicalChairnt::Config::Load();
            MusicalChairnt::Config::ApplyConversationSettings();
            if (MusicalChairnt::Config::LogPackageChanges()) {
                MusicalChairnt::Hooks::InstallPackageLogger();
            }
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
        case SKSE::MessagingInterface::kNewGame:
            // Re-apply the conversation GMSTs AFTER the save loads. kDataLoaded runs at the main
            // menu; loading a save can restore the value baked into the save and override our set,
            // so we force it again here (this is when it actually matters for gameplay). The
            // logged old-value also tells us whether the save was overriding us.
            MusicalChairnt::Config::ApplyConversationSettings();
            break;
        default:
            break;
        }
    });

    logger::info("Musical Chairn't loaded.");
    return true;
}
